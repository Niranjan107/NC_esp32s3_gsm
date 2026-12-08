/**
 * @file main.c
 * @brief NCLite ESP32-S3 - Main Application Entry Point
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * This is the main entry point for the NCLite ESP32-S3 dairy connector.
 * It initializes all hardware components and starts the system.
 *
 * ============================================================================
 * WHAT THIS FILE DOES:
 * ============================================================================
 * 1. Initializes NVS (Non-Volatile Storage) for saving configurations
 * 2. Initializes USB console for debugging and JSON commands
 * 3. Initializes BLE for mobile app communication
 * 4. Initializes WM (Weighing Machine) UART for weight data
 * 5. Initializes MA (Milk Analyzer) UART for milk quality data
 * 6. Initializes Printer UART for receipt printing
 * 7. Runs LED task for status indication
 * 8. Runs console task for processing JSON commands
 *
 * ============================================================================
 * DATA FLOW:
 * ============================================================================
 * - WM/MA data → UART → JSON → BLE → Mobile App
 * - Mobile App → BLE → JSON Command → cmd_parser → Action
 *
 * ============================================================================
 * RELATED FILES:
 * ============================================================================
 * - ble_spp.c     : BLE communication with mobile app
 * - cmd_parser.c  : JSON command processing
 * - wm_uart.c     : Weighing Machine UART driver
 * - ma_uart.c     : Milk Analyzer UART driver
 * - printer_uart.c: Thermal Printer driver
 */

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

// Include WM module if enabled in menuconfig
#ifdef CONFIG_NCLE_WM_ENABLE
#include "wm_uart.h"
#endif

// Include MA module if enabled in menuconfig
#ifdef CONFIG_NCLE_MA_ENABLE
#include "ma_uart.h"
#endif

// Include Printer module if enabled in menuconfig
#ifdef CONFIG_NCLE_PRINTER_ENABLE
#include "printer_uart.h"
#endif

// Include command parser (always needed)
#include "cmd_parser.h"
#include "device_config.h"   /* ble_data_mode - gates the live BLE feed */

// Include BLE SPP module if enabled in menuconfig
#ifdef CONFIG_BLE_SPP_ENABLED
#include "ble_spp.h"
#endif

// Include Battery monitor module if enabled in menuconfig
#ifdef CONFIG_NCLE_BATTERY_ENABLE
#include "battery.h"
#endif

// Include OTA module if enabled in menuconfig
#ifdef CONFIG_NCLE_OTA_ENABLE
#include "ota.h"
#endif

// Include GSM module if enabled in menuconfig
#ifdef CONFIG_NCLE_GSM_ENABLE
#include "gsm.h"
#include "gsm_task.h"
#endif

/* Selects which connectivity stack runs - gsm, wifi, or neither. Included
 * unconditionally: it compiles down to gsm-or-off when WiFi is not built. */
#if defined(CONFIG_NCLE_GSM_ENABLE) || defined(CONFIG_NCLE_WIFI_ENABLE)
#include "link_mode.h"
#endif

// WiFi status, for the status LED
#ifdef CONFIG_NCLE_WIFI_ENABLE
#include "wifi_sta.h"
#include "wifi_sta_task.h"
#include "wifi_sta_config.h"
#endif

// Application layer: what the device does with the internet. Reaches the
// network only through net_link, so it is identical to the WiFi product's copy.
#ifdef CONFIG_NCLE_MQTT_ENABLE
#include "mqtt_client_svc.h"
#include "store_forward.h"   // sf_clear_all() for the firmware-change self-clean
#include "local_pricing.h"   // standalone offline extract/print + self-test command
#include "pricing.h"         // local rate chart + pricing (Part 2)
#include "ncle_time.h"       // set_rtc: app-pushed clock (same pipeline as NTP)
#include "esp_app_desc.h"   // esp_app_get_elf_sha256() for the firmware self-clean
#endif
#if defined(CONFIG_NCLE_OTA_ENABLE) && defined(CONFIG_NCLE_MQTT_ENABLE)
#include "fota.h"            /* HTTPS-pull update; progress -> BLE + MQTT */
#endif
#if defined(CONFIG_NCLE_MA_ENABLE) && defined(CONFIG_NCLE_WM_ENABLE)
#include "wm_capture.h"
#endif

#ifdef CONFIG_NCLE_SOFT_UART_LOOPBACK_TEST
#include "soft_uart_rmt.h"
#include "driver/gpio.h"
#include "esp_rom_sys.h"
#endif

#ifdef CONFIG_NCLE_WM_VALIDATOR_ENABLE
#include "wm_uart_validator.h"
#endif

static const char *TAG = "NCLE_MAIN";

#ifdef CONFIG_NCLE_MQTT_ENABLE
static bool s_new_fw = false;   /* first boot of a new firmware image */
static char s_app_id[33];       /* this image's ELF SHA-256 (truncated hex) */
#endif

// ============================================================================
// Soft UART Loopback Smoke Test (Phase 1 development only)
// ============================================================================
#ifdef CONFIG_NCLE_SOFT_UART_LOOPBACK_TEST
static volatile int s_loopback_rx_count = 0;
static char s_loopback_rx_buf[32];

static void loopback_byte_cb(const soft_uart_rmt_rx_t *rx, void *ctx)
{
    (void)ctx;
    if (s_loopback_rx_count < (int)sizeof(s_loopback_rx_buf) - 1) {
        s_loopback_rx_buf[s_loopback_rx_count++] = (char)rx->byte;
        s_loopback_rx_buf[s_loopback_rx_count] = '\0';
    }
}

static void bitbang_byte(int gpio, uint8_t b, int bit_us)
{
    gpio_set_level(gpio, 0); esp_rom_delay_us(bit_us);            // start
    for (int i = 0; i < 8; i++) {
        gpio_set_level(gpio, (b >> i) & 1); esp_rom_delay_us(bit_us);
    }
    gpio_set_level(gpio, 1); esp_rom_delay_us(bit_us);            // stop
}

static void run_loopback_test(void)
{
    const int tx_gpio = CONFIG_NCLE_SOFT_UART_LOOPBACK_TX_GPIO;
    const int rx_gpio = CONFIG_NCLE_SOFT_UART_LOOPBACK_RX_GPIO;
    const int baud = 9600;
    const int bit_us = 1000000 / baud; // 104

    ESP_LOGI(TAG, "LOOPBACK: jumper required from GPIO %d -> GPIO %d", tx_gpio, rx_gpio);

    // Configure TX as output
    gpio_config_t cfg_tx = {
        .pin_bit_mask = 1ULL << tx_gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg_tx);
    gpio_set_level(tx_gpio, 1); // idle high

    // ------- PRE-TEST WIRE CHECK (plain GPIO) -------
    // Temporarily drive TX and read RX as GPIO to verify the jumper wire.
    gpio_config_t cfg_rx_in = {
        .pin_bit_mask = 1ULL << rx_gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cfg_rx_in);

    gpio_set_level(tx_gpio, 0);
    esp_rom_delay_us(2000);
    int read_when_low  = gpio_get_level(rx_gpio);
    gpio_set_level(tx_gpio, 1);
    esp_rom_delay_us(2000);
    int read_when_high = gpio_get_level(rx_gpio);
    ESP_LOGI(TAG, "LOOPBACK: jumper check: TX=LOW -> RX=%d, TX=HIGH -> RX=%d  (want 0, 1)",
             read_when_low, read_when_high);

    if (read_when_low != 0 || read_when_high != 1) {
        ESP_LOGE(TAG, "LOOPBACK: *** WIRE-CHECK FAIL *** jumper not conducting between GPIO %d and GPIO %d. Aborting test.",
                 tx_gpio, rx_gpio);
        gpio_reset_pin(tx_gpio);
        gpio_reset_pin(rx_gpio);
        return;
    }
    ESP_LOGI(TAG, "LOOPBACK: jumper check OK");

    // Release RX pin so the RMT driver can claim it
    gpio_reset_pin(rx_gpio);

    soft_uart_rmt_config_t ucfg = {
        .gpio_num = rx_gpio, .baud_rate = baud, .data_bits = 8,
        .stop_bits = 1, .parity = 0,
    };
    soft_uart_rmt_handle_t h = NULL;
    ESP_ERROR_CHECK(soft_uart_rmt_init(&ucfg, &h));
    ESP_ERROR_CHECK(soft_uart_rmt_register_byte_cb(h, loopback_byte_cb, NULL));
    ESP_ERROR_CHECK(soft_uart_rmt_start(h));

    vTaskDelay(pdMS_TO_TICKS(100));

    const char *msg = "HELLO\n";
    ESP_LOGI(TAG, "LOOPBACK: sending '%s' on GPIO %d", msg, tx_gpio);
    for (const char *p = msg; *p; p++) {
        bitbang_byte(tx_gpio, (uint8_t)*p, bit_us);
        esp_rom_delay_us(bit_us);
    }

    /* Give plenty of time for partial-rx batches + diagnostic logs to appear */
    vTaskDelay(pdMS_TO_TICKS(2000));

    ESP_LOGI(TAG, "LOOPBACK: received %d bytes: '%s'",
             s_loopback_rx_count, s_loopback_rx_buf);

    if (s_loopback_rx_count == (int)strlen(msg) &&
        strncmp(s_loopback_rx_buf, msg, strlen(msg)) == 0) {
        ESP_LOGI(TAG, "LOOPBACK: *** PASS ***");
    } else {
        ESP_LOGE(TAG, "LOOPBACK: *** FAIL *** (expected '%s')", msg);
    }

    soft_uart_rmt_stop(h);
    soft_uart_rmt_deinit(h);
    gpio_reset_pin(tx_gpio);
}
#endif

