/**
 * @file mqtt_client_svc.c
 * @brief MQTT cloud service — connect, online/offline status, publish, commands.
 */
#include "mqtt_client_svc.h"
#include "sdkconfig.h"

#ifdef CONFIG_NCLE_MQTT_ENABLE
/* ==== MQTT enabled: full implementation ================================== */

#include <string.h>
#include <stdio.h>
#include <stdint.h>
#include "mqtt_client.h"          /* ESP-IDF esp-mqtt */
#include "esp_crt_bundle.h"       /* public-CA trust for mqtts:// (TLS) */
#include "esp_log.h"
#include "net_link.h"             /* "can I send right now?" - transport-agnostic */
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/event_groups.h"
#include "store_forward.h"        /* offline buffer (LittleFS) */
#include "wm_capture.h"           /* merge settled WM weight into the MA message */
#include "local_pricing.h"        /* standalone offline extract+print (Part 1) */
#include "ncle_time.h"            /* NTP clock stamp (NTP_DT) for each reading */
#include "esp_random.h"           /* esp_random() - HW RNG for the per-boot uid base */

/* Settings from base's `config`. Forward-declared rather than including
 * device_config.h, which pulls in the UART port types this layer has no business
 * knowing about. */
uint8_t config_get_store_forward(void);
uint8_t config_get_ble_format(void);
uint8_t config_get_ble_data_mode(void);
bool    config_get_cloud_enabled(void);
#define BLE_DATA_MODE_ALWAYS 1 /* mirrors BLE_DATA_ALWAYS in device_config.h */
#define BLE_FMT_MQTT      1   /* mirrors BLE_FMT_MQTT in device_config.h */
#define SF_OFF            0   /* mirrors SF_OFF   in device_config.h */
#define SF_APP            2   /* mirrors SF_APP   in device_config.h */

/* From the `common` component (MAC-based device id). Forward-declared rather
 * than including common.h, whose include guard collides with a header pulled
 * in transitively by mqtt_client.h, which would skip common.h here. */
extern uint64_t get_unique_id(void);

/* ---- Broker address + credentials ----------------------------------------
 * Real broker details live in `mqtt_secrets.h` (gitignored, copied from
 * mqtt_secrets.h.example) so they never reach the repository. That file is
 * OPTIONAL - without it the build falls back to the menuconfig values, which
 * default to the public test broker with no authentication. Nothing depends on
 * the file existing. */
#if defined(__has_include)
#  if __has_include("mqtt_secrets.h")
#    include "mqtt_secrets.h"
#  endif
#endif
#ifndef NCLE_MQTT_URI
#define NCLE_MQTT_URI   CONFIG_NCLE_MQTT_BROKER_URI
#endif
#ifndef NCLE_MQTT_USER
#define NCLE_MQTT_USER  CONFIG_NCLE_MQTT_USERNAME
#endif
#ifndef NCLE_MQTT_PASS
#define NCLE_MQTT_PASS  CONFIG_NCLE_MQTT_PASSWORD
#endif

static const char *TAG = "MQTT_SVC";

/* Presence payloads for clv4/<id>/status. JSON so every topic the server
 * consumes (data / resp / status) has the same shape and one parser handles
 * all three. `offline` is the MQTT Last-Will: its payload is fixed when the
 * client connects, so the broker publishes exactly this if the device drops. */
#define STATUS_ONLINE_JSON   "{\"status\":\"online\"}"
#define STATUS_OFFLINE_JSON  "{\"status\":\"offline\"}"

/* Per-record unique id. No RTC and maybe never any WiFi/GSM/NTP, so the id cannot
 * use the clock. It must also never repeat across reboots and must survive an
 * NVS erase - so it uses NO persistent storage either. Instead: a 64-bit random
 * base drawn ONCE per power-on from the hardware RNG, plus a per-reading counter
 * that resets each boot. uid = "<device-id>-<boot-random>-<counter>". Same boot
 * -> counter differs; different boots -> the 64-bit random differs (collision
 * odds ~1 in 1e18 over the board's life). Nothing to persist, nothing to erase. */
static uint64_t s_uid_boot = 0;             /* random base, set once per boot */
static uint32_t s_uid_seq  = 0;             /* per-reading counter, resets each boot */

/* Topics/identity */
static char s_device_id[16];
static char s_client_id[24];
static char s_data_topic[48];
static char s_cmd_topic[48];
static char s_resp_topic[48];
static char s_status_topic[48];

static esp_mqtt_client_handle_t s_client = NULL;
static volatile bool s_connected = false;
static mqtt_cmd_cb_t s_cmd_cb = NULL;

/* BLE feed for merged readings, registered by main.c. Used for live readings in
 * `mqtt` BLE format, and for the backlog in store_forward "app" mode. */
