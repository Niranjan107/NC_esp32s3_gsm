/**
 * @file link_mode.c
 * @brief Bring up exactly one connectivity stack (see link_mode.h).
 */
#include "link_mode.h"
#include "device_config.h"
#include "cmd_parser.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>

#ifdef CONFIG_NCLE_GSM_ENABLE
#include "gsm.h"
#include "gsm_task.h"
#endif
#ifdef CONFIG_NCLE_WIFI_ENABLE
#include "wifi_sta.h"
#include "wifi_sta_task.h"
#include "wifi_sta_config.h"
#endif

static const char *TAG = "LINK_MODE";

/* What is actually running, which is not always what is stored: a failed
 * switch leaves the old stack up and the old mode in NVS. */
static uint8_t s_running = LINK_MODE_OFF;

uint8_t link_mode_current(void)
{
    return s_running;
}

/* ------------------------------------------------------------------------ */
/* Bring up                                                                  */
/* ------------------------------------------------------------------------ */

static esp_err_t bring_up(uint8_t mode)
{
    switch (mode) {

#ifdef CONFIG_NCLE_GSM_ENABLE
    case LINK_MODE_GSM: {
        /* A user who sent gsm_disable stays disabled. link_mode selects WHICH
         * stack may run; gsm_enable/gsm_disable is a separate, older switch
         * for whether GSM runs at all, and silently undoing it here would
         * override a deliberate choice at the next power cycle. */
        if (!gsm_is_enabled_pref()) {
            ESP_LOGI(TAG, "mode gsm, but GSM is disabled by the user "
                          "- send 'gsm_enable' to turn it on");
            s_running = LINK_MODE_GSM;      /* the selection stands */
            return ESP_OK;
        }

        gsm_net_link_register();

        esp_err_t err = gsm_task_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "GSM start failed: %s", esp_err_to_name(err));
            return err;
        }
        s_running = LINK_MODE_GSM;
        ESP_LOGI(TAG, "mode: gsm");
        return ESP_OK;
    }
#endif

#ifdef CONFIG_NCLE_WIFI_ENABLE
    case LINK_MODE_WIFI: {
        /* esp_wifi_init() runs inside the task's first iteration - this is
         * where the ~81 KB goes, and nothing before this line has spent it. */
        wifi_net_link_register();

        esp_err_t err = ncle_wifi_sta_task_start();
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "WiFi start failed: %s", esp_err_to_name(err));
            return err;
        }
        s_running = LINK_MODE_WIFI;
        ESP_LOGI(TAG, "mode: wifi");
        return ESP_OK;
    }
#endif

    case LINK_MODE_OFF:
        s_running = LINK_MODE_OFF;
        ESP_LOGI(TAG, "mode: off - readings go to the app over BLE");
        return ESP_OK;

    default:
        /* Includes wifi on a build without CONFIG_NCLE_WIFI_ENABLE. */
        ESP_LOGE(TAG, "mode %u is not available in this build", (unsigned)mode);
        return ESP_ERR_NOT_SUPPORTED;
    }
}

/* ------------------------------------------------------------------------ */
/* Tear down                                                                 */
/* ------------------------------------------------------------------------ */

static esp_err_t tear_down(uint8_t mode)
{
    switch (mode) {

#ifdef CONFIG_NCLE_GSM_ENABLE
    case LINK_MODE_GSM:
        ESP_LOGI(TAG, "stopping GSM");
        /* Blocks until the task has exited and released the modem. gsm_deinit
         * leaves data mode first, so this is safe with the link up. */
        return gsm_task_stop();
#endif

#ifdef CONFIG_NCLE_WIFI_ENABLE
    case LINK_MODE_WIFI:
        ESP_LOGI(TAG, "stopping WiFi");
        return ncle_wifi_sta_task_stop();
#endif

    case LINK_MODE_OFF:
    default:
        return ESP_OK;
    }
}

/* ------------------------------------------------------------------------ */
/* Commands                                                                  */
/* ------------------------------------------------------------------------ */

