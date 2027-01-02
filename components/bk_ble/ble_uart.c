#include "bk_ble.h"
#include "bk_protocol.h"
#include "demo.h"
#include "event_log.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/ble_sm.h"
#include "host/util/util.h"
#include "store/config/ble_store_config.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "services/hid/ble_svc_hid.h"
#include <string.h>
#include "nvs.h"

extern void ble_store_config_init(void);

#define TAG "bk_ble"
#define NAME "BK_ESP"
#define MAX_BLE_CONNECTIONS 2
#define UART_UUID(n) BLE_UUID128_INIT(0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0, \
                                     0x93,0xf3,0xa3,0xb5,(n),0x00,0x40,0x6e)
#define OWNER_UUID(n) BLE_UUID128_INIT(0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0, \
                                       0x93,0xf3,0xa3,0xb5,(n),0x01,0x40,0x6e)
static const ble_uuid128_t service = UART_UUID(1);
static const ble_uuid128_t rx = UART_UUID(2);
static const ble_uuid128_t tx = UART_UUID(3);
static const ble_uuid128_t owner_service = OWNER_UUID(1);
static const ble_uuid128_t owner_status = OWNER_UUID(2);
static const ble_uuid128_t owner_action = OWNER_UUID(3);
static const ble_uuid16_t hid_service = BLE_UUID16_INIT(BLE_SVC_HID_UUID16);
static const uint8_t hid_consumer_report_map[] = {
    0x05, 0x0C,       // Usage Page (Consumer)
    0x09, 0x01,       // Usage (Consumer Control)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       // Report ID (1)
    0x09, 0xE9,       // Volume Increment
    0x09, 0xEA,       // Volume Decrement
    0x09, 0xE2,       // Mute
    0x09, 0xCD,       // Play/Pause
    0x15, 0x00,       // Logical Minimum (0)
    0x25, 0x01,       // Logical Maximum (1)
    0x75, 0x01,       // Report Size (1)
    0x95, 0x04,       // Report Count (4)
    0x81, 0x02,       // Input (Data, Variable, Absolute)
    0x75, 0x04,       // Report Size (4)
    0x95, 0x01,       // Report Count (1)
    0x81, 0x03,       // Input (Constant, Variable, Absolute)
    0xC0              // End Collection
};
static struct ble_svc_hid_params hid_params;
static uint16_t tx_handle, owner_status_handle;
static uint16_t connection = BLE_HS_CONN_HANDLE_NONE;
static uint16_t connections[MAX_BLE_CONNECTIONS] = {
    BLE_HS_CONN_HANDLE_NONE, BLE_HS_CONN_HANDLE_NONE
};
static uint8_t address_type;
static bool notify_enabled;
static bool owner_bound, owner_bind_pending;
static uint16_t bind_connection = BLE_HS_CONN_HANDLE_NONE;
static ble_addr_t owner_address;
static nvs_handle_t owner_settings;
static bk_session_t session;
static struct ble_npl_callout pump;
static struct ble_npl_callout disconnect_after_unbind;
static struct ble_npl_callout owner_clear_poll;
static bool owner_clear_candidate;
static bool owner_clear_stable;
static int64_t owner_clear_changed_at;
static void advertise(void);
static void reset_stream(bool stop_motion);

static size_t connected_count(void)
{
    size_t count = 0;
    for (size_t i = 0; i < MAX_BLE_CONNECTIONS; i++)
        if (connections[i] != BLE_HS_CONN_HANDLE_NONE) count++;
    return count;
}

static bool add_connection(uint16_t conn)
{
    for (size_t i = 0; i < MAX_BLE_CONNECTIONS; i++) {
        if (connections[i] == conn) return true;
        if (connections[i] == BLE_HS_CONN_HANDLE_NONE) {
            connections[i] = conn;
            return true;
        }
    }
    return false;
}

static void remove_connection(uint16_t conn)
{
    for (size_t i = 0; i < MAX_BLE_CONNECTIONS; i++)
        if (connections[i] == conn) connections[i] = BLE_HS_CONN_HANDLE_NONE;
}