// ============================================================================
// Status LED Configuration (from menuconfig)
// ============================================================================
#define STATUS_LED_GPIO     CONFIG_NCLE_STATUS_LED_GPIO
#ifdef CONFIG_NCLE_STATUS_LED_ACTIVE_HIGH
#define LED_ON_LEVEL        1   // LED turns ON when GPIO is HIGH
#define LED_OFF_LEVEL       0   // LED turns OFF when GPIO is LOW
#else
#define LED_ON_LEVEL        0   // LED turns ON when GPIO is LOW (inverted)
#define LED_OFF_LEVEL       1   // LED turns OFF when GPIO is HIGH
#endif

// LED activity flag - set by WM/MA modules when data is received
static volatile bool s_led_activity_flag = false;

/* Set while a firmware update is downloading, so the LED can show "busy - do
 * not power off". Driven from fota_progress_callback. */
static volatile bool s_led_fota_active = false;

// ============================================================================
// BLE Data Callback Wrappers
// ============================================================================
#ifdef CONFIG_BLE_SPP_ENABLED

/**
 * @brief Callback wrapper for WM (Weighing Machine) data to BLE
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * When WM receives weight data from the weighing machine, this function
 * sends it to the mobile app via BLE.
 *
 * ============================================================================
 * WHY THIS FUNCTION EXISTS:
 * ============================================================================
 * WM callback has signature: void (*)(const char*, size_t)
 * BLE send function needs:   void (*)(const char*, unsigned int)
 * This wrapper converts size_t to unsigned int.
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * @param json_data - JSON string containing weight data
 *                    Example: {"device":"wm","data":"0017.31Kg","model":9001 }
 * @param len       - Length of the JSON string in bytes
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * Sends data to mobile app via BLE notify characteristic.
 * Mobile app receives JSON and displays weight to user.
 *
 * ============================================================================
 * DATA FLOW:
 * ============================================================================
 * Weighing Machine → UART → wm_uart.c → this callback → BLE → Mobile App
 */
/**
 * @brief Should live meter readings go out over BLE right now?
 *
 * BLE_DATA_AUTO (the default) stops the live feed once MQTT is connected: the
 * server already has every reading, so streaming the same values to the phone
 * as well just fills the operator's terminal and spends BLE bandwidth. The feed
 * comes back automatically the moment the cloud link drops, which is when the
 * app becomes the only way to see what the meters are doing.
 *
 * ALWAYS and OFF let the setting be forced either way (ble_data command).
 */
static bool ble_readings_enabled(void)
{
    switch (config_get_ble_data_mode()) {
        case BLE_DATA_OFF:    return false;
        case BLE_DATA_ALWAYS: return true;
        case BLE_DATA_AUTO:
        default:
#ifdef CONFIG_NCLE_MQTT_ENABLE
            return !mqtt_svc_is_connected();
#else
            return true;   /* no cloud in this build -> BLE is the only path */
#endif
    }
}

static void wm_ble_data_callback(const char *json_data, size_t len)
{
    // Raw WM over BLE only in RAW format: in MQTT format the weight is merged
    // into the MA message instead.
    if (ble_readings_enabled() && config_get_ble_format() == BLE_FMT_RAW) {
        ble_spp_output_callback(json_data, (unsigned int)len);
    }
    // The WM weight is merged into the MA message on the MQTT side (see
    // wm_capture); WM does not publish its own cloud reading. wm_capture is fed
    // from the base value callback, not from here, so the merge is unaffected
    // if this BLE feed is ever gated off.
}

#ifdef CONFIG_NCLE_OTA_ENABLE
/* ============================================================================
 * Deferred OTA validation - what makes rollback actually work
 * ============================================================================
 * After an OTA the bootloader leaves the new image in "pending verify"
 * (probation): if it does NOT confirm itself and then reboots or crashes, the
 * bootloader ROLLS BACK to the previous firmware.
 *
 * Confirming at boot - which this file used to do - throws that away. A bad
 * update that crash-loops would be marked valid the instant it started, so the
 * bootloader would never revert and the device would loop forever. On a GSM
 * device in the field, with no USB access, that means a site visit.
 *
 * So confirm only AFTER the firmware has run for a while without crashing.
 *
 * Connectivity is deliberately NOT the test: a good firmware may legitimately
 * fail to connect (no coverage, expired data pack, broker down) and that must
 * never trigger a rollback.
 */
#define OTA_VALIDATE_DELAY_MS 60000
static void ota_validate_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(OTA_VALIDATE_DELAY_MS));
    ota_mark_valid();   /* no-op unless this boot is a pending-verify image */
    ESP_LOGI(TAG, "OTA: firmware confirmed valid (ran %d s without crashing)",
             OTA_VALIDATE_DELAY_MS / 1000);
    vTaskDelete(NULL);
}
#endif

/* ============================================================================
 * Base events -> application behaviour
 * ============================================================================
 * main.c is the composition root: the one place allowed to know all three
 * layers. The base drivers emit GENERIC events - "a frame started", "here is a
 * weight" - and these two adapters decide what they mean for this product,
 * namely the cloud weight-capture window. Base therefore never references the
 * application layer, which is what makes components/application/ copyable from
 * the WiFi product unchanged.
 *
 * Both run on driver RX tasks, so they must stay this short.
 */
#if defined(CONFIG_NCLE_MA_ENABLE) && defined(CONFIG_NCLE_WM_ENABLE)
static void on_ma_frame_start(bool terminator_framed)
{
    // The framing kind arrives with every frame, so the grace window can never
    // be left set for the previous analyser model.
    wm_capture_set_continuous(terminator_framed);
    wm_capture_start();
}

static void on_wm_value(const char *value) { wm_capture_feed(value); }
#endif

#ifdef CONFIG_NCLE_MQTT_ENABLE
/* Cloud commands (clv4/<id>/cmd) go through the same parser as BLE and USB, so
 * a command behaves identically wherever it arrived from. */
static void mqtt_command_handler(const char *data, int len)
{
    parse_and_process_commands((char *)data, len, CMD_SRC_MQTT);
}