/* The switch blocks for seconds - powering the modem down, waiting for a task
 * to exit - and it runs on whatever task delivered the command. For BLE that
 * is the command parser, which must stay responsive: the operator needs to be
 * able to send another command if this one strands them. So the work happens
 * on a short-lived task of its own and the set_mode reply goes out first. */
static volatile bool s_switching = false;
static portMUX_TYPE s_switch_mux = portMUX_INITIALIZER_UNLOCKED;

/* Claim "a switch is in progress". Atomic, because the wifi-mode modem check
 * starts from the timer task while set_mode arrives on the command task. */
static bool try_begin_switch(void)
{
    bool ok = false;
    taskENTER_CRITICAL(&s_switch_mux);
    if (!s_switching) {
        s_switching = true;
        ok = true;
    }
    taskEXIT_CRITICAL(&s_switch_mux);
    return ok;
}

static void link_switch_task(void *arg)
{
    uint8_t mode = (uint8_t)(uintptr_t)arg;
    /* Let the set_mode reply leave before the link it may travel on goes down. */
    vTaskDelay(pdMS_TO_TICKS(300));
    link_mode_switch(mode);
    s_switching = false;
    vTaskDelete(NULL);
}

#ifdef CONFIG_NCLE_GSM_ENABLE
/* Booted in clv4 or wifi (GSM not in use): the ESP32's reset can wake the
 * modem, which would then sit idle on the battery. Check once and switch it
 * off. Marked as a switch in progress so a set_mode arriving meanwhile is told
 * "busy" instead of opening the modem twice.
 *
 * arg != NULL = wifi mode: use the light raw-UART check. esp_modem needs
 * ~20 KB, which wifi mode does not have once WiFi + TLS are up (HW 2026-12-08:
 * TLS alloc failures, then an esp_modem abort() crash loop). */
static volatile uint8_t s_pending = 0xFF;   /* switch asked for meanwhile */

static void modem_off_task(void *arg)
{
    if (arg != NULL) {
        gsm_ensure_off_light();
    } else {
        gsm_ensure_off();
    }
    if (s_pending != 0xFF) {
        uint8_t mode = s_pending;
        s_pending = 0xFF;
        link_mode_switch(mode);
    }
    s_switching = false;
    vTaskDelete(NULL);
}

/* Booted in wifi: the same check, but NOT while the first TLS handshake runs.
 * Even the light check's task + UART driver (~6 KB) running alongside it made
 * the handshake fail (HW 2026-12-08: "PK verify failed 0x4290", server 15 s
 * late). So a 1 s esp_timer - no stack of its own; esp_timer is already running,
 * unlike FreeRTOS software timers, whose service task alone cost ~5 KB of heap -
 * waits until the server is connected (or 30 s, e.g. wrong WiFi password: then
 * there is no TLS to disturb) and only then starts the check. */
static link_mode_ready_fn_t s_cloud_ready_fn = NULL;
static esp_timer_handle_t   s_check_timer    = NULL;
static uint32_t             s_check_ticks    = 0;

#define MODEM_CHECK_WAIT_S   30    /* start anyway after this */
#define MODEM_CHECK_GIVEUP_S 120   /* a switch kept us busy - stop trying */

static void modem_check_timer_cb(void *arg)
{
    (void)arg;
    s_check_ticks++;

    if (s_check_ticks > MODEM_CHECK_GIVEUP_S) {
        esp_timer_stop(s_check_timer);
        return;
    }
    if (s_running != LINK_MODE_WIFI) {
        /* Switched away (to gsm / clv4): those paths handle the modem. */
        if (!s_switching) esp_timer_stop(s_check_timer);
        return;
    }
    bool ready = s_cloud_ready_fn != NULL && s_cloud_ready_fn();
    if (!ready && s_check_ticks < MODEM_CHECK_WAIT_S) {
        return;
    }
    if (!try_begin_switch()) {
        return;                         /* a switch is running - next tick */
    }
    if (xTaskCreate(modem_off_task, "modem_off", 4096, (void *)1, 4, NULL) != pdPASS) {
        s_switching = false;
        return;                         /* no memory now - next tick */
    }
    esp_timer_stop(s_check_timer);      /* one-shot job done (handle kept) */
}
#endif