// All producers and the drain run on the NimBLE host event queue. A bounded
// byte ring lets us retry an unsent fragment without interleaving JSON lines.
static struct {
    uint8_t bytes[4096];
    size_t head, used;
    unsigned retries;
    bool overflow;
} out;

static bool same_peer(const ble_addr_t *a, const ble_addr_t *b)
{
    return a->type == b->type && memcmp(a->val, b->val, sizeof(a->val)) == 0;
}

static bool connection_peer(uint16_t conn, struct ble_gap_conn_desc *desc)
{
    return ble_gap_conn_find(conn, desc) == 0;
}

static bool is_owner_connection(uint16_t conn, struct ble_gap_conn_desc *desc)
{
    return owner_bound && connection_peer(conn, desc) &&
           same_peer(&desc->peer_id_addr, &owner_address);
}

static void refresh_owner_presence(void)
{
    bool present = false;
    for (size_t i = 0; i < MAX_BLE_CONNECTIONS; i++) {
        struct ble_gap_conn_desc desc = {0};
        if (connections[i] != BLE_HS_CONN_HANDLE_NONE &&
            is_owner_connection(connections[i], &desc) && desc.sec_state.encrypted) {
            present = true;
            break;
        }
    }
    demo_set_owner_presence(present);
}

static void select_management_connection(uint16_t conn)
{
    if (connection == conn) return;
    reset_stream(true);
    connection = conn;
}

static esp_err_t save_owner(const ble_addr_t *peer)
{
    esp_err_t err = nvs_set_blob(owner_settings, "peer", peer, sizeof(*peer));
    if (err != ESP_OK) return err;
    err = nvs_commit(owner_settings);
    if (err != ESP_OK) return err;
    owner_address = *peer;
    owner_bound = true;
    owner_bind_pending = false;
    bind_connection = BLE_HS_CONN_HANDLE_NONE;
    refresh_owner_presence();
    advertise();
    return ESP_OK;
}

static esp_err_t clear_owner(void)
{
    esp_err_t err = demo_clear_keyless_on_unbind();
    if (err != ESP_OK) return err;
    err = nvs_erase_key(owner_settings, "peer");
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) return err;
    err = nvs_commit(owner_settings);
    if (err != ESP_OK) return err;
    if (owner_bound) {
        int store_err = ble_store_util_delete_peer(&owner_address);
        if (store_err != 0) {
            ESP_LOGE(TAG, "Could not remove stored BLE bond: %d", store_err);
            owner_bound = false;
            owner_bind_pending = false;
            bind_connection = BLE_HS_CONN_HANDLE_NONE;
            memset(&owner_address, 0, sizeof(owner_address));
            return ESP_FAIL;
        }
    }
    owner_bound = false;
    owner_bind_pending = false;
    bind_connection = BLE_HS_CONN_HANDLE_NONE;
    memset(&owner_address, 0, sizeof(owner_address));
    return ESP_OK;
}

static int access_owner_status(uint16_t conn, uint16_t attr,
                               struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        select_management_connection(conn);
        struct ble_gap_conn_desc desc = {0};
        bool connected = connection_peer(conn, &desc);
        bool current_owner = connected && is_owner_connection(conn, &desc);
        uint8_t status[] = {
            owner_bound ? 1 : 0,
            current_owner ? 1 : 0,
            connected && desc.sec_state.encrypted ? 1 : 0,
            owner_bind_pending && bind_connection == conn ? 1 : 0
        };
        return os_mbuf_append(ctx->om, status, sizeof(status)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
    }
    return BLE_ATT_ERR_READ_NOT_PERMITTED;
}

