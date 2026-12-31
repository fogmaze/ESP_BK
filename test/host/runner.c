#include "bk_protocol.h"
#include <stdio.h>

static void output(const char *line, size_t length)
{
    fwrite(line, 1, length, stdout);
}

static const char *handle(const char *cmd, const char *topic, char *data, size_t capacity)
{
    snprintf(data, capacity, "{\"cmd\":\"%s\",\"topic\":\"%s\"}", cmd, topic);
    return NULL;
}

int main(void)
{
    bk_session_t session;
    bk_session_reset(&session);
    session.demo = handle;
    char input[4096];
    while (fgets(input, sizeof(input), stdin)) {
        for (char *hex = input; hex[0] && hex[1]; hex += 2) {
            unsigned byte;
            if (sscanf(hex, "%2x", &byte) != 1) break;
            uint8_t value = byte;
            bk_receive(&session, &value, 1, output);
        }
        puts(".");
        fflush(stdout);
    }
}