void link_mode_set_cloud_ready_fn(link_mode_ready_fn_t fn)
{
#ifdef CONFIG_NCLE_GSM_ENABLE
    s_cloud_ready_fn = fn;
#else
    (void)fn;
#endif
}

/* cmd_link_select_fn_t for set_mode gsm / wifi / clv4 (see cmd_parser.h). */
static esp_err_t link_select(const char *link, bool apply, bool *switching)
{
    uint8_t mode;
    if (strcmp(link, "gsm") == 0) {
        mode = LINK_MODE_GSM;
    } else if (strcmp(link, "off") == 0) {
        mode = LINK_MODE_OFF;          /* clv4: no radio, phone only */
#ifdef CONFIG_NCLE_WIFI_ENABLE
    } else if (strcmp(link, "wifi") == 0) {
        mode = LINK_MODE_WIFI;
#endif
    } else {
        /* Includes "wifi" on a build without WiFi. */
        return ESP_ERR_NOT_SUPPORTED;
    }

    if (s_switching) {
        return ESP_ERR_NOT_FINISHED;
    }

    if (!apply) {
#ifdef CONFIG_NCLE_WIFI_ENABLE
        /* Not a refusal: wifi with no network saved is allowed, because the
         * app's flow is "toggle to WiFi, THEN enter the name and password"
         * (wifi_config, which tests them at once while WiFi is running). The
         * caller only reports it, so the app knows to show the WiFi screen. */
        if (mode == LINK_MODE_WIFI) {
            char ssid[WIFI_STA_SSID_MAX + 1] = {0};
            char pass[WIFI_STA_PASSWORD_MAX + 1] = {0};
            if (ncle_wifi_sta_config_load(ssid, pass) != ESP_OK || ssid[0] == '\0') {
                return ESP_ERR_INVALID_STATE;
            }
        }
#endif
        return ESP_OK;
    }

    if (mode == s_running) {
        if (switching) *switching = false;
        return ESP_OK;
    }

    if (!try_begin_switch()) {
        return ESP_ERR_NOT_FINISHED;
    }
    if (xTaskCreate(link_switch_task, "link_switch", 4096,
                    (void *)(uintptr_t)mode, 5, NULL) != pdPASS) {
        s_switching = false;
        ESP_LOGE(TAG, "could not start the switch task - staying in %s",
                 config_link_mode_name(s_running));
        if (switching) *switching = false;
        return ESP_FAIL;
    }
    if (switching) *switching = true;
    return ESP_OK;
}

/* ------------------------------------------------------------------------ */
/* Public                                                                    */
/* ------------------------------------------------------------------------ */