static int access_owner_action(uint16_t conn, uint16_t attr,
                               struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    uint8_t action = 0;
    uint16_t length = 0;
    if (ble_hs_mbuf_to_flat(ctx->om, &action, sizeof(action), &length) != 0 || length != 1)
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;

    struct ble_gap_conn_desc desc = {0};
    select_management_connection(conn);
    bool current_owner = is_owner_connection(conn, &desc);
    if (action == 1) {
        if (owner_bound || owner_bind_pending) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
        if (connection_peer(conn, &desc) && desc.sec_state.encrypted && desc.sec_state.bonded) {
            esp_err_t err = save_owner(&desc.peer_id_addr);
            if (err != ESP_OK) {
                ESP_LOGE(TAG, "Could not save owner device: %s", esp_err_to_name(err));
                return BLE_ATT_ERR_UNLIKELY;
            }
            demo_set_owner_presence(true);
            return 0;
        }
        if (connection_peer(conn, &desc) && desc.sec_state.encrypted)
            return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
        owner_bind_pending = true;
        bind_connection = conn;
        int err = ble_gap_security_initiate(conn);
        if (err != 0 && err != BLE_HS_EALREADY) {
            owner_bind_pending = false;
            bind_connection = BLE_HS_CONN_HANDLE_NONE;
            ESP_LOGE(TAG, "Could not start owner pairing: %d", err);
            return BLE_ATT_ERR_UNLIKELY;
        }
        return 0;
    }
    if (action == 2) {
        if (!current_owner || !desc.sec_state.encrypted) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
        if (clear_owner() != ESP_OK) {
            ESP_LOGE(TAG, "Could not clear owner record");
            if (!owner_bound) {
                demo_set_owner_presence(false);
                ble_npl_callout_reset(&disconnect_after_unbind,
                                      ble_npl_time_ms_to_ticks32(150));
            }
            return BLE_ATT_ERR_UNLIKELY;
        }
        demo_set_owner_presence(false);
        ble_npl_callout_reset(&disconnect_after_unbind, ble_npl_time_ms_to_ticks32(150));
        return 0;
    }
    return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
}

static void disconnect_unbound(struct ble_npl_event *event)
{
    for (size_t i = 0; i < MAX_BLE_CONNECTIONS; i++)
        if (connections[i] != BLE_HS_CONN_HANDLE_NONE)
            ble_gap_terminate(connections[i], BLE_ERR_REM_USER_CONN_TERM);
}

static void owner_clear_pressed(void)
{
    ESP_LOGW(TAG, "Physical owner-clear button pressed");
    if (owner_bound) {
        esp_err_t err = clear_owner();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Physical owner clear failed: %s", esp_err_to_name(err));
            if (!owner_bound) {
                demo_set_owner_presence(false);
                ble_npl_callout_reset(&disconnect_after_unbind,
                                      ble_npl_time_ms_to_ticks32(150));
            }
            return;
        }
        ESP_LOGI(TAG, "Owner and BLE bond cleared by physical button");
    } else if (owner_bind_pending) {
        owner_bind_pending = false;
        bind_connection = BLE_HS_CONN_HANDLE_NONE;
        ESP_LOGI(TAG, "Pending owner pairing cancelled by physical button");
    } else {
        ESP_LOGI(TAG, "No owner is currently bound");
        return;
    }

    demo_set_owner_presence(false);
    ble_npl_callout_reset(&disconnect_after_unbind, ble_npl_time_ms_to_ticks32(150));
}

static void poll_owner_clear_button(struct ble_npl_event *event)
{
    bool pressed = demo_owner_clear_button_pressed();
    int64_t now = esp_timer_get_time() / 1000;
    if (pressed != owner_clear_candidate) {
        owner_clear_candidate = pressed;
        owner_clear_changed_at = now;
    } else if (pressed != owner_clear_stable && now - owner_clear_changed_at >= 40) {
        owner_clear_stable = pressed;
        if (pressed) owner_clear_pressed();
    }
    ble_npl_callout_reset(&owner_clear_poll, ble_npl_time_ms_to_ticks32(20));
}