/**
 * @brief Fan command responses out to every available sink.
 *
 * BLE (local app) + MQTT clv4/<id>/resp (server). The USB console copy is
 * emitted inside send_response() itself. Registered with cmd_parser so all
 * three stay in sync regardless of where the command came from - otherwise a
 * command sent from the server would be answered only to the phone.
 */
static void command_output_callback(const char *data, size_t len)
{
#ifdef CONFIG_BLE_SPP_ENABLED
    ble_spp_output_callback(data, (unsigned int)len);
#endif
    mqtt_svc_publish_resp(data, (int)len);
}

#ifdef CONFIG_NCLE_MQTT_ENABLE
/* {"command":"set_rtc","datetime":"DD/MM/YY HH:MM"} - the app pushes its own
 * clock so the connector has the date/time even with no network (NTP).
 * Feeds the SAME pipeline as NTP: sets the system clock + marks time valid, so
 * every later reading's NTP_DT fills from it. If the app sends nothing, the
 * clock stays as-is (NTP if synced, else empty) - nothing breaks. */
static void handle_set_rtc(cJSON *root)
{
    cJSON *jdt = cJSON_GetObjectItem(root, "datetime");
    if (!cJSON_IsString(jdt) || !jdt->valuestring[0]) {
        send_response("set_rtc", STATUS_ERR, "{\"error\":\"missing datetime\"}");
        return;
    }
    if (ncle_time_set_manual(jdt->valuestring)) {
        char date[12] = "", tm[8] = "", data[64];
        ncle_time_now(date, sizeof(date), tm, sizeof(tm));
        snprintf(data, sizeof(data),
                 "{\"datetime\":\"%s %s\",\"source\":\"app\"}", date, tm);
        send_response("set_rtc", STATUS_OK, data);
    } else {
        send_response("set_rtc", STATUS_ERR,
                      "{\"error\":\"bad datetime, use DD/MM/YY HH:MM\"}");
    }
}
#endif

#ifdef CONFIG_NCLE_OTA_ENABLE
/**
 * @brief Carry FOTA progress to every sink, and drive the busy LED.
 *
 * fota.c emits {"fota":{"state":"downloading"/"success"/"failed",...}} as it
 * works. Without this registered the JSON goes nowhere: the server issues
 * fota_start, receives the initial ack, then hears nothing at all until the
 * device reboots - on a remote GSM device that is the difference between "the
 * update is running" and "the device is gone".
 */
static void fota_progress_callback(const char *json, int len)
{
    if (strstr(json, "\"downloading\"") != NULL) {
        s_led_fota_active = true;    /* fast blink: busy, do not power off */
    } else if (strstr(json, "\"success\"") != NULL ||
               strstr(json, "\"failed\"") != NULL) {
        s_led_fota_active = false;   /* back to the link-status pattern */
    }
    command_output_callback(json, (size_t)len);
}
#endif
#endif

#ifdef CONFIG_NCLE_GSM_ENABLE
/**
 * @brief Status callback wired to BLE TX
 * Fires once per gsm_task poll interval (default 10s).
 */
static void gsm_ble_status_callback(const gsm_status_t *s, void *ctx)
{
    (void)ctx;
    static char buf[512];
    /* Reports each connectivity stage separately (alive / sim / registered /
     * data) so the app can show WHICH one failed, rather than one ambiguous
     * "connected". "data" true means an IP is actually assigned.
     *
     * "problem" and "action" carry plain-language text the app can display
     * directly - the user cannot act on rssi=4 or net=3, but can act on
     * "Check the antenna" or "Call the carrier". */
    int n = snprintf(buf, sizeof(buf),
        "{\"device\":\"gsm\",\"alive\":%d,\"sim\":\"%s\",\"registered\":%d,"
        "\"data\":%d,\"rssi\":%d,\"bars\":%d,\"net\":%d,\"iccid\":\"%s\","
        "\"fault\":\"%s\",\"problem\":\"%s\",\"action\":\"%s\"}\n",
        s->alive, gsm_sim_status_str(s->sim_status), s->registered,
        s->data_up, s->rssi, s->bars, (int)s->net_status, s->iccid,
        gsm_fault_name(s->fault),
        gsm_fault_problem(s->fault),
        gsm_fault_action(s->fault));
    if (n > 0 && n < (int)sizeof(buf)) {
        ble_spp_output_callback(buf, (unsigned int)n);
    }
}
#endif

/**
 * @brief Callback wrapper for MA (Milk Analyzer) data to BLE
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * When MA receives milk analysis data (receipt with FAT, SNF, etc.),
 * this function sends it to the mobile app via BLE.
 *
 * ============================================================================
 * WHY THIS FUNCTION EXISTS:
 * ============================================================================
 * MA callback has signature: void (*)(const char*, int)
 * BLE send function needs:   void (*)(const char*, unsigned int)
 * This wrapper converts int to unsigned int.
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * @param json_data - JSON string containing milk analysis receipt
 *                    Example: {"device":"ma","data":"FAT: 4.5%\nSNF: 8.6%...","model":1002 }
 * @param len       - Length of the JSON string in bytes
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * Sends data to mobile app via BLE notify characteristic.
 * Mobile app receives JSON and displays milk analysis to user.
 *
 * ============================================================================
 * DATA FLOW:
 * ============================================================================
 * Milk Analyzer → UART → ma_uart.c → this callback → BLE → Mobile App
 */
static void ma_ble_data_callback(const char *json_data, int len)
{
    // RAW format: the app gets the raw MA message here. MQTT format: it gets the
    // MERGED message from mqtt_svc_publish_data() via ble_live_merged below, so
    // BLE and the cloud are byte-identical.
    if (ble_readings_enabled() && config_get_ble_format() == BLE_FMT_RAW) {
        ble_spp_output_callback(json_data, (unsigned int)len);
    }

#ifdef CONFIG_NCLE_MQTT_ENABLE
    // Hand a COPY of the same JSON to the MQTT queue (non-blocking). Publishing
    // is deliberately NOT gated on the app being connected: the cloud path
    // always runs, so a reading reaches the broker - or the flash buffer - no
    // matter what the phone is or is not receiving.
    //
    // mqtt_client_svc merges this transaction's settled WM weight in on the way
    // out (wm_capture), so the server sees the milk data and the weight
    // together as one reading.
    mqtt_svc_publish_data(json_data, len);
#endif
}

#ifdef CONFIG_NCLE_MQTT_ENABLE
/* MQTT-format BLE feed: the merged reading, gated on ble_data_mode the same as
 * the raw feed. */
static void ble_live_merged(const char *json, int len)
{
    if (ble_readings_enabled()) {
        ble_spp_output_callback(json, (unsigned int)len);
    }
}

/* "Is the app a delivery path right now?" - it has ENABLED NOTIFICATIONS, then
 * settled for APP_RELAY_SETTLE_MS, AND is set to receive readings. A client is
 * "connected" ~500 ms before it writes the CCCD and anything sent in that window
 * is lost, so until both hold readings wait in flash. Called from the MA and
 * mqtt_svc tasks; it only reads state that ble_spp owns. */
#define APP_RELAY_SETTLE_MS 1000
static bool app_receiving(void)
{
    /* Settled = notifications have been on for APP_RELAY_SETTLE_MS, timed from
     * when the phone enabled them. (Timing it from the first time this was
     * asked made the first reading after connecting look "not delivered".) */
    if (ble_spp_notify_age_ms() < APP_RELAY_SETTLE_MS) {
        return false;
    }
    return ble_readings_enabled();
}
#endif
#endif

// ============================================================================
// LED Activity Callback
// ============================================================================

/**
 * @brief Callback function triggered when any device has activity
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * Sets a flag that tells the LED task to blink rapidly.
 * This provides visual feedback when WM/MA receives data.
 *
 * ============================================================================
 * WHY THIS FUNCTION EXISTS:
 * ============================================================================
 * User can see LED blinking and know that data is being received.
 * - If LED is doing slow heartbeat → waiting for data
 * - If LED is blinking rapidly → data was just received
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * None
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * Sets s_led_activity_flag = true
 * LED task will see this flag and blink rapidly.
 *
 * ============================================================================
 * CALLED BY:
 * ============================================================================
 * - wm_uart.c : When weight data is received
 * - ma_uart.c : When milk analysis data is received
 */