esp_err_t link_mode_start(void)
{
    /* The radio is chosen by set_mode gsm / set_mode wifi - there is no
     * separate link command, so field staff have one setting, not two. */
    cmd_parser_set_link_select_fn(link_select);

#ifdef CONFIG_NCLE_WIFI_ENABLE
    /* Register the WiFi commands in EVERY mode, not just wifi mode. The
     * operator has to be able to enter an SSID while the device is still on
     * gsm - otherwise switching to wifi could never work the first time, and
     * there would be no way out of a site whose SIM has failed. */
    wifi_commands_register();
#endif

    uint8_t mode = config_get_link_mode();
    ESP_LOGI(TAG, "stored mode: %s", config_link_mode_name(mode));

#ifndef CONFIG_NCLE_WIFI_ENABLE
    /* A device flashed with a WiFi build, switched to wifi, then re-flashed
     * with a GSM-only build would read wifi from NVS and find no stack to
     * start. Rewrite the stored mode rather than falling back on every boot
     * for the rest of the device's life. */
    if (mode == LINK_MODE_WIFI) {
        ESP_LOGW(TAG, "stored mode is wifi but this build has no WiFi - using gsm");
        mode = LINK_MODE_GSM;
        config_set_link_mode(LINK_MODE_GSM);
    }
#endif

    esp_err_t err = bring_up(mode);

#ifdef CONFIG_NCLE_GSM_ENABLE
    if (err == ESP_OK && mode == LINK_MODE_WIFI) {
        const esp_timer_create_args_t targs = {
            .callback = modem_check_timer_cb,
            .name     = "modem_chk",
        };
        if (esp_timer_create(&targs, &s_check_timer) != ESP_OK ||
            esp_timer_start_periodic(s_check_timer, 1000 * 1000) != ESP_OK) {
            ESP_LOGW(TAG, "GSM modem check (wifi) could not be scheduled");
        }
    }
    if (err == ESP_OK && mode == LINK_MODE_OFF) {
        s_switching = true;
        if (xTaskCreate(modem_off_task, "modem_off", 4096, NULL, 4, NULL) != pdPASS) {
            s_switching = false;
        }
    }
#endif

    if (err != ESP_OK && mode != LINK_MODE_GSM) {
        /* The stored mode would not start. Fall back to gsm rather than leave
         * the device with no link at all - BLE works either way, but a device
         * that can reach the cloud is worth more than one that cannot, and the
         * operator can switch again from the app.
         *
         * The stored mode is deliberately NOT rewritten: the failure may be
         * temporary (a router that is down), and overwriting the operator's
         * choice because of one bad boot would be worse than retrying it. */
        ESP_LOGW(TAG, "stored mode %s failed to start - falling back to gsm",
                 config_link_mode_name(mode));
        err = bring_up(LINK_MODE_GSM);
    }

    return err;
}

esp_err_t link_mode_switch(uint8_t mode)
{
    if (mode > LINK_MODE_OFF) {
        return ESP_ERR_INVALID_ARG;
    }
    if (mode == s_running) {
        ESP_LOGI(TAG, "already in %s", config_link_mode_name(mode));
        return ESP_OK;
    }

    ESP_LOGI(TAG, "switching %s -> %s",
             config_link_mode_name(s_running), config_link_mode_name(mode));

    /* Down before up, always. The two stacks must never be initialised at the
     * same time - see the header. */
    const uint8_t previous = s_running;

    esp_err_t err = tear_down(previous);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "teardown of %s failed (%s) - staying put",
                 config_link_mode_name(previous), esp_err_to_name(err));
        return err;
    }
    s_running = LINK_MODE_OFF;

    /* Let the outgoing stack's memory actually come back before asking for the
     * incoming one's. The teardown has already waited for the task to exit;
     * this covers the deferred frees behind it. */
    vTaskDelay(pdMS_TO_TICKS(500));
    ESP_LOGI(TAG, "free heap after teardown: %u bytes",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_DEFAULT));

    err = bring_up(mode);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "bring-up of %s failed (%s) - returning to %s",
                 config_link_mode_name(mode), esp_err_to_name(err),
                 config_link_mode_name(previous));
        /* Best effort. If this fails too the device is left on BLE only, which
         * the operator can see and fix - better than a half-initialised stack. */
        bring_up(previous);
        return err;
    }

    /* Persist only on success: a mode that would not start must not be what
     * the device boots into next time. */
    config_set_link_mode(mode);
    ESP_LOGI(TAG, "mode %s stored", config_link_mode_name(mode));
    return ESP_OK;
}

esp_err_t link_mode_request(uint8_t mode)
{
#ifdef CONFIG_NCLE_GSM_ENABLE
    if (s_switching) {
        /* The clv4 modem check holds the modem; it runs this when done. */
        s_pending = mode;
        return ESP_OK;
    }
#endif
    if (mode == s_running) {
        return ESP_OK;
    }
    if (!try_begin_switch()) {
#ifdef CONFIG_NCLE_GSM_ENABLE
        s_pending = mode;   /* the wifi modem check just started; it runs this */
#endif
        return ESP_OK;
    }
    if (xTaskCreate(link_switch_task, "link_switch", 4096,
                    (void *)(uintptr_t)mode, 5, NULL) != pdPASS) {
        s_switching = false;
        return ESP_FAIL;
    }
    return ESP_OK;
}