static void reset_stream(bool stop_motion)
{
    memset(&out, 0, sizeof(out));
    bk_session_reset(&session);
    if (stop_motion) demo_disconnect();
    session.demo = demo_request;
    notify_enabled = false;
    ble_npl_callout_stop(&pump);
}

static void enqueue(const char *line, size_t n)
{
    if (n > sizeof(out.bytes) - out.used) {
        out.overflow = true;
        return;
    }
    size_t tail = (out.head + out.used) % sizeof(out.bytes);
    size_t first = sizeof(out.bytes) - tail;
    if (first > n) first = n;
    memcpy(out.bytes + tail, line, first);
    memcpy(out.bytes, line + first, n - first);
    out.used += n;
}

static void schedule(void)
{
    if (!ble_npl_callout_is_active(&pump) && (out.used || out.overflow)) {
        ble_npl_callout_reset(&pump, ble_npl_time_ms_to_ticks32(10));
    }
}

static void drain(struct ble_npl_event *event)
{
    if (!notify_enabled) return;
    struct ble_gap_conn_desc desc;
    if (!is_owner_connection(connection, &desc) || !desc.sec_state.encrypted) {
        notify_enabled = false;
        return;
    }
    if (out.overflow || out.retries >= 100) {
        ESP_LOGW(TAG, "TX backlog, disconnecting");
        reset_stream(true);
        ble_gap_terminate(connection, BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    if (out.used) {
        uint16_t mtu = ble_att_mtu(connection);
        if (mtu < 23) mtu = 23;
        size_t n = mtu - 3;
        if (n > out.used) n = out.used;
        if (n > sizeof(out.bytes) - out.head) n = sizeof(out.bytes) - out.head;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(out.bytes + out.head, n);
        // NimBLE consumes the mbuf even on failure.
        if (om && ble_gatts_notify_custom(connection, tx_handle, om) == 0) {
            out.head = (out.head + n) % sizeof(out.bytes);
            out.used -= n;
            out.retries = 0;
        } else {
            out.retries++;
        }
    }
    schedule();
}

static int access_uart(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg)
{
    if (ctx->op != BLE_GATT_ACCESS_OP_WRITE_CHR || !notify_enabled || conn != connection)
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    struct ble_gap_conn_desc desc;
    if (!is_owner_connection(conn, &desc) || !desc.sec_state.encrypted)
        return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;
    uint8_t data[BK_RX_MAX];
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctx->om, data, sizeof(data), &len))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    session.encrypted = desc.sec_state.encrypted;
    session.bonded = desc.sec_state.bonded;
    bk_receive(&session, data, len, enqueue);
    schedule();
    return 0;
}

static const struct ble_gatt_svc_def services[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service.u,
        .characteristics = (const struct ble_gatt_chr_def[]) {
            {.uuid = &rx.u, .access_cb = access_uart,
             .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP},
            {.uuid = &tx.u, .access_cb = access_uart,
             .flags = BLE_GATT_CHR_F_NOTIFY,
             .val_handle = &tx_handle},
            {0}
        }
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &owner_service.u,
        .characteristics = (const struct ble_gatt_chr_def[]) {
            {.uuid = &owner_status.u, .access_cb = access_owner_status,
             .flags = BLE_GATT_CHR_F_READ, .val_handle = &owner_status_handle},
            {.uuid = &owner_action.u, .access_cb = access_owner_action,
             .flags = BLE_GATT_CHR_F_WRITE},
            {0}
        }
    },
    {0}
};