static void on_activity(void)
{
    s_led_activity_flag = true;
}

// ============================================================================
// Status LED Task
// ============================================================================

/* In GSM mode there is no phone app, so the LED is the only way a user can
 * tell whether the device is online - and, when it is not, which stage failed.
 * The state is chosen from what the link and MQTT already report; nothing here
 * talks to the modem or the radio. */

/* Blink codes, grouped into stages a technician can act on. Code 0 = no fault. */
#define LED_CODE_NONE           0

typedef enum {
    LED_STATE_HEARTBEAT = 0,    /* BLE mode (no internet link), or link switched off */
    LED_STATE_CONNECTED,        /* link up AND cloud reachable -> solid ON           */
    LED_STATE_CONNECTING,       /* coming up, or failing for less than the delay     */
    LED_STATE_FAULT,            /* failing for longer -> blink the fault code        */
} led_state_t;

static void led_set(bool on)
{
    gpio_set_level(STATUS_LED_GPIO, on ? LED_ON_LEVEL : LED_OFF_LEVEL);
}

/* `count` flashes of on_ms/off_ms, then stay dark for pause_ms. */
static void led_blinks(int count, int on_ms, int off_ms, int pause_ms)
{
    for (int i = 0; i < count; i++) {
        led_set(true);
        vTaskDelay(pdMS_TO_TICKS(on_ms));
        led_set(false);
        vTaskDelay(pdMS_TO_TICKS(off_ms));
    }
    vTaskDelay(pdMS_TO_TICKS(pause_ms));
}

#if defined(CONFIG_NCLE_GSM_ENABLE) || defined(CONFIG_NCLE_WIFI_ENABLE)
/* Is the cloud reachable? A build without MQTT has no cloud, so a working link
 * is the whole story there. */
static bool led_cloud_up(void)
{
#ifdef CONFIG_NCLE_MQTT_ENABLE
    return mqtt_svc_is_connected();
#else
    return true;
#endif
}
#endif

#ifdef CONFIG_NCLE_GSM_ENABLE
/**
 * @brief GSM blink code for the current status.
 *
 * The ten gsm_fault_t values are more detail than anyone can count off an LED,
 * so they are folded into the five things a technician would actually do:
 *   1 check power/wiring, 2 check the SIM, 3 check the antenna,
 *   4 call the carrier,   5 check the APN / data plan.
 *
 * @param connected  set true when the data link is up and the cloud answers
 * @return 1-5, or LED_CODE_NONE when nothing is wrong (connected or still
 *         coming up).
 */
static int led_gsm_code(bool *connected)
{
    gsm_status_t s;
    gsm_task_get_last_status(&s);     /* cached - no AT round trip */

    *connected = s.data_up && led_cloud_up();

    switch (s.fault) {
        case GSM_FAULT_MODEM_DEAD:    return 1;
        case GSM_FAULT_SIM_ABSENT:
        case GSM_FAULT_SIM_LOCKED:
        case GSM_FAULT_SIM_FAILURE:   return 2;
        case GSM_FAULT_NO_SIGNAL:
        case GSM_FAULT_WEAK_SIGNAL:   return 3;
        case GSM_FAULT_SIM_BARRED:
        case GSM_FAULT_NO_COVERAGE:   return 4;
        case GSM_FAULT_NO_DATA_LINK:
        case GSM_FAULT_NO_INTERNET:   return 5;
        case GSM_FAULT_NONE:
        default:                      break;
    }

    /* Data link up but the cloud is not answering. To the user that is the
     * same as "no internet", so it shares code 5. */
    if (s.data_up && !*connected) return 5;
    return LED_CODE_NONE;
}
#endif

#ifdef CONFIG_NCLE_WIFI_ENABLE
/**
 * @brief WiFi blink code: 1 no WiFi saved, 2 cannot join the router,
 *        3 joined but the cloud is not answering.
 *
 * Asks wifi_sta directly rather than net_link: net_link registrations are
 * permanent, so after a runtime gsm -> wifi switch its "any link provisioned"
 * answer would include GSM and hide code 1.
 */
static int led_wifi_code(bool *connected)
{
    /* The saved SSID lives in NVS. Only looked up while not connected, and at
     * most every 10 s - it only changes when someone provisions from the app. */
    static bool       s_has_ssid = false;
    static TickType_t s_checked  = 0;
    static bool       s_checked_once = false;

    wifi_sta_status_t w;
    ncle_wifi_sta_get_status(&w);

    *connected = w.connected && led_cloud_up();
    if (*connected) return LED_CODE_NONE;

    TickType_t now = xTaskGetTickCount();
    if (!s_checked_once || (now - s_checked) >= pdMS_TO_TICKS(10000)) {
        char ssid[WIFI_STA_SSID_MAX + 1] = {0};
        char pass[WIFI_STA_PASSWORD_MAX + 1] = {0};
        s_has_ssid = (ncle_wifi_sta_config_load(ssid, pass) == ESP_OK &&
                      ssid[0] != '\0');
        s_checked = now;
        s_checked_once = true;
    }

    if (!s_has_ssid)   return 1;
    if (!w.connected)  return 2;
    return 3;
}
#endif

/**
 * @brief Decide what the LED should show for the current link mode.
 *
 * A fault is shown only after it has lasted CONFIG_NCLE_STATUS_LED_FAULT_DELAY_S.
 * WHY: during a normal power-on the modem reports "no coverage" or "no signal"
 * for a while as it searches, and a router can be slow to answer. Blinking a
 * fault code then would send someone to check an antenna that is fine. Until
 * the delay has passed, the LED shows "connecting".
 *
 * @param code  receives the blink count when LED_STATE_FAULT is returned
 */
static led_state_t led_link_state(int *code)
{
#if defined(CONFIG_NCLE_GSM_ENABLE) || defined(CONFIG_NCLE_WIFI_ENABLE)
    static uint8_t    s_mode = 0xFF;
    static bool       s_failing = false;
    static TickType_t s_failing_since = 0;

    /* clv4 (cloud off): app-only, the server is never reached on purpose, so
     * there is nothing to report as connected or failing - same as BLE mode. */
    if (!config_get_cloud_enabled()) {
        s_mode = 0xFF;             /* leaving clv4 starts again from "connecting" */
        return LED_STATE_HEARTBEAT;
    }

    uint8_t mode = link_mode_current();
    if (mode != s_mode) {
        /* New mode starts from "connecting" - never an old mode's fault. */
        s_mode = mode;
        s_failing = false;
    }

    bool connected = false;
    int  c = LED_CODE_NONE;

    switch (mode) {
#ifdef CONFIG_NCLE_GSM_ENABLE
        case LINK_MODE_GSM:
            /* gsm_disable stops the task: nothing is trying to connect. */
            if (!gsm_task_is_running()) return LED_STATE_HEARTBEAT;
            c = led_gsm_code(&connected);
            break;
#endif
#ifdef CONFIG_NCLE_WIFI_ENABLE
        case LINK_MODE_WIFI:
            if (!ncle_wifi_sta_task_is_running()) return LED_STATE_HEARTBEAT;
            c = led_wifi_code(&connected);
            break;
#endif
        default:
            /* LINK_MODE_OFF ("BLE mode"): app-only, no internet link. */
            return LED_STATE_HEARTBEAT;
    }

    if (connected) {
        s_failing = false;
        return LED_STATE_CONNECTED;
    }
    if (c == LED_CODE_NONE) {
        s_failing = false;
        return LED_STATE_CONNECTING;
    }

    /* The timer runs while ANY fault is present, not per code: a weak link
     * flapping between "weak signal" and "no coverage" must still get shown. */
    TickType_t now = xTaskGetTickCount();
    if (!s_failing) {
        s_failing = true;
        s_failing_since = now;
    }
    if ((now - s_failing_since) < pdMS_TO_TICKS(CONFIG_NCLE_STATUS_LED_FAULT_DELAY_S * 1000)) {
        return LED_STATE_CONNECTING;
    }
    *code = c;
    return LED_STATE_FAULT;
#else
    (void)code;
    return LED_STATE_HEARTBEAT;     /* no connectivity layer in this build */
#endif
}

