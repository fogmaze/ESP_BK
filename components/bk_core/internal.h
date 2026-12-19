#pragma once

#include "bk_protocol.h"
#include <inttypes.h>

typedef enum {
    CMD_UNKNOWN, CMD_PING, CMD_INFO, CMD_SUBSCRIBE, CMD_STATE,
    CMD_BATTERY, CMD_UNLOCK, CMD_OWNER_ONLY
} bk_command_t;

const char *bk_denied(bk_command_t cmd);
void bk_error(bk_emit_fn emit, uint32_t id, const char *reason);
void bk_send(bk_emit_fn emit, const char *format, ...)
    __attribute__((format(printf, 2, 3)));
void bk_mock_command(bk_session_t *s, bk_command_t cmd, uint32_t id,
                     uint64_t now_ms, bk_emit_fn emit);
