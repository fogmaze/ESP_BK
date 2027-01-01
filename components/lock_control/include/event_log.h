#pragma once
#include <stdbool.h>

typedef enum {
    BK_LOG_BOOT = 1,
    BK_LOG_BLE_CONNECTED,
    BK_LOG_BLE_DISCONNECTED,
    BK_LOG_LOCK_REQUEST,
    BK_LOG_LOCK_PHASE,
    BK_LOG_MOTOR,
    BK_LOG_SERVO,
    BK_LOG_BUTTON,
    BK_LOG_TOUCH,
    BK_LOG_TILT,
    BK_LOG_WARNING_LED,
    BK_LOG_AUDIO,
    BK_LOG_BATTERY,
    BK_LOG_ERROR,
    BK_LOG_MOTOR_POWER,
    BK_LOG_LIMIT,
} bk_log_event_t;

void accessories_log_event(bk_log_event_t event, int value);
void accessories_set_log_write_safe(bool safe);