static void (*s_ble_live)(const char *json, int len) = NULL;

/* "Is a BLE app connected AND receiving readings right now?" Registered by
 * main.c. NULL -> no app path. */
static bool (*s_app_present)(void) = NULL;

/* Diagnostics counters (read by the BLE `diag` command in a later step). */
static volatile uint32_t s_published = 0;   /* readings actually sent to broker */
static volatile uint32_t s_dropped   = 0;   /* readings not sent (offline/queue full) */
static volatile uint32_t s_deduped   = 0;   /* continuous-meter repeats skipped     */
static volatile uint32_t s_garbage   = 0;   /* offline frames too corrupt to parse   */
static volatile uint32_t s_to_app    = 0;   /* handed to the app over BLE, link down */
static bool s_buffer_warned = false;        /* "nearly full" warning already sent   */

/* Message buffers / queues.
 *  - s_out_queue: readings to publish (producer = WM/MA callback, Task 2)
 *  - s_cmd_queue: commands received from clv4/<id>/cmd (Task 3). Processed on
 *    a dedicated task so a slow command (e.g. printing) never blocks the MQTT
 *    event task / connection. */
#define MQTT_MSG_MAX   1200
#define MQTT_QUEUE_LEN 8
#define MQTT_CMD_QUEUE_LEN 4
typedef struct {
    int  len;
    bool store;     /* decided once when the reading is taken: goes via flash */
    bool to_app;    /* not stored, and the app was receiving when it was taken */
    char data[MQTT_MSG_MAX];
} mqtt_msg_t;
static QueueHandle_t s_out_queue = NULL;
static QueueHandle_t s_cmd_queue = NULL;

/* ---- Continuous-meter de-duplication --------------------------------------
 * A continuous MA (models 3xxx/4xxx) repeats the SAME frame many times per
 * second. Without this guard every repeat would be published AND (when offline)
 * written to flash, flooding both the broker and LittleFS. We publish the FIRST
 * occurrence of a reading and skip byte-identical repeats until the content
 * changes (next farmer / new test). The check is on the RAW MA json (before the
 * WM merge) so a skipped duplicate also costs no 200 ms WM-grace delay.
 * BLE/USB are unaffected - they output every frame (live display).
 * Single-threaded: only the MA RX task calls mqtt_svc_publish_data(), so the
 * baseline needs no lock. Assumes distinct milk tests never produce byte-
 * identical readings - the same assumption the server's MD5 dedup already makes. */
#define MA_PREFIX      "{\"device\":\"ma\""
#define MA_PREFIX_LEN  14
static char s_last_ma[MQTT_MSG_MAX];        /* last accepted MA reading (raw) */
static int  s_last_ma_len = 0;

/* Store-and-forward flush uses delete-after-ACK: we wait for the broker's
 * PUBACK before removing a buffered record from flash (so nothing is lost on a
 * reboot). The MQTT event task sets SF_ACK_BIT when MQTT_EVENT_PUBLISHED fires
 * for the msg_id the flush loop is waiting on. */
#define SF_ACK_BIT   (1 << 0)
static EventGroupHandle_t s_sf_evt = NULL;
static volatile int s_sf_pending_msgid = -1;

void mqtt_svc_set_cmd_callback(mqtt_cmd_cb_t cb) { s_cmd_cb = cb; }
void mqtt_svc_set_ble_live_fn(void (*fn)(const char *json, int len)) { s_ble_live = fn; }
void mqtt_svc_set_app_present_fn(bool (*fn)(void)) { s_app_present = fn; }
bool mqtt_svc_is_connected(void) { return s_connected; }
const char *mqtt_svc_broker_uri(void) { return NCLE_MQTT_URI; }

/* Suspend/resume for FOTA - see the header for why this exists. s_suspended
 * stops mqtt_task restarting the client behind our back the moment it notices
 * the link is up. */
static volatile bool s_suspended = false;

void mqtt_svc_suspend(void)
{
    if (!s_client || s_suspended) {
        return;
    }
    s_suspended = true;
    esp_mqtt_client_stop(s_client);
    s_connected = false;
    ESP_LOGI(TAG, "MQTT suspended (freeing TLS session)");
}

void mqtt_svc_resume(void)
{
    if (!s_client || !s_suspended) {
        return;
    }
    s_suspended = false;
    esp_err_t err = esp_mqtt_client_start(s_client);
    ESP_LOGI(TAG, "MQTT resumed (%s)", esp_err_to_name(err));
}

void mqtt_svc_get_stats(mqtt_svc_stats_t *out)
{
    if (!out) {
        return;
    }
    out->connected = s_connected;
    out->published = s_published;
    out->dropped   = s_dropped;
    out->deduped   = s_deduped;
    out->buffered  = sf_count();
}

