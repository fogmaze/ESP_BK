#pragma once
#include <stddef.h>

void demo_start(void);
void demo_disconnect(void);
const char *demo_request(const char *cmd, const char *topic, char *data, size_t capacity);