/**
 * @brief FreeRTOS task that controls the status LED
 *
 * ============================================================================
 * LED BEHAVIOR (highest priority first):
 * ============================================================================
 * FIRMWARE UPDATE: 150ms on / 150ms off, continuously - do not power off
 * READING RECEIVED: 5 quick blinks (100ms on/off), then back to the state below
 *
 * GSM / WIFI MODE:
 *   CONNECTED  - solid ON (link up AND MQTT connected)
 *   CONNECTING - double blink, then a pause
 *   FAULT      - 1-5 blinks, then a long pause (see led_gsm_code/led_wifi_code)
 *
 * BLE MODE (link mode off), or the link switched off:
 *   HEARTBEAT  - 100ms on / 900ms off
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * @param arg - FreeRTOS task argument (not used, always NULL)
 *
 * ============================================================================
 * RUNS:
 * ============================================================================
 * Forever in background as FreeRTOS task (never returns)
 */
static void led_task(void *arg)
{
    // Initialize LED GPIO pin as output
    gpio_reset_pin(STATUS_LED_GPIO);
    gpio_set_direction(STATUS_LED_GPIO, GPIO_MODE_OUTPUT);

    ESP_LOGI(TAG, "LED: GPIO%d (active %s)", STATUS_LED_GPIO, LED_ON_LEVEL ? "HIGH" : "LOW");

    led_state_t last_state = (led_state_t)-1;
    int         last_code  = -1;

    while (1) {
        if (s_led_fota_active) {
            // Firmware update in progress - continuous fast blink, distinct
            // from every other pattern.
            //
            // WHY: in the field nobody watches a serial console, and a
            // technician may not have the app open. Without this the device
            // looks completely idle for the ~90s an update takes, and the
            // danger is that someone decides it has frozen and pulls the power.
            // (That is survivable - the running slot is untouched, so it simply
            // boots the old firmware - but it wastes the update and the trip.)
            // A visibly "busy" LED says: leave it alone.
            //
            // Takes priority over the activity burst: during an update,
            // "updating" is the more important thing to show.
            led_blinks(1, 150, 150, 0);
            continue;
        }

        if (s_led_activity_flag) {
            // Reading received - blink rapidly 5 times, then fall back to the
            // link state so a reading never hides a fault for long.
            s_led_activity_flag = false;
            led_set(false);
            vTaskDelay(pdMS_TO_TICKS(200));   // gap, so the burst is visible after solid ON
            led_blinks(5, 100, 100, 0);
            continue;
        }

        int code = LED_CODE_NONE;
        led_state_t state = led_link_state(&code);

        if (state != last_state || code != last_code) {
            static const char *names[] = { "heartbeat", "connected", "connecting", "fault" };
            if (state == LED_STATE_FAULT) {
                ESP_LOGI(TAG, "LED: %s, code %d", names[state], code);
            } else {
                ESP_LOGI(TAG, "LED: %s", names[state]);
            }
            last_state = state;
            last_code  = code;
        }

        switch (state) {
            case LED_STATE_CONNECTED:
                // Solid ON. Re-checked every 250ms so a drop, a reading or an
                // update shows almost at once.
                led_set(true);
                vTaskDelay(pdMS_TO_TICKS(250));
                break;

            case LED_STATE_CONNECTING:
                led_blinks(2, 150, 150, 1400);
                break;

            case LED_STATE_FAULT:
                // Slow enough to count, with a long gap so the count is
                // unambiguous.
                led_blinks(code, 250, 350, 2500);
                break;

            case LED_STATE_HEARTBEAT:
            default:
                led_blinks(1, 100, 900, 0);
                break;
        }
    }
}

// ============================================================================
// USB Console Functions
// ============================================================================

#define CMD_BUF_SIZE 1024  // Maximum command buffer size (bytes)

/**
 * @brief Initialize USB-CDC console for serial communication
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * Sets up USB-CDC (USB Serial) for:
 * - Debug output (ESP_LOGI, printf, etc.) to PC terminal
 * - Receiving JSON commands from PC terminal for testing
 *
 * ============================================================================
 * WHY THIS FUNCTION EXISTS:
 * ============================================================================
 * Allows developers to:
 * - See debug logs on PC without special hardware
 * - Send test commands without needing mobile app
 * - Debug issues during development
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * None
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * USB-CDC driver installed and ready for use.
 * After this, printf() and ESP_LOGI() output will appear on PC terminal.
 *
 * ============================================================================
 * BUFFER SIZES:
 * ============================================================================
 * - RX buffer: 512 bytes (commands from PC)
 * - TX buffer: 512 bytes (logs to PC)
 */
static void init_usb_console(void)
{
    usb_serial_jtag_driver_config_t config = {
        .rx_buffer_size = 512,
        .tx_buffer_size = 512,
    };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&config));
}

/**
 * @brief FreeRTOS task that processes JSON commands from USB console
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * Reads JSON commands typed by user in PC terminal and processes them.
 * Uses same interface as BLE - allows testing without mobile app.
 *
 * ============================================================================
 * WHY THIS FUNCTION EXISTS:
 * ============================================================================
 * - Developers can test commands from PC terminal
 * - Same JSON format as mobile app uses
 * - Useful for debugging and factory testing
 * - No need to connect mobile app for basic testing
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * @param arg - FreeRTOS task argument (not used, always NULL)
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * Processes commands and sends JSON responses to USB console.
 * Responses also sent to BLE if connected.
 *
 * ============================================================================
 * COMMAND FORMAT:
 * ============================================================================
 * {"command":"command_name","param":"value"}#
 *
 * Rules:
 * - Must be valid JSON starting with '{'
 * - Terminated by '#' or newline ('\r' or '\n')
 * - Maximum length: 1024 bytes
 *
 * ============================================================================
 * EXAMPLE:
 * ============================================================================
 * User types in terminal:
 *   {"command":"get_firmware_version"}#
 *
 * System responds:
 *   {"response_message":"get_firmware_version","status_code":0,"data":"2.0.0.1000"}
 *
 * ============================================================================
 * RUNS:
 * ============================================================================
 * Forever in background as FreeRTOS task (never returns)
 */
static void console_task(void *arg)
{
    static char cmd_buf[CMD_BUF_SIZE];  // Buffer to accumulate command characters
    int cmd_idx = 0;                     // Current position in buffer
    uint8_t rx_byte;                     // Single received byte

    ESP_LOGI(TAG, "USB Console ready (JSON commands only)");
    ESP_LOGI(TAG, "Format: {\"command\":\"...\"}#");

    while (1) {
        // Read one byte from USB with 100ms timeout
        // Returns 1 if byte received, 0 if timeout
        int len = usb_serial_jtag_read_bytes(&rx_byte, 1, pdMS_TO_TICKS(100));

        if (len > 0) {
            char ch = (char)rx_byte;

            // Check for command terminator: '#' or newline
            if (ch == '#' || ch == '\r' || ch == '\n') {
                if (cmd_idx > 0) {
                    // Null-terminate the command string
                    cmd_buf[cmd_idx] = '\0';

                    // Only process if it looks like JSON (starts with '{')
                    // Ignores garbage characters or partial commands
                    if (cmd_buf[0] == '{') {
                        parse_and_process_commands(cmd_buf, cmd_idx, CMD_SRC_CONSOLE);
                    }
                }
                // Reset buffer for next command
                cmd_idx = 0;
                memset(cmd_buf, 0, sizeof(cmd_buf));
                continue;
            }

            // Accumulate character into buffer (if space available)
            if (cmd_idx < CMD_BUF_SIZE - 1) {
                cmd_buf[cmd_idx++] = ch;
            }
        }
    }
}

