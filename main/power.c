/* Switching the board off, see power.h. */
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_sleep.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "soc/soc_caps.h"
#if SOC_WIFI_SUPPORTED
#include "esp_ota_ops.h"
#include "esp_wifi.h"
#include "matter.h"
#endif
#include "settings.h"
#include "rs232.h"
#include "slink.h"
#include "net.h"
#include "oplog.h"
#include "power.h"

static const char *TAG = "power";
static volatile bool s_pending;

const char *power_sleep_name(int mode) { return mode == SLEEP_DEEP ? "DEEP" : mode == SLEEP_LIGHT ? "LIGHT" : "OFF"; }

int power_wake_gpio(void) { return rs232_active() ? g_set.wake_gpio : slink_get_gpio(); }

/* The level of the wake-up line: a pin of its own is first made an input with the pull-up. */
static int wake_level(int g)
{
    if (g == slink_get_gpio()) return slink_line_level();
    gpio_set_direction(g, GPIO_MODE_INPUT);
    gpio_pullup_en(g);
    gpio_pulldown_dis(g);
    vTaskDelay(pdMS_TO_TICKS(10));
    return gpio_get_level(g);
}

/* A task of its own, with its stack in the internal RAM: it writes the flash and stops the services (the caller may be one of them). */
static void sleep_task(void *arg)
{
    const int mode = (int)(intptr_t)arg;
    vTaskDelay(pdMS_TO_TICKS(1500));
    oplog_flush();
    net_suspend(true);                                   /* Bluetooth, web, MQTT ... and then the WiFi */
    vTaskDelay(pdMS_TO_TICKS(300));

    const int g = power_wake_gpio();
    if (g < 0 || wake_level(g) != 1) {                   /* busy (or held low): sleeping now would wake at once */
        ESP_LOGW(TAG, "not sleeping: the wake-up line is low");
    } else if (mode == SLEEP_DEEP) {
        if (slink_sleep_arm_deep(g) == 0) esp_deep_sleep_start();          /* does not return: the wake-up is a restart */
        ESP_LOGE(TAG, "cannot arm the wake-up");
    } else if (slink_sleep_arm_light(g) == 0) {
        esp_err_t e = esp_light_sleep_start();           /* returns when the line goes low */
        slink_sleep_resume_light(g, e == ESP_OK);           /* first thing: the frame is still coming in */
        ESP_LOGI(TAG, "light sleep ended (%s)", esp_err_to_name(e));
    }

    net_suspend(false);
    s_pending = false;
    vTaskDelete(NULL);
}

const char *power_sleep(void)
{
    const int mode = g_set.sleep_mode;
    if (mode != SLEEP_DEEP && mode != SLEEP_LIGHT) return "switching off is disabled (SLEEP DEEP or SLEEP LIGHT enables it)";
    if (s_pending) return "already going to sleep";
    const int g = power_wake_gpio();
    if (g < 0) return "with RS-232C the amplifier never speaks first: set a wake-up pin first (SLEEP WAKE <gpio>: the 12 V trigger through an optocoupler, or a button to GND)";
    if (slink_test_active()) return "a line test is running (BLINK OFF / LEVEL OFF)";
    if (wake_level(g) != 1) return rs232_active() ? "the wake-up line is low (trigger on: is the amplifier on?): the board would wake up at once" : "the S-Link line is low: the board would wake up at once";
    if (mode == SLEEP_DEEP && !esp_sleep_is_valid_wakeup_gpio(g)) return "this GPIO cannot wake the chip from deep sleep: use SLEEP LIGHT";
#if SOC_WIFI_SUPPORTED
    if (mode == SLEEP_LIGHT && matter_running()) return "light sleep is not available while Matter is on: use SLEEP DEEP";
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY)
        return "the new firmware is not confirmed yet: retry in a minute";
#endif
    s_pending = true;
    if (xTaskCreate(sleep_task, "slink_sleep", 6144, (void *)(intptr_t)mode, 5, NULL) != pdPASS) { s_pending = false; return "no memory"; }
    return NULL;
}
