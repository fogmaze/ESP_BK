#pragma once
#include <stdint.h>
#include <stdbool.h>

enum position { CLEAR, OPEN, CLOSED, INVALID, UNKNOWN };
void lock_control_init(void);
enum position read_limits(void);
void drive_servo(int angle);
void drive_core(int direction);
