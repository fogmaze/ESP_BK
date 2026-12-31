#include "bk_ble.h"
#include "bk_protocol.h"
#ifdef BK_PHYSICAL_DEMO
#include "demo.h"
#endif
#include "esp_log.h"
#include "esp_timer.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <string.h>

#define TAG "bk_ble"
#define NAME "BK_ESP"
#define UART_UUID(n) BLE_UUID128_INIT(0x9e,0xca,0xdc,0x24,0x0e,0xe5,0xa9,0xe0, \
                                     0x93,0xf3,0xa3,0xb5,(n),0x00,0x40,0x6e)
static const ble_uuid128_t service = UART_UUID(1);
static const ble_uuid128_t rx = UART_UUID(2);
static const ble_uuid128_t tx = UART_UUID(3);
static uint16_t tx_handle, connection = BLE_HS_CONN_HANDLE_NONE;
static uint8_t address_type;
static bool notify_enabled;
static bk_session_t session;
static struct ble_npl_callout pump;

// All producers and the drain run on the NimBLE host event queue. A bounded
// byte ring lets us retry an unsent fragment without interleaving JSON lines.
static struct {
    uint8_t bytes[4096];
    size_t head, used;
    unsigned retries;
    bool overflow;
} out;

static uint64_t now_ms(void)
{
    return esp_timer_get_time() / 1000;
}

static void reset_stream(void)
{
    memset(&out, 0, sizeof(out));
    bk_session_reset(&session);
#ifdef BK_PHYSICAL_DEMO
    demo_disconnect();
    session.demo = demo_request;
#endif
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
    if (!ble_npl_callout_is_active(&pump) && (out.used || session.next_ms || out.overflow)) {
        unsigned delay = out.used || out.overflow ? 10 : 50;
        ble_npl_callout_reset(&pump, ble_npl_time_ms_to_ticks32(delay));
    }
}

static void drain(struct ble_npl_event *event)
{
    if (!notify_enabled) return;
    bk_tick(&session, now_ms(), enqueue);
    if (out.overflow || out.retries >= 100) {
        ESP_LOGW(TAG, "TX backlog, disconnecting");
        reset_stream();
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
    uint8_t data[BK_RX_MAX];
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctx->om, data, sizeof(data), &len))
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    struct ble_gap_conn_desc desc;
    if (!ble_gap_conn_find(conn, &desc)) session.encrypted = desc.sec_state.encrypted;
    bk_receive(&session, data, len, now_ms(), enqueue);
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
             .flags = BLE_GATT_CHR_F_NOTIFY, .val_handle = &tx_handle},
            {0}
        }
    },
    {0}
};

static void advertise(void);

static int gap_event(struct ble_gap_event *e, void *arg)
{
    switch (e->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (e->connect.status) {
            advertise();
            break;
        }
        reset_stream();
        connection = e->connect.conn_handle;
        ESP_LOGI(TAG, "Connected: %u", connection);
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (e->subscribe.conn_handle == connection && e->subscribe.attr_handle == tx_handle) {
            if (!e->subscribe.cur_notify) reset_stream();
            else notify_enabled = true;
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        reset_stream();
        connection = BLE_HS_CONN_HANDLE_NONE;
        ESP_LOGI(TAG, "Disconnected (%d)", e->disconnect.reason);
        advertise();
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        break;
    }
    return 0;
}

static void advertise(void)
{
    if (connection != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;
    struct ble_hs_adv_fields fields = {
        .flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP,
        .uuids128 = &service, .num_uuids128 = 1, .uuids128_is_complete = 1,
        .name = (const uint8_t *)NAME, .name_len = sizeof(NAME) - 1, .name_is_complete = 1
    };
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND, .disc_mode = BLE_GAP_DISC_MODE_GEN
    };
    ESP_ERROR_CHECK(ble_gap_adv_set_fields(&fields));
    ESP_ERROR_CHECK(ble_gap_adv_start(address_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL));
#ifdef BK_SERVO_DEMO
    ESP_LOGI(TAG, "Advertising " NAME " (SG90 bench)");
#elif defined(BK_PHYSICAL_DEMO)
    ESP_LOGI(TAG, "Advertising " NAME " (N20 bench)");
#else
    ESP_LOGI(TAG, "Advertising " NAME " (%s)", bk_development_mode() ? "DEV" : "OWNER");
#endif
}

static void on_sync(void)
{
    ESP_ERROR_CHECK(ble_hs_util_ensure_addr(0));
    ESP_ERROR_CHECK(ble_hs_id_infer_auto(0, &address_type));
    advertise();
}

static void on_reset(int reason)
{
    reset_stream();
    connection = BLE_HS_CONN_HANDLE_NONE;
    ESP_LOGW(TAG, "Host reset: %d", reason);
}

static void host_task(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void bk_ble_start(void)
{
    ESP_ERROR_CHECK(nimble_port_init());
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.sm_bonding = 0;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ESP_ERROR_CHECK(ble_svc_gap_device_name_set(NAME));
    ESP_ERROR_CHECK(ble_gatts_count_cfg(services));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(services));
    ESP_ERROR_CHECK(ble_npl_callout_init(&pump, nimble_port_get_dflt_eventq(), drain, NULL));
    nimble_port_freertos_init(host_task);
}