static void build_ids(void)
{
    unsigned long long uid = (unsigned long long)get_unique_id();
    snprintf(s_device_id,   sizeof(s_device_id),   "%012llx", uid);
    snprintf(s_client_id,   sizeof(s_client_id),   "clv4-%s", s_device_id);
    snprintf(s_data_topic,  sizeof(s_data_topic),  "clv4/%s/data",   s_device_id);
    snprintf(s_cmd_topic,   sizeof(s_cmd_topic),   "clv4/%s/cmd",    s_device_id);
    snprintf(s_resp_topic,  sizeof(s_resp_topic),  "clv4/%s/resp",   s_device_id);
    snprintf(s_status_topic,sizeof(s_status_topic),"clv4/%s/status", s_device_id);
    ESP_LOGI(TAG, "Device id=%s  data=%s  cmd=%s", s_device_id, s_data_topic, s_cmd_topic);
    /* NOTE: the random uid base is NOT drawn here. esp_random() only returns true
     * randomness once the RF subsystem (WiFi/BT) is running; drawing it this early
     * could yield a weak/repeatable value and cause cross-boot id collisions. It
     * is drawn lazily on the first reading instead (uid_base_ready) - by then the
     * radio is long up, so entropy is full. */
}

/* Draw this power cycle's random uid base once, on the first reading. Two 32-bit
 * HW-RNG reads -> a 64-bit base; the per-reading counter resets to 0. Lazy so the
 * RF subsystem is already up and esp_random() is fully seeded. */
static void uid_base_ready(void)
{
    if (s_uid_boot == 0) {
        s_uid_boot = ((uint64_t)esp_random() << 32) | (uint64_t)esp_random();
        s_uid_seq  = 0;
        ESP_LOGI(TAG, "Record uid base: %s-%016llx-* (random, per-boot)",
                 s_device_id, (unsigned long long)s_uid_boot);
    }
}

static void mqtt_event_handler(void *args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = (esp_mqtt_event_handle_t)event_data;
    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_CONNECTED:
            s_connected = true;
            ESP_LOGI(TAG, "Connected to broker");
            /* Announce online (retained) + subscribe to commands */
            esp_mqtt_client_publish(s_client, s_status_topic, STATUS_ONLINE_JSON, 0, 1, 1);
            esp_mqtt_client_subscribe(s_client, s_cmd_topic, 1);

            /* Publish startup version notification to response topic */
            #ifdef NCLE_FIRMWARE_VERSION
            {
                char boot_msg[128];
                snprintf(boot_msg, sizeof(boot_msg),
                         "{\"response_message\":\"device_boot\",\"status_code\":0,\"data\":{\"version\":\"%s\"}}",
                         NCLE_FIRMWARE_VERSION);
                esp_mqtt_client_publish(s_client, s_resp_topic, boot_msg, 0, 1, 0);
            }
            #endif
            break;
        case MQTT_EVENT_DISCONNECTED:
            s_connected = false;
            ESP_LOGW(TAG, "Disconnected from broker");
            break;
        case MQTT_EVENT_DATA:
            /* Incoming command on clv4/<id>/cmd. Copy it onto the command queue
             * and return fast — the actual command runs on mqtt_cmd_task so a
             * slow action (e.g. printing) never blocks the MQTT event task.
             * Single-message commands only (payload <= MQTT buffer size). */
            if (s_cmd_queue && event->data_len > 0 &&
                event->data_len == event->total_data_len) {
                mqtt_msg_t cmd;
                int n = event->data_len;
                if (n > MQTT_MSG_MAX) {
                    n = MQTT_MSG_MAX;   /* guard oversized payloads */
                }
                cmd.len = n;
                memcpy(cmd.data, event->data, (size_t)n);
                if (xQueueSend(s_cmd_queue, &cmd, 0) != pdTRUE) {
                    ESP_LOGW(TAG, "Command queue full, dropped incoming command");
                }
            } else if (event->data_len != event->total_data_len) {
                ESP_LOGW(TAG, "Chunked command payload not supported (len=%d/%d)",
                         event->data_len, event->total_data_len);
            }
            break;
        case MQTT_EVENT_PUBLISHED:
            /* Broker ACKed a QoS-1 publish. If it's the store-and-forward
             * record the flush loop is waiting on, signal it to delete it. */
            if (s_sf_evt && event->msg_id == s_sf_pending_msgid) {
                xEventGroupSetBits(s_sf_evt, SF_ACK_BIT);
            }
            break;
        case MQTT_EVENT_ERROR:
            ESP_LOGW(TAG, "MQTT error event");
            break;
        default:
            break;
    }
}