static int gap_event(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status) {
            advertise();
            break;
        }
        if ((!owner_bound && connected_count() != 0) ||
            !add_connection(e->connect.conn_handle)) {
            ESP_LOGW(TAG, "Rejecting connection: no available owner link");
            ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            break;
        }
        if (connection == BLE_HS_CONN_HANDLE_NONE) {
            reset_stream(false);
            connection = e->connect.conn_handle;
        }
        demo_set_ble_connection(true);
        if (owner_bound) {
            struct ble_gap_conn_desc desc;
            if (!is_owner_connection(e->connect.conn_handle, &desc)) {
                ESP_LOGW(TAG, "Rejecting connection from non-owner");
                remove_connection(e->connect.conn_handle);
                if (connection == e->connect.conn_handle)
                    connection = BLE_HS_CONN_HANDLE_NONE;
                ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                break;
            }
            if (desc.sec_state.encrypted) refresh_owner_presence();
            else {
                int err = ble_gap_security_initiate(e->connect.conn_handle);
                if (err != 0 && err != BLE_HS_EALREADY) {
                    ESP_LOGE(TAG, "Could not secure owner connection: %d", err);
                    ble_gap_terminate(e->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                }
            }
        } else {
            refresh_owner_presence();
        }
        accessories_log_event(BK_LOG_BLE_CONNECTED, e->connect.conn_handle);
        ESP_LOGI(TAG, "Connected: %u", e->connect.conn_handle);
        advertise();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (e->subscribe.attr_handle == tx_handle) {
            if (e->subscribe.cur_notify) {
                select_management_connection(e->subscribe.conn_handle);
                struct ble_gap_conn_desc desc;
                notify_enabled = is_owner_connection(connection, &desc) && desc.sec_state.encrypted;
            } else if (e->subscribe.conn_handle == connection) {
                reset_stream(true);
            }
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (e->disconnect.conn.conn_handle == bind_connection) {
            owner_bind_pending = false;
            bind_connection = BLE_HS_CONN_HANDLE_NONE;
        }
        if (e->disconnect.conn.conn_handle == connection) {
            reset_stream(true);
            connection = BLE_HS_CONN_HANDLE_NONE;
        }
        remove_connection(e->disconnect.conn.conn_handle);
        demo_set_ble_connection(connected_count() != 0);
        refresh_owner_presence();
        accessories_log_event(BK_LOG_BLE_DISCONNECTED, e->disconnect.reason);
        ESP_LOGI(TAG, "Disconnected (%d)", e->disconnect.reason);
        advertise();
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        if (add_connection(e->enc_change.conn_handle)) {
            struct ble_gap_conn_desc desc;
            if (e->enc_change.status == 0 && connection_peer(e->enc_change.conn_handle, &desc) &&
                desc.sec_state.encrypted && desc.sec_state.bonded) {
                if (owner_bind_pending && bind_connection == e->enc_change.conn_handle && !owner_bound) {
                    esp_err_t err = save_owner(&desc.peer_id_addr);
                    if (err == ESP_OK) ESP_LOGI(TAG, "Owner device bonded");
                    else {
                        ESP_LOGE(TAG, "Could not save owner device: %s", esp_err_to_name(err));
                        owner_bind_pending = false;
                        bind_connection = BLE_HS_CONN_HANDLE_NONE;
                        refresh_owner_presence();
                        ble_gap_terminate(e->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                        break;
                    }
                }
                if (is_owner_connection(e->enc_change.conn_handle, &desc)) {
                    refresh_owner_presence();
                } else if (owner_bound) {
                    refresh_owner_presence();
                    ble_gap_terminate(e->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                } else {
                    refresh_owner_presence();
                }
            } else {
                if (owner_bind_pending && bind_connection == e->enc_change.conn_handle) {
                    owner_bind_pending = false;
                    bind_connection = BLE_HS_CONN_HANDLE_NONE;
                }
                refresh_owner_presence();
                if (owner_bound) {
                    ESP_LOGW(TAG, "Owner connection encryption failed: %d", e->enc_change.status);
                    ble_gap_terminate(e->enc_change.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
                }
            }
        }
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    }
    return 0;
}

static void advertise(void)
{
    size_t count = connected_count();
    if (count >= MAX_BLE_CONNECTIONS) {
        if (ble_gap_adv_active()) {
            int err = ble_gap_adv_stop();
            if (err != 0 && err != BLE_HS_EALREADY)
                ESP_LOGW(TAG, "Could not stop advertising at connection limit: %d", err);
        }
        return;
    }
    if ((count != 0 && !owner_bound) || ble_gap_adv_active()) return;
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids16 = &hid_service, .num_uuids16 = 1, .uuids16_is_complete = 1,
        .uuids128 = &service, .num_uuids128 = 1, .uuids128_is_complete = 1,
        .appearance = 0x03C0, .appearance_is_present = 1
    };
    struct ble_hs_adv_fields response = {
        .name = (const uint8_t *)NAME, .name_len = sizeof(NAME) - 1, .name_is_complete = 1
    };
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN
    };
    ESP_ERROR_CHECK(ble_gap_adv_set_fields(&fields));
    ESP_ERROR_CHECK(ble_gap_adv_rsp_set_fields(&response));
    ESP_ERROR_CHECK(ble_gap_adv_start(address_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL));
    ESP_LOGI(TAG, "Advertising " NAME);
}

static void on_sync(void)
{
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &address_type));
    demo_set_ble_stack_ready();
    advertise();
}

