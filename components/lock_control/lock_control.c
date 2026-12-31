#include "lock_control.h"
#include "n20.h"
#include "motor_power.h"
#include "board_pins.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/uart.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

#define MODE LEDC_LOW_SPEED_MODE
#define CHANNEL LEDC_CHANNEL_0
#define BIT_PIN(p) (1ULL << (p))

typedef struct {
    bench_t state;
    const char *message;
    int64_t time;
} report_t;

static QueueHandle_t reports;
static bench_t bench = BENCH_INIT;

static void report(const char *message, int64_t now)
{
    report_t item = { bench, message, now };
    // Never wait on the terminal while driving the mechanism.
    xQueueSend(reports, &item, 0);
}

static void power_level(bool level)
{
    ESP_ERROR_CHECK(gpio_set_level(BK_MOTOR_POWER, level));
}

void n20_init(void)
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
    gpio_config_t motor = {
        .pin_bit_mask = BIT_PIN(BK_IN3) | BIT_PIN(BK_IN4),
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

static void motor_direction(int direction)
{
    ESP_ERROR_CHECK(gpio_set_level(BK_IN3, 0));
    ESP_ERROR_CHECK(gpio_set_level(BK_IN4, 0));
    if (direction) ESP_ERROR_CHECK(gpio_set_level(direction > 0 ? BK_IN4 : BK_IN3, 1));
}

enum position n20_read(void)
{
    return (!gpio_get_level(BK_LIMIT_OPEN) ? OPEN : 0) |
           (!gpio_get_level(BK_LIMIT_CLOSED) ? CLOSED : 0);
}

void lock_control_bench_init(void)
{
    n20_init();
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

static motor_output_t output;

void demo_drive(int direction, int angle)
{
    apply_motor_outputs(&output, direction, angle, power_level, motor_direction, servo_angle);
}

static void drive(void)
{
    apply_motor_outputs(&output, bench.direction, bench.op == SERVO ? bench.angle : 0,
                        power_level, motor_direction, servo_angle);
}

static void receive(uint8_t c, int64_t now)
{
    static char line[48];
    static size_t length;
    static bool discard;
    if (c == '!' || c == 3) {
        bench_command(&bench, "stop", now);
        drive();
        report("stop", now);
        discard = true;
    } else if (c == '\r' || c == '\n') {
        if (discard || length) {
            line[length] = 0;
            const char *result = discard ? "discarded" :
                !strcmp(line, "help") ? "help" : bench_command(&bench, line, now);
            drive();
            report(result, now);
        }
        discard = false;
        length = 0;
    } else if (c < 32 || c > 126 || length >= sizeof(line)-1) {
        discard = true;
    } else if (!discard) {
        line[length++] = c;
    }
}

static void wake(void *task)
{
    xTaskNotifyGive((TaskHandle_t)task);
}

static void control(void *unused)
{
    esp_timer_handle_t timer;
    esp_timer_create_args_t args = {
        .callback = wake, .arg = xTaskGetCurrentTaskHandle(), .name = "bench"
    };
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(timer, 1000));
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        int64_t now = esp_timer_get_time() / 1000;
        enum position raw = n20_read();
        enum position old = bench.position, previous_raw = bench.raw;
        const char *event = bench_tick(&bench, raw, now);
        drive();
        if (event) report(event, now);
        else if (bench.watch && (previous_raw != bench.raw || old != bench.position))
            report("limit", now);
        uint8_t data[32];
        int count = uart_read_bytes(UART_NUM_0, data, sizeof(data), 0);
        for (int i = 0; i < count; ++i) receive(data[i], now);
    }
}

void lock_control_bench(void)
{

    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 1024, 0, 0, NULL, 0));
    reports = xQueueCreate(16, sizeof(report_t));
    ESP_ERROR_CHECK(reports ? ESP_OK : ESP_ERR_NO_MEM);
    puts("BK_ESP BENCH ONLY - isolate wheel, remove linkage. D32/D23 active LOW. BLE OFF. help / ! stop");
    BaseType_t ok = xTaskCreate(control, "lock_control", 4096, NULL, 10, NULL);
    ESP_ERROR_CHECK(ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    static const char *ops[] = {"idle","jog","servo","timed","reference","travel","verify"};
    static const char *positions[] = {"unknown","open","closed","invalid","unknown"};
    report_t r;
    while (xQueueReceive(reports, &r, portMAX_DELAY)) {
        const bench_t *s = &r.state;
        if (!strcmp(r.message, "help")) {
            puts("status | limit (toggle) | stop | ! | reset (both released)\n"
                 "One command per arm within 15s. Isolated bench only.\n"
                 "3500ms max, visually confirm START side and latch clear:\n"
                 "arm timed open -> motor forward | arm timed closed -> motor reverse\n"
                 "reference -> move rack manually to switch and release (motor power off)\n"
                 "arm clear open OR arm clear closed -> travel\n"
                 "arm unloaded -> motor forward 10..100 | motor reverse 10..100 (ms)\n"
                 "arm detached -> servo 45..135 | servo +5 | servo -5. servo off = stop");
        }
        printf("%lldms %s D32=%d D23=%d pos=%s last_endpoint=%s ref=%d op=%s motor=%d pwm=%d last_deg=%d fault=%s\n",
               (long long)r.time, r.message, !(s->raw & OPEN), !(s->raw & CLOSED),
               positions[s->position], positions[s->last_endpoint], s->referenced,
               ops[s->op], s->direction, s->op == SERVO, s->angle, s->fault ? s->fault : "none");
    }
}