/* Outgoing publisher task (Task 2 gives it work) */
static void mqtt_task(void *arg)
{
    (void)arg;
    mqtt_msg_t msg;
    static char sfbuf[MQTT_MSG_MAX];
    static char sfpath[48];
    bool client_started = false;
    const char *started_on = NULL;   /* net_link name the client was started on */

    while (1) {
        /* Start the MQTT client once the network link comes up (once), so we
         * don't spam DNS/connect errors while it is still coming up. Which
         * transport that is - WiFi here, GSM in the GSM product - is not this
         * layer's business; net_link answers only "is it usable now?".
         * IMPORTANT: this is a non-blocking check - the queue drain below runs
         * from boot so an offline reading is written to FLASH within one loop,
         * never left in the RAM queue (power-loss safe, and the 8-deep queue
         * can't overflow during a long outage). */
        bool cloud_on = config_get_cloud_enabled();
        bool link_up  = net_link_is_up();
        const char *active = net_link_active();
        if (!client_started && !s_suspended && cloud_on && link_up) {
            esp_err_t err = esp_mqtt_client_start(s_client);
            ESP_LOGI(TAG, "MQTT client started on %s (%s)", active, esp_err_to_name(err));
            client_started = true;
            started_on = active;
        } else if (client_started && link_up && started_on &&
                   strcmp(active, started_on) != 0) {
            /* The radio changed under the client (set_mode gsm <-> wifi). Its
             * connection belonged to the old link - possibly cut half-way
             * through connecting - and on hardware it did not recover on the
             * new one. Stop it, and the branch above starts a fresh client on
             * the link that is up now. */
            ESP_LOGW(TAG, "Network changed (%s -> %s) - restarting MQTT on the new link",
                     started_on, active);
            esp_mqtt_client_stop(s_client);
            s_connected = false;
            client_started = false;
        } else if (client_started && !cloud_on) {
            /* Switched to clv4 (BLE-only): stop the broker so NO reading reaches
             * the cloud, even though the radio may still be connected.
             * Reversible - set_mode gsm/wifi re-enables and the branch above
             * restarts it. */
            esp_mqtt_client_stop(s_client);
            s_connected = false;
            client_started = false;
            ESP_LOGW(TAG, "MQTT stopped - clv4 (cloud off): readings go to the app only");
        }

        /* Take a reading, or wake every 500 ms to flush the offline backlog. */
        if (xQueueReceive(s_out_queue, &msg, pdMS_TO_TICKS(500)) == pdTRUE) {
            /* Store-and-forward currently buffers MA readings ONLY. WM is a
             * continuous stream (many near-identical ticks) - buffering every
             * tick would thrash flash, so WM offline handling is deferred
             * pending a team decision (see roadmap: WM store-and-forward).
             * WM: publish if online, else drop (BLE + console still deliver). */
            if (msg.store) {
                /* EVERY MA reading goes to flash first - online or not - and is
                 * delivered by the loop below: to the broker, removing the file
                 * only after its PUBACK, or to the app, removing it after sending.
                 *
                 * Publishing directly when "online" used to skip that guarantee:
                 * esp_mqtt_client_publish() can fail (or be accepted into an
                 * outbox that never drains) on a link that LOOKS up but is dead,
                 * and the reading was then neither retried nor buffered - lost,
                 * while the log claimed success. Milk readings are payment data,
                 * so the flash round-trip is worth it: one delivery path, and a
                 * record only disappears once the broker has acknowledged it. */
                sf_buffer(msg.data, msg.len);

                /* Warn once when the buffer is nearly full, so the operator and
                 * the server hear about it BEFORE the oldest readings start
                 * being evicted. Hysteresis (90% up / 80% down) stops it
                 * chattering around the threshold. */
                sf_info_t si;
                sf_get_info(&si);
                if (!s_buffer_warned && si.used_pct >= 90) {
                    s_buffer_warned = true;
                    char warn[160];
                    int n = snprintf(warn, sizeof(warn),
                                     "{\"response_message\":\"buffer_nearly_full\",\"status_code\":-1,"
                                     "\"data\":{\"used_pct\":%u,\"records\":%lu,\"capacity_left\":%lu}}",
                                     (unsigned)si.used_pct, (unsigned long)si.records,
                                     (unsigned long)si.capacity_left);
                    ESP_LOGW(TAG, "Offline buffer %u%% full (%lu readings, ~%lu left) - oldest will be evicted",
                             (unsigned)si.used_pct, (unsigned long)si.records,
                             (unsigned long)si.capacity_left);
                    mqtt_svc_publish_resp(warn, n);
                } else if (s_buffer_warned && si.used_pct < 80) {
                    s_buffer_warned = false;    /* drained -> re-arm the warning */
                }
            } else {
                /* WM (not buffered - a continuous stream would thrash flash), or
                 * store-and-forward unavailable: publish if online, else drop.
                 * The return IS checked here so the counters tell the truth. */
                if (s_connected && s_client) {
                    int mid = esp_mqtt_client_publish(s_client, s_data_topic,
                                                      msg.data, msg.len, 1, 0);
                    if (mid >= 0) {
                        s_published++;
                        ESP_LOGI(TAG, "Published reading #%lu (%d bytes) -> %s",
                                 (unsigned long)s_published, msg.len, s_data_topic);
                    } else {
                        s_dropped++;
                        ESP_LOGW(TAG, "Publish REJECTED by client, dropped reading (dropped=%lu)",
                                 (unsigned long)s_dropped);
                    }
                } else if (msg.to_app) {
                    /* Not stored (store_forward off), and the app was receiving
                     * when it was taken: it has this reading. Not a loss, so it
                     * is counted separately and logged calmly. */
                    s_to_app++;
                    ESP_LOGI(TAG, "Broker down - reading delivered to the app over BLE (app=%lu)",
                             (unsigned long)s_to_app);
                } else {
                    s_dropped++;
                    ESP_LOGW(TAG, "Broker offline, dropped reading (dropped=%lu)",
                             (unsigned long)s_dropped);
                }
            }
        }

        /* Flush ONE buffered record per loop when connected (keeps the queue
         * drained between flushes). Delete only after the broker's PUBACK. */
        if (s_connected && s_client && s_sf_evt && sf_count() > 0) {
            int len = 0;
            if (sf_oldest(sfbuf, sizeof(sfbuf), &len, sfpath, sizeof(sfpath))) {
                xEventGroupClearBits(s_sf_evt, SF_ACK_BIT);
                int mid = esp_mqtt_client_publish(s_client, s_data_topic, sfbuf, len, 1, 0);
                if (mid >= 0) {
                    s_sf_pending_msgid = mid;
                    EventBits_t b = xEventGroupWaitBits(s_sf_evt, SF_ACK_BIT,
                                                        pdTRUE, pdTRUE, pdMS_TO_TICKS(5000));
                    s_sf_pending_msgid = -1;
                    if (b & SF_ACK_BIT) {
                        sf_delete(sfpath);          /* confirmed -> remove from flash */
                        s_published++;
                        ESP_LOGI(TAG, "Flushed %s (published=%lu, buffered left=%lu)",
                                 sfpath, (unsigned long)s_published,
                                 (unsigned long)sf_count());
                        /* ble_data "always": the app gets a copy too, once per
                         * reading - after the ACK, so a resend cannot repeat it. */
                        if (config_get_ble_data_mode() == BLE_DATA_MODE_ALWAYS &&
                            config_get_ble_format() == BLE_FMT_MQTT &&
                            s_ble_live && s_app_present && s_app_present()) {
                            s_ble_live(sfbuf, len);
                        }
                    } else {
                        ESP_LOGW(TAG, "Flush ACK timeout for %s - retry later", sfpath);
                    }
                }
                /* mid < 0 -> publish failed (disconnected); retry next loop */
            }
        }
        /* Broker down: flash -> app over BLE, ONLY in store_forward "app" mode,
         * oldest-first. BLE has no ACK, so the record is deleted right after
         * sending; deleting means the cloud will not also get it. In "flash" mode
         * this does NOT run: the record waits for the broker. Nor in raw format,
         * where the app already got the raw message when the reading was taken
         * and flash is the cloud's copy only. */
        else if (!s_connected && config_get_store_forward() == SF_APP &&
                 config_get_ble_format() == BLE_FMT_MQTT &&
                 s_ble_live && s_app_present && s_app_present() &&
                 sf_count() > 0) {
            int len = 0;
            if (sf_oldest(sfbuf, sizeof(sfbuf), &len, sfpath, sizeof(sfpath))) {
                s_ble_live(sfbuf, len);
                sf_delete(sfpath);
                ESP_LOGI(TAG, "Flushed %s to the app over BLE (buffered left=%lu)",
                         sfpath, (unsigned long)sf_count());
            }
        }
    }
}