static void on_reset(int reason)
{
    demo_set_owner_presence(false);
    owner_bind_pending = false;
    bind_connection = BLE_HS_CONN_HANDLE_NONE;
    reset_stream(true);
    connection = BLE_HS_CONN_HANDLE_NONE;
    for (size_t i = 0; i < MAX_BLE_CONNECTIONS; i++)
        connections[i] = BLE_HS_CONN_HANDLE_NONE;
    ESP_LOGW(TAG, "Host reset: %d", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void bk_ble_start(void)
{
    owner_clear_candidate = owner_clear_stable = demo_owner_clear_button_pressed();
    owner_clear_changed_at = esp_timer_get_time() / 1000;

    ESP_ERROR_CHECK(nvs_open("ble_owner", NVS_READWRITE, &owner_settings));
    size_t owner_size = sizeof(owner_address);
    esp_err_t owner_err = nvs_get_blob(owner_settings, "peer", &owner_address, &owner_size);
    if (owner_err == ESP_OK) {
        ESP_ERROR_CHECK(owner_size == sizeof(owner_address) ? ESP_OK : ESP_ERR_INVALID_SIZE);
        owner_bound = true;
    } else if (owner_err != ESP_ERR_NVS_NOT_FOUND) {
        ESP_ERROR_CHECK(owner_err);
    }
    ESP_ERROR_CHECK(nimble_port_init());
    ble_store_config_init();
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = ble_store_util_status_rr;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_mitm = 0;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(NAME));
    static const uint8_t hid_info[] = {0x11, 0x01, 0x00, 0x02};
    memcpy(hid_params.report_map, hid_consumer_report_map, sizeof(hid_consumer_report_map));
    hid_params.report_map_len = sizeof(hid_consumer_report_map);
    memcpy(&hid_params.hid_info, hid_info, sizeof(hid_info));
    hid_params.proto_mode_present = 1;
    hid_params.proto_mode = BLE_SVC_HID_PROTO_MODE_REPORT;
    hid_params.rpts_len = 1;
    hid_params.rpts[0].id = 1;
    hid_params.rpts[0].type = BLE_SVC_HID_RPT_TYPE_INPUT;
    hid_params.rpts[0].len = 1;
    ESP_ERROR_CHECK(ble_svc_hid_add(hid_params));
    ble_svc_hid_init();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(services));
    ESP_ERROR_CHECK(ble_npl_callout_init(&pump, nimble_port_get_dflt_eventq(), drain, NULL));
    ESP_ERROR_CHECK(ble_npl_callout_init(&disconnect_after_unbind,
                                         nimble_port_get_dflt_eventq(), disconnect_unbound, NULL));
    ESP_ERROR_CHECK(ble_npl_callout_init(&owner_clear_poll,
                                         nimble_port_get_dflt_eventq(), poll_owner_clear_button, NULL));
    ble_npl_callout_reset(&owner_clear_poll, ble_npl_time_ms_to_ticks32(20));
    nimble_port_freertos_init(host_task);
}