// ============================================================================
// NVS Initialization
// ============================================================================

/**
 * @brief Initialize Non-Volatile Storage (NVS)
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * NVS is flash storage that survives power cycles. Used to store:
 * - WM configuration (baud rate, model, stream mode)
 * - MA configuration (baud rate, model)
 * - Printer configuration (baud rate, parity)
 *
 * ============================================================================
 * WHY THIS FUNCTION EXISTS:
 * ============================================================================
 * User configures device once via mobile app, settings are saved to NVS.
 * On next power-on, device loads saved settings from NVS automatically.
 * User doesn't need to reconfigure after every power cycle.
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * None
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * @return ESP_OK if NVS initialized successfully
 * @return Error code if initialization failed
 *
 * ============================================================================
 * ERROR HANDLING:
 * ============================================================================
 * - First boot (no NVS data): Initializes empty NVS
 * - Corrupted NVS: Erases and reinitializes (loses saved data)
 * - NVS version mismatch: Erases and reinitializes (after firmware update)
 */
static esp_err_t init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();

    // Handle corrupted or version mismatch - erase and retry
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS partition erased (corrupted or version mismatch)");
        ESP_ERROR_CHECK(nvs_flash_erase());  // Erase all NVS data
        ret = nvs_flash_init();               // Try again with clean NVS
    }
    return ret;
}

// ============================================================================
// Main Entry Point
// ============================================================================

/**
 * @brief Main application entry point - called by ESP-IDF after boot
 *
 * ============================================================================
 * PURPOSE:
 * ============================================================================
 * This is where everything starts. Initializes all components in the
 * correct order and starts all background tasks.
 *
 * ============================================================================
 * WHY INITIALIZATION ORDER MATTERS:
 * ============================================================================
 * 1. NVS first       - Other components need to load saved configs
 * 2. USB console     - For debug output during remaining init
 * 3. Command parser  - Needed before BLE can process commands
 * 4. WM/MA/Printer   - Hardware interfaces (order doesn't matter)
 * 5. BLE last        - Registers callbacks to already-initialized modules
 *
 * ============================================================================
 * INPUT:
 * ============================================================================
 * None (called by ESP-IDF, not by user code)
 *
 * ============================================================================
 * OUTPUT:
 * ============================================================================
 * None (runs forever via FreeRTOS tasks, never returns)
 *
 * ============================================================================
 * INITIALIZATION SEQUENCE:
 * ============================================================================
 * 1. Wait 2 seconds   - USB enumeration (PC needs time to detect device)
 * 2. Initialize NVS   - Persistent storage for configurations
 * 3. Initialize USB   - Debug output console
 * 4. Initialize parser- JSON command processing
 * 5. Start LED task   - Status indication (heartbeat)
 * 6. Initialize WM    - Weighing machine UART
 * 7. Initialize MA    - Milk analyzer UART
 * 8. Initialize Printer- Thermal printer UART
 * 9. Initialize BLE   - Mobile app connection
 * 10. Start console   - USB command processing
 *
 * ============================================================================
 * AFTER INIT COMPLETES:
 * ============================================================================
 * System is ready. LED shows heartbeat.
 * Waiting for:
 * - BLE connection from mobile app (NitaraCLE5G)
 * - WM/MA data from connected dairy devices
 * - USB commands from PC terminal (for debugging)
 */
void app_main(void)
{
    // ========================================================================
    // Step 1: Wait for USB-CDC enumeration
    // ========================================================================
    // USB-CDC takes time for host PC to enumerate the device.
    // If we start logging immediately, first messages are lost.
    // Wait 2 seconds so user has time to open terminal and see all logs.
    vTaskDelay(pdMS_TO_TICKS(2000));

    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "   NCLite ESP32-S3 Starting...");
    ESP_LOGI(TAG, "   Firmware version: %s", NCLE_FIRMWARE_VERSION);
    ESP_LOGI(TAG, "========================================");

    // ========================================================================
    // Step 2: Initialize NVS (Non-Volatile Storage)
    // ========================================================================
    // Must be first - other components load their saved configs from NVS
    ESP_ERROR_CHECK(init_nvs());
    ESP_LOGI(TAG, "NVS initialized");

    // ========================================================================
    // Step 3: Initialize USB console
    // ========================================================================
    // Enables debug logging and command input from PC terminal
    init_usb_console();
    ESP_LOGI(TAG, "USB console initialized");

    // ========================================================================
    // Step 4: Initialize command parser
    // ========================================================================
    // JSON command processor - needed before BLE or console can work
    cmd_parser_init();
    ESP_LOGI(TAG, "Command parser initialized");

#ifdef CONFIG_NCLE_MQTT_ENABLE
    // New firmware? Decided HERE - settings are loaded, no radio started yet.
    // A new image always starts on GSM (product decision 2026-12-08), so the
    // stored radio is set to GSM before link_mode_start() reads it: the device
    // boots straight into GSM, with no WiFi start + switch that a reset could
    // interrupt. The rest of the self-clean (buffer, settings) runs in Step 9.7
    // once storage is mounted; the firmware id is saved only after that, so an
    // interrupted first boot simply repeats it.
    {
        esp_app_get_elf_sha256(s_app_id, sizeof(s_app_id));   // hex, truncated to fit
        char last_id[33];
        bool had = (config_get_fw_id(last_id, sizeof(last_id)) == ESP_OK);
        s_new_fw = (!had || strcmp(last_id, s_app_id) != 0);
        if (s_new_fw) {
            ESP_LOGW(TAG, "New firmware image (%s -> %s)", had ? last_id : "(none)", s_app_id);
#ifdef CONFIG_NCLE_GSM_ENABLE
            uint8_t was = config_get_link_mode();
            if (was != LINK_MODE_GSM) {
                config_set_link_mode(LINK_MODE_GSM);
                ESP_LOGW(TAG, "Self-clean: radio %s -> gsm (new firmware always starts on GSM)",
                         was == LINK_MODE_WIFI ? "wifi" : "off");
            }
#endif
        }
    }
#endif

    // Standalone local-pricing self-test command ({"command":"local_test"}).
    local_pricing_register_cmds();

    // Local rate chart + WM calibration (Part 2): load from NVS + register the
    // rate_chart_config / get_rate_config / set_wm_calibration commands.
    pricing_init();
    pricing_register_cmds();

#ifdef CONFIG_NCLE_MQTT_ENABLE
    // set_rtc: app pushes its clock over BLE/MQTT when NTP is unavailable.
    cmd_parser_register("set_rtc", handle_set_rtc);
#endif

#if defined(CONFIG_NCLE_OTA_ENABLE) && defined(CONFIG_NCLE_MQTT_ENABLE)
    // Registered here, before anything can start an update: fota.c holds this
    // pointer for the life of the run, and progress emitted before it is set
    // would simply be dropped.
    fota_set_output_callback(fota_progress_callback);
#endif

    // Brief delay before hardware initialization
    vTaskDelay(pdMS_TO_TICKS(500));

    // ========================================================================
    // Step 5: Start LED task
    // ========================================================================
    // Status LED for visual indication (heartbeat when idle, rapid blink on activity)
    xTaskCreate(led_task, "led", 4096, NULL, 1, NULL);

    // ========================================================================
    // Step 5b: Soft UART loopback smoke test (Phase 1 dev only, Kconfig-gated)
    // ========================================================================
#ifdef CONFIG_NCLE_SOFT_UART_LOOPBACK_TEST
    run_loopback_test();
#endif

    // ========================================================================
    // Step 6: Initialize WM (Weighing Machine) module
    // ========================================================================
