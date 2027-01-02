#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define BK_RX_MAX 512
#define BK_TX_MAX 1024

// One session per link. Only the BLE host event loop accesses it.
typedef struct {
    const char *(*demo)(const char *cmd, const char *topic, char *data, size_t capacity);
    uint32_t demo_last_id;
    char line[BK_RX_MAX + 1];
    size_t used;
    bool discard;
    bool encrypted;
    bool bonded;
} bk_session_t;

// The consumer copies a whole JSON line, including LF, before returning.
typedef void (*bk_emit_fn)(const char *line, size_t length);
void bk_session_reset(bk_session_t *session);
void bk_receive(bk_session_t *session, const uint8_t *bytes, size_t length,
                bk_emit_fn emit);