/* Incoming command processor. Runs OFF the MQTT event task, so executing a
 * command (which may print, reconfigure a UART, etc.) can take as long as it
 * needs without blocking the MQTT connection. Delivers each command to the
 * registered callback (main.c -> parse_and_process_commands). */
static void mqtt_cmd_task(void *arg)
{
    (void)arg;
    mqtt_msg_t cmd;
    while (1) {
        if (xQueueReceive(s_cmd_queue, &cmd, portMAX_DELAY) == pdTRUE) {
            if (s_cmd_cb) {
                ESP_LOGI(TAG, "Command from cloud (%d bytes)", cmd.len);
                s_cmd_cb(cmd.data, cmd.len);
            }
        }
    }
}

esp_err_t mqtt_svc_start(void)
{
    build_ids();

    /* Mount the offline store-and-forward buffer (LittleFS on `storage`) and
     * create the event group used to confirm flush publishes. */
    sf_init();
    s_sf_evt = xEventGroupCreate();

    s_out_queue = xQueueCreate(MQTT_QUEUE_LEN, sizeof(mqtt_msg_t));
    if (!s_out_queue) {
        ESP_LOGE(TAG, "queue create failed");
        return ESP_FAIL;
    }

    s_cmd_queue = xQueueCreate(MQTT_CMD_QUEUE_LEN, sizeof(mqtt_msg_t));
    if (!s_cmd_queue) {
        ESP_LOGE(TAG, "cmd queue create failed");
        return ESP_FAIL;
    }

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri     = NCLE_MQTT_URI,
        .credentials.client_id  = s_client_id,
        .session.keepalive      = 60,
        /* NOTE: Persistent session (.session.disable_clean_session = true) is
         * deferred to Stage 3 - its effect (broker queuing commands during an
         * outage) needs the internal broker to honour it and can't be tested
         * reliably on the public broker. Enabled there, alongside TLS. */
        .session.last_will = {
            .topic  = s_status_topic,
            .msg    = STATUS_OFFLINE_JSON,
            .msg_len = 0,       /* 0 = strlen */
            .qos    = 1,
            .retain = 1,
        },
        /* 2 KB RX/TX buffer so a full receipt arrives in ONE message (no
         * chunking to reassemble). Commands/receipts are well under this. */
        .buffer.size = 2048,
        /* TLS trust anchor for mqtts:// URIs: the ESP-IDF certificate bundle
         * (same one FOTA uses for HTTPS) validates any broker with a public-CA
         * certificate - HiveMQ Cloud (Let's Encrypt), AWS, Azure, etc. Ignored
         * for plain mqtt:// . A broker with a PRIVATE CA needs its CA PEM here
         * instead (.broker.verification.certificate). */
        .broker.verification.crt_bundle_attach = esp_crt_bundle_attach,
    };

    /* Username/password auth - only sent when a username is configured, so
     * anonymous brokers (public test broker) are unaffected. */
    if (sizeof(NCLE_MQTT_USER) > 1) {
        cfg.credentials.username = NCLE_MQTT_USER;
        cfg.credentials.authentication.password = NCLE_MQTT_PASS;
        ESP_LOGI(TAG, "Broker auth: user '%s'", NCLE_MQTT_USER);
    } else {
        ESP_LOGI(TAG, "Broker auth: anonymous");
    }

    s_client = esp_mqtt_client_init(&cfg);
    if (!s_client) {
        ESP_LOGE(TAG, "client init failed");
        return ESP_FAIL;
    }
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);

    /* The task waits for the network link, then starts the client (see mqtt_task). */
    /* 8192: the task keeps a ~1.2KB mqtt_msg_t on its stack plus the esp-mqtt
     * publish path; 4096 overflowed during a QoS1 flush burst (HW-seen 2026-07-22). */
    if (xTaskCreate(mqtt_task, "mqtt_svc", 8192, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        return ESP_FAIL;
    }
    /* Command processor (runs commands off the MQTT event task). Larger stack
     * because it runs the full command parser (cJSON + printer + response). */
    if (xTaskCreate(mqtt_cmd_task, "mqtt_cmd", 8192, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "cmd task create failed");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "MQTT service started (will connect once the link is up)");
    return ESP_OK;
}

