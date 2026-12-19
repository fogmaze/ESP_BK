// Host adapter for the production protocol. Lines are reset or "time_ms [hex]".
#include "bk_protocol.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void output(const char *line, size_t length)
{
    fwrite(line, 1, length, stdout);
}

int main(void)
{
    bk_session_t session;
    char input[4096];
    uint8_t bytes[1536];
    bk_session_reset(&session);
    while (fgets(input, sizeof input, stdin)) {
        if (input[0] == 'R') {
            bk_session_reset(&session);
        } else {
            char *hex;
            unsigned long time = strtoul(input, &hex, 10);
            size_t count = 0;
            if (*hex == ' ') {
                hex++;
                while (count < sizeof bytes && hex[0] && hex[1]) {
                    unsigned byte;
                    if (sscanf(hex, "%2x", &byte) != 1) break;
                    bytes[count++] = byte;
                    hex += 2;
                }
            }
            bk_receive(&session, bytes, count, time, output);
            bk_tick(&session, time, output);
        }
        puts(".");
        fflush(stdout);
    }
    return 0;
}
