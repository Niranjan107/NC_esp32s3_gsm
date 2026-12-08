/**
 * @file device_config.h
 * @brief Device configuration structures and NVS storage
 */

#ifndef _DEVICE_CONFIG_H_
#define _DEVICE_CONFIG_H_

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"
#include "common.h"

#ifdef __cplusplus
extern "C" {
#endif

// Device model definitions (from original project)

// Milk Analyzer Models
#define MA_MODEL_UNKNOWN            -1
#define MA_MODEL_EKOMILK_BOND       1001
#define MA_MODEL_EKOMILK_ULTRA_DPS  1002
#define MA_MODEL_ORIGHT_EKOMILK     1003
#define MA_MODEL_EKOMILK_ULTRA_V1   1004
#define MA_MODEL_ULTRASCAN          2001
#define MA_MODEL_REIL_EMT           2002
#define MA_MODEL_LACTOSURE_ECO      2003
#define MA_MODEL_ESSAE              2004
#define MA_MODEL_AKASHGANGA         3001
#define MA_MODEL_EKOMILK_ULTRA_PRO  3002
#define MA_MODEL_INDIZ_SMART        3003
#define MA_MODEL_PROMPT_ISMART      3004
#define MA_MODEL_PROMPT_FATOMATIC   4001
#define MA_MODEL_INDIZ_MILKOFAT     4002
#define MA_MODEL_FATOCARE_SOLAR     4003
#define MA_MODEL_STIPL              5001

// Weighing Machine Models
#define WM_MODEL_UNKNOWN            -1
#define WM_MODEL_TYPE_1_KG          9001
#define WM_MODEL_TYPE_2_LT          9002
#define WM_MODEL_TYPE_3_LT          9003
#define WM_MODEL_TYPE_4_KG          9004
#define WM_MODEL_TYPE_4_LT          9005
#define WM_MODEL_TYPE_6             9006    // Dollar prefix format ($L000.88)
#define WM_MODEL_CONT               9000

// Printer Models
#define PRINTER_MODEL_UNKNOWN       -1
#define PRINTER_MODEL_GENERIC       8000

// Default configuration values
#define DEFAULT_BAUD_RATE           9600
#define DEFAULT_DATA_BITS           DATA_BITS_8
#define DEFAULT_STOP_BITS           STOP_BITS_1
#define DEFAULT_PARITY              PARITY_NONE

// Where MA/WM readings are delivered over BLE. The cloud path is never
// affected by this setting - readings always go to MQTT (and to the flash
// buffer when the broker is down).
//
//   AUTO   - BLE readings only while MQTT is DOWN. Once the broker is
//            connected the app stops receiving readings, because the cloud
//            is already carrying them. This is the default.
//   ALWAYS - BLE readings always sent, i.e. both paths at once (pre-2.0.0.1005
//            behaviour). Kept for sites that need the app to display live.
//   OFF    - BLE readings never sent.
//
// Gated on the BROKER being connected, not on WiFi: a router with no internet
// gives connected=true/cloud=false, and there the app must keep receiving or
// the reading would be visible nowhere.
//
// Command replies are NOT affected - they always go over BLE, so the app can
// still provision WiFi and run diag on a device that is online.
#define BLE_DATA_AUTO               0
#define BLE_DATA_ALWAYS             1
#define BLE_DATA_OFF                2
#define DEFAULT_BLE_DATA_MODE       BLE_DATA_AUTO

// BLE data FORMAT - the shape of readings sent over BLE (independent of the
// mode above, which only decides whether they are sent at all).
//   RAW  - separate {"device":"ma"...} and continuous {"device":"wm"...}
//          messages, exactly as they come off the UARTs.
//   MQTT - the same merged shape the cloud gets: the settled WM weight folded
//          into the MA message as "wm" (via wm_capture), and no separate WM
//          stream. Lets the app relay readings to the server byte-identical to
//          MQTT, and lets the flash backlog replay to the app cleanly.
// Trade-off: MQTT format drops the live WM tick stream over BLE.
#define BLE_FMT_RAW                 0
#define BLE_FMT_MQTT                1
#ifdef CONFIG_NCLE_BLE_DATA_FORMAT_MQTT
#define DEFAULT_BLE_DATA_FORMAT     BLE_FMT_MQTT
#else
#define DEFAULT_BLE_DATA_FORMAT     BLE_FMT_RAW
#endif

// Store-and-forward MODE: what to do with a reading while the broker is DOWN.
// Buffered readings are flushed to the cloud on reconnect and deleted only
// after the broker's PUBACK. Independent of the BLE format and mode.
//
//   APP (default) - every reading is stored first. Broker down + app receiving
//                   -> it goes to the app and is deleted straight after sending
//                   (the app carries it to the server). No app -> it stays stored.
//   FLASH         - every reading is stored first and waits for the broker. The
//                   connector guarantees cloud delivery itself.
//   OFF           - NEVER store. For a site with no internet at all, where the
//                   app is the only delivery path. Turning it off also clears
//                   any stranded buffered data.
//
// link_mode=off has no internet, so it stores only in APP mode with the MQTT BLE
// format, where the app can collect the reading later.
#define SF_OFF                      0
#define SF_FLASH                    1
#define SF_APP                      2
#define DEFAULT_STORE_FORWARD       SF_APP

// Product-mode profile, set by set_mode - the one command field staff use. It
// sets the three delivery settings above, the cloud flag below, and (for gsm and
// wifi) which radio runs:
//   CLV4 - format=raw,  ble_data=always, store_forward=off, cloud OFF, GSM and
//          WiFi both off. No reading reaches the server; the phone only.
//   WIFI - format=mqtt, ble_data=auto,   store_forward=app, cloud on, WiFi radio
//   GSM  - format=mqtt, ble_data=auto,   store_forward=app, cloud on, GSM radio.
//          The default.
#define MODE_PROFILE_CLV4           0
#define MODE_PROFILE_WIFI           1
#define MODE_PROFILE_GSM            2
#define DEFAULT_MODE_PROFILE        MODE_PROFILE_GSM

// Cloud uplink on/off. This is what makes "clv4" a TRUE BLE-only profile.
//   true  (default) - the broker may connect and readings reach the server
//                     (the "gsm" and "wifi" profiles).
//   false           - the broker is never started; NO reading reaches the
//                     server, even if a radio were up. Readings go to the
//                     app only (the "clv4" profile). set_mode flips this
//                     together with the three settings above.
#define DEFAULT_CLOUD_ENABLED       true

// Which connectivity stack is running. Exactly one, ever.
//
// This is a memory constraint, not a preference: a spike measured both stacks
// initialised together leaving 43 KB of heap free, against the ~45 KB FOTA
// needs to download an image. GSM alone leaves ~124 KB. So the mode does not
// select a PREFERENCE among running links - it selects which one is brought
// up at all. The other is never initialised.
//
// GSM  - the default. An unconfigured device behaves exactly as before this
//        setting existed.
// WIFI - for a site whose SIM has failed but which has a router. GSM is torn
//        down first; esp_wifi_init() runs only on entering this mode.
// OFF  - neither radio. Readings go to the app over BLE, which is what the
//        pre-GSM CLV4 did.
//
// Chosen by the operator from the app and stored here, so a machine powered
// off between the morning and evening collection sessions comes back in the
// mode it was left in. BLE is unaffected by all three and is always the way
// back - including out of a wifi mode whose router has been replaced.
#define LINK_MODE_GSM               0
#define LINK_MODE_WIFI              1
#define LINK_MODE_OFF               2
#define DEFAULT_LINK_MODE           LINK_MODE_GSM

// Device configuration structure
typedef struct {
    uart_port_config_t ma_config;       // Milk Analyzer config
    uart_port_config_t wm_config;       // Weighing Machine config
    uart_port_config_t printer_config;  // Printer config
    char device_name[32];               // BLE device name
    uint8_t ble_data_mode;              // BLE_DATA_AUTO / _ALWAYS / _OFF
    uint8_t store_forward;              // SF_OFF / SF_FLASH / SF_APP (default SF_APP)
    uint8_t link_mode;                  // LINK_MODE_GSM / _WIFI / _OFF
    uint8_t ble_data_format;            // BLE_FMT_RAW / _MQTT
    uint8_t mode_profile;               // MODE_PROFILE_CLV4 / _WIFI / _GSM
    bool    cloud_enabled;              // true=cloud allowed (gsm/wifi), false=BLE-only (clv4)
} device_config_t;

// Global device configuration (extern)
extern device_config_t g_device_config;

// Configuration functions
void config_load_defaults(device_config_t *config);
esp_err_t config_load_from_nvs(device_config_t *config);
esp_err_t config_save_to_nvs(const device_config_t *config);
esp_err_t config_reset_to_defaults(void);

// BLE reading delivery mode (BLE_DATA_AUTO / _ALWAYS / _OFF)
esp_err_t config_set_ble_data_mode(uint8_t mode);
uint8_t   config_get_ble_data_mode(void);
const char *config_ble_data_mode_name(uint8_t mode);

// Store-and-forward mode (SF_OFF / SF_FLASH / SF_APP)
esp_err_t config_set_store_forward(uint8_t mode);
uint8_t   config_get_store_forward(void);
const char *config_store_forward_name(uint8_t mode);

// BLE data format (BLE_FMT_RAW / _MQTT)
esp_err_t config_set_ble_format(uint8_t format);
uint8_t   config_get_ble_format(void);
const char *config_ble_format_name(uint8_t format);

// Product-mode profile last chosen with set_mode (MODE_PROFILE_*). Only records
// the name - set_mode applies the settings it stands for.
esp_err_t config_set_mode_profile(uint8_t profile);
uint8_t   config_get_mode_profile(void);
const char *config_mode_profile_name(uint8_t profile);

// Firmware-identity marker for the on-flash self-clean. Holds the app-image hash
// the device last booted (empty + error if never saved), so ANY new build/flash
// is detected - not just a version-string change. get reads it; set stores it.
esp_err_t config_get_fw_id(char *out, size_t sz);
esp_err_t config_set_fw_id(const char *id);

// Cloud uplink on/off (true = cloud allowed "gsm"/"wifi", false = BLE-only "clv4")
esp_err_t config_set_cloud_enabled(bool enabled);
bool      config_get_cloud_enabled(void);

// Which connectivity stack runs (LINK_MODE_GSM / _WIFI / _OFF).
// Setting this only records the choice - link_mode_switch() does the work of
// tearing one stack down and bringing the other up.
esp_err_t config_set_link_mode(uint8_t mode);
uint8_t   config_get_link_mode(void);
const char *config_link_mode_name(uint8_t mode);

// Individual port configuration
esp_err_t config_set_ma_port(const uart_port_config_t *config);
esp_err_t config_set_wm_port(const uart_port_config_t *config);
esp_err_t config_set_printer_port(const uart_port_config_t *config);

// Get configuration JSON
void config_get_json(char *buffer, size_t buffer_size);

#ifdef __cplusplus
}
#endif

#endif // _DEVICE_CONFIG_H_
