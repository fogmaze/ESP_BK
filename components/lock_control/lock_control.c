#include "lock_control.h"
#include "event_log.h"
#include "motor_power.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"

#define MODE LEDC_LOW_SPEED_MODE
#define CHANNEL LEDC_CHANNEL_0
#define BIT_PIN(p) (1ULL << (p))

static void power_level(bool level)
{
    ESP_ERROR_CHECK(gpio_set_level(BK_MOTOR_POWER, level));
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    accessories_log_event(BK_LOG_MOTOR_POWER, level == BK_MOTOR_POWER_ACTIVE_LEVEL ? 1 : 0);
#endif
}

static void init_pins(void)
{
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    power_level(!BK_MOTOR_POWER_ACTIVE_LEVEL);
    gpio_config_t power = {
        .pin_bit_mask = BIT_PIN(BK_MOTOR_POWER),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = BK_MOTOR_POWER_ACTIVE_LEVEL ? GPIO_PULLUP_DISABLE : GPIO_PULLUP_ENABLE,
        .pull_down_en = BK_MOTOR_POWER_ACTIVE_LEVEL ? GPIO_PULLDOWN_ENABLE : GPIO_PULLDOWN_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&power));
#endif
    ESP_ERROR_CHECK(gpio_set_level(BK_IN3, 0));
    ESP_ERROR_CHECK(gpio_set_level(BK_IN4, 0));
    ESP_ERROR_CHECK(gpio_set_level(BK_AMP_SD, 0));
    gpio_config_t motor = {
        .pin_bit_mask = BIT_PIN(BK_IN3) | BIT_PIN(BK_IN4) | BIT_PIN(BK_AMP_SD),
        .mode = GPIO_MODE_OUTPUT,
        .pull_down_en = GPIO_PULLDOWN_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&motor));
    gpio_config_t limits = {
        .pin_bit_mask = BIT_PIN(BK_LIMIT_OPEN) | BIT_PIN(BK_LIMIT_CLOSED),
        .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE
    };
    ESP_ERROR_CHECK(gpio_config(&limits));
}

enum position read_limits(void)
{
    return (!gpio_get_level(BK_LIMIT_OPEN) ? OPEN : 0) |
           (!gpio_get_level(BK_LIMIT_CLOSED) ? CLOSED : 0);
}

void lock_control_init(void)
{
    init_pins();
    ledc_timer_config_t timer = {
        .speed_mode = MODE, .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_14_BIT, .freq_hz = 50,
        .clk_cfg = LEDC_AUTO_CLK
    };
    ESP_ERROR_CHECK(ledc_timer_config(&timer));
    ledc_channel_config_t channel = {
        .gpio_num = BK_SERVO, .speed_mode = MODE, .channel = CHANNEL,
        .timer_sel = LEDC_TIMER_0, .duty = 0
    };
    ESP_ERROR_CHECK(ledc_channel_config(&channel));
    ESP_ERROR_CHECK(ledc_stop(MODE, CHANNEL, 0));
}

static void servo_angle(int angle)
{
    if (angle) {
        unsigned us = 1500 + (angle - 90) * 1000 / 90;
        ESP_ERROR_CHECK(ledc_set_duty(MODE, CHANNEL, (us * 16384 + 10000) / 20000));
        ESP_ERROR_CHECK(ledc_update_duty(MODE, CHANNEL));
    } else {
        ESP_ERROR_CHECK(ledc_stop(MODE, CHANNEL, 0));
    }
}

void drive_servo(int angle)
{
    static int previous;
    int before = previous;
    if (angle) accessories_set_log_write_safe(false);
    apply_servo_output(&previous, angle, power_level, servo_angle);
    if (previous != before) accessories_log_event(BK_LOG_SERVO, angle);
}
void drive_core(int direction)
{
    static int previous;
    if (direction == previous) return;
    if (direction) accessories_set_log_write_safe(false);
    ESP_ERROR_CHECK(gpio_set_level(BK_IN3, 0));
    ESP_ERROR_CHECK(gpio_set_level(BK_IN4, 0));
#ifdef BK_MOTOR_POWER_ACTIVE_LEVEL
    power_level(direction ? BK_MOTOR_POWER_ACTIVE_LEVEL : !BK_MOTOR_POWER_ACTIVE_LEVEL);
#endif
    if (direction) ESP_ERROR_CHECK(gpio_set_level(direction > 0 ? BK_IN4 : BK_IN3, 1));
    previous = direction;
    accessories_log_event(BK_LOG_MOTOR, direction);
}