/**
 * Does this reading go through flash? Asked once, when the reading is taken, and
 * the answer travels with it: asking again later is how a reading was once lost,
 * when the broker dropped between "send it to the app?" and "store it?" and the
 * two answers disagreed. Deliberately does not depend on the broker or the app:
 * every path out starts from flash, and the delivery loop picks the path.
 *
 * link_mode=off has no internet, so flash is only worth filling while the app can
 * still collect from it (store_forward "app", merged format). Otherwise nothing
 * on this device would ever deliver the record and it would evict in a loop.
 * Asked through net_link_any_enabled() so this layer never learns which
 * connectivity components exist.
 */
static bool goes_to_flash(void)
{
    uint8_t sf_mode = config_get_store_forward();
    if (!sf_available() || sf_mode == SF_OFF) {
        return false;
    }
    if (!net_link_any_enabled()) {
        return sf_mode == SF_APP && config_get_ble_format() == BLE_FMT_MQTT;
    }
    return true;
}

/**
 * Hand a copy of an already-formed reading JSON to the MQTT queue.
 * NON-BLOCKING: called from the WM/MA data callback, so it must never stall
 * the data path. If the queue is full (MQTT slow/offline) the reading is
 * dropped for MQTT only — BLE + console have already delivered it.
 */
void mqtt_svc_publish_data(const char *json, int len)
{
    if (!s_out_queue || !json || len <= 0) {
        return;
    }

    /* Continuous-meter de-dup (see s_last_ma note): skip a byte-identical
     * repeat of the last MA reading we accepted. Only MA messages are deduped;
     * anything else passes straight through. Done here - before the WM merge -
     * so a skipped duplicate incurs no WM-grace delay and never touches flash. */
    if (len >= MA_PREFIX_LEN && memcmp(json, MA_PREFIX, MA_PREFIX_LEN) == 0) {
        if (len == s_last_ma_len && (size_t)len <= sizeof(s_last_ma) &&
            memcmp(json, s_last_ma, len) == 0) {
            s_deduped++;
            return;                         /* identical repeat -> skip silently */
        }
        if ((size_t)len <= sizeof(s_last_ma)) {
            memcpy(s_last_ma, json, len);   /* new reading -> new baseline */
            s_last_ma_len = len;
        } else {
            s_last_ma_len = 0;              /* too big to cache -> never dedup it */
        }
    }

    mqtt_msg_t msg;
    /* Merge this transaction's settled WM weight into MA messages (the single
     * cloud-format function in wm_capture). Non-MA messages are copied verbatim.
     * Output fits msg.data (MQTT_MSG_MAX). */
    int n = wm_capture_merge_into_ma(json, len, msg.data, sizeof(msg.data));
    if (n <= 0) {
        return;
    }
    msg.len = n;

    /* Stamp fresh vs stored AT CAPTURE TIME (same as the WiFi product).
     * publish_data runs synchronously on the reading path, so the link state
     * here is the state when the reading was taken. "stored":true means no live
     * delivery path existed at that moment (broker down AND no app receiving) -
     * the reading waits in flash and is replayed later, so the receiver must NOT
     * trust its arrival time as the capture time. "stored":false means it went
     * out in real-time. Frozen into the bytes now. MA only (WM is a live stream,
     * never buffered).
     *
     * NTP_DT carries ONLY the connector's clock ("DD/MM/YY HH:MM" IST, from SNTP
     * or set_rtc; "" until set this power cycle) - exactly like "wm" carries
     * only the WM weight. The analyser's own date/time stays inside "data". */
    if (n >= MA_PREFIX_LEN && memcmp(msg.data, MA_PREFIX, MA_PREFIX_LEN) == 0) {
        bool live = s_connected || (s_app_present && s_app_present());
        char dd[12] = "", tt[8] = "", dt[24] = "";
        if (ncle_time_now(dd, sizeof(dd), tt, sizeof(tt))) {
            snprintf(dt, sizeof(dt), "%s %s", dd, tt);
        }
        /* Per-reading unique id (reserved here - this runs once per ACCEPTED
         * reading, after the continuous-repeat de-dup above, so a continuous
         * meter firing the same frame many times/second does not burn ids). */
        uid_base_ready();                 /* draw the per-boot random base once */
        uint32_t seq = ++s_uid_seq;
        char uid[48];
        snprintf(uid, sizeof(uid), "%s-%016llx-%08lx",
                 s_device_id, (unsigned long long)s_uid_boot, (unsigned long)seq);
        char stamped[MQTT_MSG_MAX];
        int m = snprintf(stamped, sizeof(stamped),
                         "%.*s,\"stored\":%s,\"NTP_DT\":\"%s\",\"uid\":\"%s\"%.*s",
                         MA_PREFIX_LEN, msg.data, live ? "false" : "true", dt, uid,
                         n - MA_PREFIX_LEN, msg.data + MA_PREFIX_LEN);
        if (m > 0) {
            if (m >= (int)sizeof(msg.data)) {
                m = (int)sizeof(msg.data) - 1;
            }
            memcpy(msg.data, stamped, m);
            msg.data[m] = '\0';
            n = m;
            msg.len = n;
        }
        /* Visible in the serial monitor so NTP_DT can be checked without the
         * broker: empty = clock not set this power cycle at capture time. */
        ESP_LOGI(TAG, "MA stamp: stored=%s NTP_DT=\"%s\" uid=%s",
                 live ? "false" : "true", dt, uid);
    }

    /* One decision per reading. Stored -> the delivery loop sends it to the
     * broker or the app. Not stored (store_forward off) -> the app gets it now:
     * in MQTT format from here (main.c's callback gates this on ble_data_mode),
     * in raw format it already got the raw message from main.c. */
    bool is_ma = (n >= MA_PREFIX_LEN && memcmp(msg.data, MA_PREFIX, MA_PREFIX_LEN) == 0);

    /* Standalone local pricing: extract + log + price + print. Fires only when
     * the connector is fully offline - no broker AND no app - which is exactly
     * the condition under which this reading is being buffered, not delivered.
     * The merged reading in msg.data carries data/model + the WM weight.
     *
     * Its return value also gates flash storage: if the payload is too corrupt
     * to parse (false), buffering it would only fill flash with garbage the
     * server will reject later, so we drop it here instead. Online readings are
     * never gated - they are delivered and removed immediately, so they cannot
     * accumulate, and the server stays the authority for anything the box's
     * extractor does not recognise. */
    bool printed = false;
    if (is_ma) {
        bool offline = !s_connected && !(s_app_present && s_app_present());
        if (offline) {
            if (!local_reading_process(msg.data, n, &printed)) {
                s_garbage++;
                ESP_LOGW(TAG, "offline reading unparseable -> not buffered "
                              "(flash saved, total garbage=%lu)",
                         (unsigned long)s_garbage);
                return;   /* do not store or queue corrupt bytes */
            }
            /* printed was set by local_reading_process: true only if the
             * connector actually printed the offline slip (FAT-only meters do
             * not print -> stays false, so the app may still print it). Online
             * records leave as printed:false; whoever prints them dedups by uid. */
        }
    }

    /* Stamp the print status into the MA record (after the offline print, so it
     * reflects what actually happened). Injected like the stored/NTP_DT/uid block
     * above - right after the MA prefix. */
    if (is_ma) {
        char stamped2[MQTT_MSG_MAX];
        int m2 = snprintf(stamped2, sizeof(stamped2), "%.*s,\"printed\":%s%.*s",
                          MA_PREFIX_LEN, msg.data, printed ? "true" : "false",
                          n - MA_PREFIX_LEN, msg.data + MA_PREFIX_LEN);
        if (m2 > 0) {
            if (m2 >= (int)sizeof(msg.data)) {
                m2 = (int)sizeof(msg.data) - 1;
            }
            memcpy(msg.data, stamped2, m2);
            msg.data[m2] = '\0';
            n = m2;
            msg.len = n;
        }
    }

    msg.store  = is_ma && goes_to_flash();
    msg.to_app = false;
    if (!msg.store) {
        if (config_get_ble_format() == BLE_FMT_MQTT && s_ble_live) {
            s_ble_live(msg.data, n);
        }
        msg.to_app = is_ma && s_app_present && s_app_present();
    }

    if (xQueueSend(s_out_queue, &msg, 0) != pdTRUE) {
        s_dropped++;          /* queue full -> drop (never block the caller) */
        ESP_LOGW(TAG, "Queue full, dropped reading (total dropped=%lu)",
                 (unsigned long)s_dropped);
    }
}