#ifdef CONFIG_NCLE_WM_ENABLE
    ESP_LOGI(TAG, "WM Module: Enabled");
    ESP_ERROR_CHECK(wm_uart_init());             // Initialize UART driver
    // Sync the saved device_config onto the UART so the hardware matches what the
    // app/cmd_parser reports. The wm_uart driver keeps its OWN separate NVS store,
    // which can diverge from device_config (e.g. a partially-configured board) and
    // leave the UART at the wrong baud until wm_port_config is re-sent. Guard on a
    // valid baud so a blank/0 saved config can never force an invalid rate.
    if (g_device_config.wm_config.baud_rate > 0) {
      wm_uart_set_baud(g_device_config.wm_config.baud_rate);
      wm_uart_set_model_id(g_device_config.wm_config.model);
      wm_uart_set_stream_mode(g_device_config.wm_config.stream_mode);
      ESP_LOGI(TAG, "WM config synced from device_config: model=%d baud=%lu",
               g_device_config.wm_config.model,
               (unsigned long)g_device_config.wm_config.baud_rate);
    }
    wm_uart_set_activity_callback(on_activity);  // LED blinks when data received
#ifdef CONFIG_NCLE_WM_VALIDATOR_ENABLE
    /* Keep WM running continuously so the validator has a steady byte stream
     * to compare. Without STREAM mode the driver auto-stops after the first
     * stable reading and HW byte counts freeze. */
    wm_uart_set_stream_mode(WM_MODE_STREAM);
    wm_uart_set_sample_rate(1); /* log every sample to maximise HW byte flow */
    ESP_LOGI(TAG, "WM Module: STREAM mode (for validator)");
#endif
    ESP_ERROR_CHECK(wm_uart_start());            // Start receive task
#else
    ESP_LOGI(TAG, "WM Module: Disabled");
#endif

#ifdef CONFIG_NCLE_WM_VALIDATOR_ENABLE
    {
        wm_uart_validator_config_t vcfg = {
            .shared_gpio         = CONFIG_NCLE_WM_UART_RX_PIN,
            .rmt_channel         = CONFIG_NCLE_WM_VALIDATOR_RMT_CHANNEL,
            .baud_rate           = CONFIG_NCLE_WM_UART_BAUD_RATE,
            .report_interval_ms  = CONFIG_NCLE_WM_VALIDATOR_REPORT_INTERVAL_MS,
            .packet_quiet_ms     = CONFIG_NCLE_WM_VALIDATOR_PACKET_QUIET_MS,
        };
        esp_err_t verr = wm_uart_validator_init(&vcfg);
        if (verr == ESP_OK) verr = wm_uart_validator_start();
        if (verr != ESP_OK) {
            ESP_LOGE(TAG, "WM validator failed to start: %d", verr);
        } else {
            ESP_LOGI(TAG, "WM validator running (GPIO %d, RMT ch %d, baud %d)",
                     CONFIG_NCLE_WM_UART_RX_PIN,
                     CONFIG_NCLE_WM_VALIDATOR_RMT_CHANNEL,
                     CONFIG_NCLE_WM_UART_BAUD_RATE);
        }
    }
#endif

#ifdef CONFIG_NCLE_WM_VALIDATOR_RUN_SWEEP
    {
        static const int sweep_bauds[] = {9600, 19200, 38400, 57600, 115200};
        vTaskDelay(pdMS_TO_TICKS(3000)); /* settle before starting */
        wm_uart_validator_run_baud_sweep(sweep_bauds,
                                         sizeof(sweep_bauds)/sizeof(sweep_bauds[0]),
                                         CONFIG_NCLE_WM_VALIDATOR_SWEEP_SECONDS_PER_STEP);
    }
#endif

    // ========================================================================
    // Step 7: Initialize MA (Milk Analyzer) module
    // ========================================================================
#ifdef CONFIG_NCLE_MA_ENABLE
    ESP_LOGI(TAG, "MA Module: Enabled");
    ESP_ERROR_CHECK(ma_uart_init());             // Initialize UART driver
    // Sync the saved device_config onto the UART (single source of truth). Without
    // this the MA runs on ma_uart's own separate NVS defaults (baud 9600, model -1)
    // which can differ from the configured value the app shows -> baud mismatch ->
    // {"device":"ma","data":"","model":-1}. Guard on a valid baud. ma_port_config
    // writes device_config too, so it always reflects the latest app configuration.
    if (g_device_config.ma_config.baud_rate > 0) {
      ma_uart_set_baud(g_device_config.ma_config.baud_rate);
      ma_uart_set_model_id(g_device_config.ma_config.model);
      ma_uart_set_stream_mode(g_device_config.ma_config.stream_mode);
      ESP_LOGI(TAG, "MA config synced from device_config: model=%d baud=%lu",
               g_device_config.ma_config.model,
               (unsigned long)g_device_config.ma_config.baud_rate);
    }
    ma_uart_set_activity_callback(on_activity);  // LED blinks when data received
    ESP_ERROR_CHECK(ma_uart_start());            // Start receive task
#else
    ESP_LOGI(TAG, "MA Module: Disabled");
#endif

    // ========================================================================
    // Step 8: Initialize Printer module
    // ========================================================================
#ifdef CONFIG_NCLE_PRINTER_ENABLE
    ESP_LOGI(TAG, "Printer Module: Enabled");
    ESP_ERROR_CHECK(printer_uart_init());        // Initialize UART driver
    // Sync the saved device_config onto the printer UART (same reason as MA/WM:
    // the driver keeps its own NVS store that can diverge from the configured
    // value). Guard on a valid baud so a blank/0 config can't force a bad rate.
    if (g_device_config.printer_config.baud_rate > 0) {
      printer_uart_set_baud(g_device_config.printer_config.baud_rate);
      printer_uart_set_parity(g_device_config.printer_config.parity);
      ESP_LOGI(TAG, "Printer config synced from device_config: baud=%lu parity=%d",
               (unsigned long)g_device_config.printer_config.baud_rate,
               g_device_config.printer_config.parity);
    }
    // Note: Printer doesn't need start() - it sends when commanded
#else
    ESP_LOGI(TAG, "Printer Module: Disabled");
#endif

    // ========================================================================
    // Step 8.5: Initialize Battery monitor module
    // ========================================================================
#ifdef CONFIG_NCLE_BATTERY_ENABLE
    ESP_LOGI(TAG, "Battery Module: Enabled (GPIO%d)", BATTERY_ADC_GPIO);
    esp_err_t batt_ret = battery_init();
    if (batt_ret == ESP_OK) {
        ESP_LOGI(TAG, "Battery: %lumV (%d%%)",
                 battery_get_voltage_mv(), battery_get_percentage());
    } else {
        ESP_LOGW(TAG, "Battery Module: Init failed (0x%x)", batt_ret);
    }
#else
    ESP_LOGI(TAG, "Battery Module: Disabled");
#endif

    // ========================================================================
    // Step 8.6: Initialize OTA update module
    // ========================================================================
#ifdef CONFIG_NCLE_OTA_ENABLE
    ESP_LOGI(TAG, "OTA Module: Enabled");
    esp_err_t ota_ret = ota_init();
    if (ota_ret == ESP_OK) {
        // Confirm this firmware only after it proves stable (see
        // ota_validate_task), so a bad update that crash-loops is rolled back
        // by the bootloader instead of being marked valid the instant it boots.
        xTaskCreate(ota_validate_task, "ota_valid", 3072, NULL, 1, NULL);
        char part_label[16];
        uint32_t part_addr, part_size;
        ota_get_running_partition_info(part_label, &part_addr, &part_size);
        ESP_LOGI(TAG, "OTA: Running from %s (0x%lx, %luKB)",
                 part_label, part_addr, part_size / 1024);
    } else {
        ESP_LOGW(TAG, "OTA Module: Init failed (0x%x)", ota_ret);
    }
#else
    ESP_LOGI(TAG, "OTA Module: Disabled");
#endif

    // ========================================================================
    // Step 9: Initialize BLE SPP module
    // ========================================================================
