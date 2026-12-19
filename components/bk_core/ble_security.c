#include "internal.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

bool bk_development_mode(void)
{
#if defined(CONFIG_BK_BLE_DEVELOPMENT_MODE) && CONFIG_BK_BLE_DEVELOPMENT_MODE
    return true;
#else
    return false;
#endif
}

const char *bk_denied(bk_command_t cmd)
{
    if (cmd == CMD_PING || cmd == CMD_INFO) return NULL;
    if (cmd == CMD_UNKNOWN) return "unknown_command";
    // OWNER stays closed until the device can actually verify its owner.
    if (!bk_development_mode()) return "authentication_required";
    switch (cmd) {
    case CMD_SUBSCRIBE:
    case CMD_STATE:
    case CMD_BATTERY:
    case CMD_UNLOCK:
        return NULL;
    default:
        return "mode_restricted";
    }
}