/**
 * Publish a command reply/ack to clv4/<id>/resp. Best-effort: if the broker is
 * not connected the reply is simply not sent (BLE + console already have it).
 * Called from a normal task (mqtt_cmd_task or the BLE/console task via the
 * combined output callback), never from the MQTT event handler.
 */
void mqtt_svc_publish_resp(const char *json, int len)
{
    if (s_client && s_connected && json && len > 0) {
        esp_mqtt_client_publish(s_client, s_resp_topic, json, len, 1, 0);
    }
}

#else /* !CONFIG_NCLE_MQTT_ENABLE */
/* ==== MQTT disabled: no-op stubs ========================================= */
/* Callers already guard on CONFIG_NCLE_MQTT_ENABLE; these keep the component
 * compiling and linking so the firmware behaves identically to a non-MQTT
 * build. */

esp_err_t mqtt_svc_start(void) { return ESP_OK; }
bool mqtt_svc_is_connected(void) { return false; }
const char *mqtt_svc_broker_uri(void) { return "disabled"; }
void mqtt_svc_suspend(void) { }
void mqtt_svc_resume(void) { }
void mqtt_svc_get_stats(mqtt_svc_stats_t *out)
{
    if (out) {
        out->connected = false; out->published = 0;
        out->dropped = 0; out->deduped = 0; out->buffered = 0;
    }
}
void mqtt_svc_publish_data(const char *json, int len) { (void)json; (void)len; }
void mqtt_svc_publish_resp(const char *json, int len) { (void)json; (void)len; }
void mqtt_svc_set_cmd_callback(mqtt_cmd_cb_t cb) { (void)cb; }
void mqtt_svc_set_ble_live_fn(void (*fn)(const char *json, int len)) { (void)fn; }
void mqtt_svc_set_app_present_fn(bool (*fn)(void)) { (void)fn; }

#endif /* CONFIG_NCLE_MQTT_ENABLE */