#ifdef CONFIG_BLE_SPP_ENABLED
    ESP_LOGI(TAG, "BLE SPP Module: Initializing...");
    esp_err_t ble_ret = ble_spp_init();
    if (ble_ret == ESP_OK) {
        ESP_LOGI(TAG, "BLE SPP Module: Enabled (Device: %s)", ble_spp_get_device_name());

        // Register callback so command responses go to BLE (and USB console).
        // With MQTT present, use the fan-out so a command sent from the server
        // is answered to the server too, not only to the phone.
#ifdef CONFIG_NCLE_MQTT_ENABLE
        cmd_parser_register_output_callback(command_output_callback);
#else
        cmd_parser_register_output_callback(ble_spp_output_callback);
#endif

        // Register WM data callback - sends weight data to mobile app via BLE
#ifdef CONFIG_NCLE_WM_ENABLE
        wm_uart_set_data_callback(wm_ble_data_callback);
        ESP_LOGI(TAG, "WM -> BLE callback registered");
#endif

        // Register MA data callback - sends milk data to mobile app via BLE
#ifdef CONFIG_NCLE_MA_ENABLE
        ma_uart_set_data_callback(ma_ble_data_callback);
        ESP_LOGI(TAG, "MA -> BLE callback registered");
#endif

        // Register GSM status callback - sends signal/registration to mobile app via BLE
#ifdef CONFIG_NCLE_GSM_ENABLE
        gsm_task_set_status_callback(gsm_ble_status_callback, NULL);
        ESP_LOGI(TAG, "GSM -> BLE callback registered");

#ifdef CONFIG_NCLE_GSM_AUTO_START
        /* Field devices have nobody to send a command, so the selected link
         * comes up by itself. link_mode_start() reads the operator's stored
         * choice (gsm by default) and brings up exactly that stack - never
         * both, because two network stacks in memory at once leaves too little
         * heap for a firmware update.
         *
         * All of the work happens on the connectivity task: WM, MA, printer
         * and BLE keep running throughout, including during the ~2 min worst
         * case when every APN fails.
         *
         * gsm_enable / gsm_disable still applies within gsm mode, and
         * link_mode honours it rather than silently undoing a deliberate
         * choice at the next power cycle. */
        link_mode_start();
#else
        ESP_LOGI(TAG, "GSM Module: waiting for 'gsm_enable' command");
#endif
        // gsm_task_start() is NOT called here; waits for BLE command {"command":"gsm_enable"}
#endif
    } else {
        ESP_LOGE(TAG, "BLE SPP Module: Failed to initialize (0x%x)", ble_ret);
    }
#else
    ESP_LOGI(TAG, "BLE SPP Module: Disabled");
#endif

    // ========================================================================
    // Step 9b: Application layer - MQTT publish + weight merge
    // ========================================================================
    // Deliberately OUTSIDE the BLE block above: the cloud path must work on a
    // device with no phone connected, which is the normal field case.
#if defined(CONFIG_NCLE_MA_ENABLE) && defined(CONFIG_NCLE_WM_ENABLE)
    // Feed the weight-capture window from the base drivers' generic events.
    // Registered before MQTT starts, so no reading can be missed.
    ma_uart_set_frame_start_callback(on_ma_frame_start);
    wm_uart_set_value_callback(on_wm_value);
    ESP_LOGI(TAG, "WM capture hooks registered (MA frame start + WM value)");
#endif

#ifdef CONFIG_NCLE_MQTT_ENABLE
    ESP_LOGI(TAG, "MQTT Module: Enabled");

#if defined(CONFIG_NCLE_GSM_ENABLE) && !defined(CONFIG_BLE_SPP_ENABLED)
    // Safety net for one specific path: link_mode_start() lives inside the BLE
    // block, so a build without BLE would never register a link at all and
    // MQTT would believe the device is permanently offline.
    //
    // Guarded on BLE being absent, not called unconditionally. An earlier
    // version ran this every boot on the reasoning that one-shot registration
    // makes a second call free - which is true only when GSM is the running
    // link. In wifi mode it put GSM in the table alongside WiFi: both links
    // registered, only one running, and net_link_active() free to name the
    // wrong one. net_link has 2 slots, so it also left none spare.
    gsm_net_link_register();
#endif

    // Route cloud commands (clv4/<id>/cmd) into the shared command parser.
    mqtt_svc_set_cmd_callback(mqtt_command_handler);
#ifdef CONFIG_BLE_SPP_ENABLED
    // Merged readings and the backlog to the app, and whether it is a live path.
    mqtt_svc_set_ble_live_fn(ble_live_merged);
    mqtt_svc_set_app_present_fn(app_receiving);
#endif

    esp_err_t mqtt_ret = mqtt_svc_start();
    if (mqtt_ret != ESP_OK) {
        ESP_LOGW(TAG, "MQTT Module: start failed (0x%x)", mqtt_ret);
    }
    // The wifi-mode GSM modem check waits for this before it runs.
    link_mode_set_cloud_ready_fn(mqtt_svc_is_connected);

    // ========================================================================
    // Step 9.7: Firmware self-clean (on every new firmware image) - same as WiFi
    // ========================================================================
    // On the first boot of a NEW firmware image, reset the delivery settings to
    // the defaults (the gsm profile, cloud on) and clear the stored-data buffer -
    // so an update never runs on stale settings or flushes readings in an old
    // format. The radio goes back to GSM too (product decision 2026-12-08:
    // "always gsm whenever we load the program") - even from wifi. WiFi
    // details and the meter/printer config are KEPT. A plain restart changes
    // nothing: the device comes back in the mode it was in.
    //
    // "New image" is detected by the app's ELF SHA-256 (esp_app_get_elf_sha256),
    // which changes on EVERY build - so this fires on every build+flash and every
    // FOTA, even when the version string is unchanged. It does NOT fire on a plain
    // reboot or a re-flash of the identical .bin (same hash). Runs after MQTT
    // start so the store-and-forward buffer is mounted.
    {
        if (s_new_fw) {   /* detected at Step 4, before any radio started */
            ESP_LOGW(TAG, "Self-clean: reset delivery settings + clear buffer");
            config_set_mode_profile(MODE_PROFILE_GSM);
            config_set_ble_format(DEFAULT_BLE_DATA_FORMAT);
            config_set_ble_data_mode(DEFAULT_BLE_DATA_MODE);
            config_set_store_forward(DEFAULT_STORE_FORWARD);
            config_set_cloud_enabled(DEFAULT_CLOUD_ENABLED);   /* cloud on */
            uint32_t cleared = sf_clear_all();
            ESP_LOGW(TAG, "Self-clean: cleared %lu stored reading(s)", (unsigned long)cleared);
            /* The radio was already set to GSM at Step 4, before it started. */
            config_set_fw_id(s_app_id);
        }
    }
#else
    ESP_LOGI(TAG, "MQTT Module: Disabled");
#endif

    // Show the active delivery settings on boot, so a tester can read the mode
    // straight off the log without sending get_mode.
    ESP_LOGI(TAG, "Delivery settings: profile=%s format=%s ble_data=%s store_forward=%s cloud=%s",
             config_mode_profile_name(config_get_mode_profile()),
             config_ble_format_name(config_get_ble_format()),
             config_ble_data_mode_name(config_get_ble_data_mode()),
             config_store_forward_name(config_get_store_forward()),
             config_get_cloud_enabled() ? "on" : "off");

    // ========================================================================
    // Step 10: Start console task
    // ========================================================================
    // USB command processing - allows testing via PC terminal
    xTaskCreate(console_task, "console", 8192, NULL, 3, NULL);

    // ========================================================================
    // Initialization complete
    // ========================================================================
    ESP_LOGI(TAG, "========================================");
    ESP_LOGI(TAG, "   System Ready - JSON commands only");
    ESP_LOGI(TAG, "========================================");

    // Log memory status (useful for debugging memory leaks)
    ESP_LOGI(TAG, "Memory: Free heap: %lu bytes", esp_get_free_heap_size());
    ESP_LOGI(TAG, "Memory: Min free heap: %lu bytes", esp_get_minimum_free_heap_size());

    // app_main() returns here, but FreeRTOS tasks continue running forever
}
