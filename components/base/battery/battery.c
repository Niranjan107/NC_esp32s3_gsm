/**
 * @file battery.c
 * @brief Battery voltage monitoring implementation for NCLite ESP32-S3
 *
 * PURPOSE:
 * This module monitors battery voltage using the ESP32-S3's ADC on GPIO6.
 * It provides voltage readings, percentage estimates, and JSON output for
 * the mobile app to display battery status.
 *
 * WHY THIS MODULE EXISTS:
 * Dairy collection centers often use battery-powered connectors.
 * Operators need to know battery status to avoid unexpected shutdowns
 * during milk collection operations. This module:
 * 1. Reads battery voltage via ADC
 * 2. Accounts for voltage divider ratio
 * 3. Calculates percentage estimate
 * 4. Provides JSON data for mobile app
 *
 * HARDWARE SETUP:
 * ┌─────────────────────────────────────────────────────────────────────────┐
 * │                        Battery Voltage Divider                          │
 * │                                                                          │
 * │    Battery +  ────┬──── R1 (100K) ────┬──── GPIO6 (ADC1_CH5)            │
 * │                   │                    │                                 │
 * │                   │              R2 (100K)                               │
 * │                   │                    │                                 │
 * │    Battery -  ────┴────────────────────┴──── GND                        │
 * │                                                                          │
 * │    Vout = Vbat × R2/(R1+R2) = Vbat × 0.5                                │
 * │    Example: 4.2V battery → 2.1V at GPIO6                                │
 * └─────────────────────────────────────────────────────────────────────────┘
 *
 * ESP32-S3 ADC CHARACTERISTICS:
 * - ADC1_CHANNEL_5 = GPIO6
 * - 12-bit resolution (0-4095)
 * - With ADC_ATTEN_DB_12: 0-3.3V range (approximately)
 * - Non-linear at extremes, best accuracy in 150-2450mV range
 *
 * CALIBRATION:
 * ESP-IDF provides ADC calibration based on eFuse values burned at factory.
 * This module uses esp_adc_cal for more accurate voltage readings.
 *
 * DATA FLOW:
 * ┌─────────────────────────────────────────────────────────────────────────┐
 * │                         battery.c (THIS FILE)                           │
 * │                                                                          │
 * │  1. battery_init() - Configure ADC, load calibration                    │
 * │  2. battery_get_voltage_mv() - Read ADC, apply calibration & divider    │
 * │  3. battery_get_percentage() - Map voltage to 0-100%                    │
 * │  4. battery_get_json() - Format for mobile app                          │
 * └─────────────────────────────────────────────────────────────────────────┘
 *                                    │
 *                              JSON output
 *                                    │
 *                                    ▼
 * ┌─────────────────────────────────────────────────────────────────────────┐
 * │  {"device":"battery","voltage_mv":3850,"percentage":72,"status":"good"} │
 * │                                                                          │
 * │  → cmd_parser (self_diagnosis includes battery status)                  │
 * │  → BLE (s_output_callback → ble_spp_send)                               │
 * └─────────────────────────────────────────────────────────────────────────┘
 */

#include "battery.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_log.h"
#include <string.h>
#include <stdio.h>
#ifdef CONFIG_NCLE_BATTERY_CHARGE_STATUS
#include "driver/gpio.h"
#include "esp_timer.h"
#endif

static const char *TAG = "BATTERY";

// ============================================================================
// Internal State
//
// PURPOSE: Module-level variables for battery monitoring
// ============================================================================

/**
 * ADC Handle
 * ESP-IDF 5.x uses oneshot ADC driver with handle-based API.
 */
static adc_oneshot_unit_handle_t s_adc_handle = NULL;

/**
 * ADC Calibration Handle
 * Provides voltage-accurate readings based on factory eFuse calibration.
 */
static adc_cali_handle_t s_cali_handle = NULL;

/**
 * Calibration Available Flag
 * True if calibration scheme was successfully initialized.
 * If false, we fall back to raw ADC values with linear approximation.
 */
static bool s_cali_available = false;

/**
 * Initialization Flag
 */
static bool s_initialized = false;

/**
 * Runtime Voltage Divider Ratio
 * Can be adjusted via battery_set_divider_ratio() for calibration.
 */
static float s_divider_ratio = BATTERY_DIVIDER_RATIO;

// ============================================================================
// Internal Functions
//
// PURPOSE: Helper functions for ADC operations
// ============================================================================

/**
 * @brief Initialize ADC calibration
 *
 * PURPOSE:
 * Set up ADC calibration using ESP-IDF's calibration scheme.
 * ESP32-S3 supports curve fitting calibration for better accuracy.
 *
 * INPUT:
 * @param unit - ADC unit (ADC_UNIT_1 for GPIO6)
 * @param atten - Attenuation setting
 * @param out_handle - Output calibration handle
 *
 * OUTPUT:
 * @return true if calibration initialized successfully
 *
 * CALIBRATION SCHEMES:
 * ESP32-S3 supports:
 * - Line fitting: Simple linear correction
 * - Curve fitting: Polynomial correction (more accurate)
 *
 * Factory eFuse values provide per-chip calibration data.
 */
static bool init_adc_calibration(adc_unit_t unit, adc_atten_t atten,
                                  adc_cali_handle_t *out_handle)
{
    adc_cali_handle_t handle = NULL;
    esp_err_t ret = ESP_FAIL;
    bool calibrated = false;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    // Try curve fitting first (most accurate)
    if (!calibrated) {
        ESP_LOGI(TAG, "Attempting curve fitting calibration");
        adc_cali_curve_fitting_config_t cali_config = {
            .unit_id = unit,
            .atten = atten,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        ret = adc_cali_create_scheme_curve_fitting(&cali_config, &handle);
        if (ret == ESP_OK) {
            calibrated = true;
            ESP_LOGI(TAG, "Curve fitting calibration enabled");
        }
    }
#endif

#if ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    // Fall back to line fitting
    if (!calibrated) {
        ESP_LOGI(TAG, "Attempting line fitting calibration");
        adc_cali_line_fitting_config_t cali_config = {
            .unit_id = unit,
            .atten = atten,
            .bitwidth = ADC_BITWIDTH_DEFAULT,
        };
        ret = adc_cali_create_scheme_line_fitting(&cali_config, &handle);
        if (ret == ESP_OK) {
            calibrated = true;
            ESP_LOGI(TAG, "Line fitting calibration enabled");
        }
    }
#endif

    *out_handle = handle;
    if (!calibrated) {
        ESP_LOGW(TAG, "No calibration scheme available, using raw values");
    }

    return calibrated;
}

/**
 * @brief Deinitialize ADC calibration
 *
 * PURPOSE:
 * Free calibration resources when shutting down.
 *
 * INPUT:
 * @param handle - Calibration handle to free
 */
static void deinit_adc_calibration(adc_cali_handle_t handle)
{
    if (handle == NULL) return;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_delete_scheme_curve_fitting(handle);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_delete_scheme_line_fitting(handle);
#endif
}

/**
 * @brief Read ADC with averaging
 *
 * PURPOSE:
 * Read multiple ADC samples and return the average.
 * Averaging reduces noise for more stable readings.
 *
 * INPUT:
 * @param num_samples - Number of samples to average
 *
 * OUTPUT:
 * @return Average raw ADC value
 *
 * WHY AVERAGING?
 * ADC readings have inherent noise. Taking multiple samples and
 * averaging them reduces random noise by sqrt(N) factor.
 * 64 samples → 8x noise reduction.
 */
static uint32_t read_adc_averaged(int num_samples)
{
    if (!s_initialized || s_adc_handle == NULL) {
        return 0;
    }

    uint32_t sum = 0;
    int valid_samples = 0;
    int raw_value;

    for (int i = 0; i < num_samples; i++) {
        esp_err_t ret = adc_oneshot_read(s_adc_handle, BATTERY_ADC_CHANNEL, &raw_value);
        if (ret == ESP_OK) {
            sum += raw_value;
            valid_samples++;
        }
    }

    if (valid_samples == 0) {
        ESP_LOGE(TAG, "No valid ADC samples");
        return 0;
    }

    return sum / valid_samples;
}

/**
 * @brief Convert raw ADC value to voltage in millivolts
 *
 * PURPOSE:
 * Convert raw ADC reading to calibrated voltage, then apply
 * voltage divider ratio to get actual battery voltage.
 *
 * INPUT:
 * @param raw_adc - Raw ADC value (0-4095)
 *
 * OUTPUT:
 * @return Battery voltage in millivolts
 *
 * CALCULATION:
 * 1. If calibration available: Use calibrated voltage
 * 2. Else: Linear approximation (raw * 3300 / 4095 for 12-bit)
 * 3. Multiply by divider ratio to get battery voltage
 */
static uint32_t raw_to_battery_voltage_mv(uint32_t raw_adc)
{
    int voltage_mv = 0;

    if (s_cali_available && s_cali_handle != NULL) {
        // Use calibrated conversion
        esp_err_t ret = adc_cali_raw_to_voltage(s_cali_handle, (int)raw_adc, &voltage_mv);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Calibration conversion failed, using linear");
            voltage_mv = (raw_adc * 3300) / 4095;
        }
    } else {
        // Linear approximation for 12-bit ADC with 3.3V reference
        voltage_mv = (raw_adc * 3300) / 4095;
    }

    // Apply voltage divider ratio to get actual battery voltage
    uint32_t battery_mv = (uint32_t)(voltage_mv * s_divider_ratio);

    return battery_mv;
}

/**
 * @brief Calculate battery percentage from voltage
 *
 * PURPOSE:
 * Map battery voltage to 0-100% estimate.
 *
 * INPUT:
 * @param voltage_mv - Battery voltage in millivolts
 *
 * OUTPUT:
 * @return Percentage (0-100)
 *
 * NOTE:
 * This is a simple linear mapping. For more accurate percentage,
 * a lookup table based on battery discharge curve would be better.
 * Li-Ion discharge is non-linear (flat in middle, steep at ends).
 */
static uint8_t voltage_to_percentage(uint32_t voltage_mv)
{
    if (voltage_mv >= BATTERY_VOLTAGE_FULL_MV) {
        return 100;
    }
    if (voltage_mv <= BATTERY_VOLTAGE_EMPTY_MV) {
        return 0;
    }

    // Linear interpolation between empty and full
    uint32_t range = BATTERY_VOLTAGE_FULL_MV - BATTERY_VOLTAGE_EMPTY_MV;
    uint32_t offset = voltage_mv - BATTERY_VOLTAGE_EMPTY_MV;

    return (uint8_t)((offset * 100) / range);
}

/**
 * @brief Determine battery status from percentage
 *
 * PURPOSE:
 * Map percentage to status category.
 *
 * INPUT:
 * @param percentage - Battery percentage (0-100)
 *
 * OUTPUT:
 * @return battery_status_t enumeration value
 */
static battery_status_t percentage_to_status(uint8_t percentage)
{
    if (percentage > 80) return BATTERY_STATUS_FULL;
    if (percentage > 50) return BATTERY_STATUS_GOOD;
    if (percentage > 20) return BATTERY_STATUS_LOW;
    return BATTERY_STATUS_CRITICAL;
}

/**
 * @brief Get status string from status enum
 *
 * PURPOSE:
 * Convert status enum to human-readable string for JSON output.
 *
 * INPUT:
 * @param status - Battery status enumeration
 *
 * OUTPUT:
 * @return Status string
 */
static const char* status_to_string(battery_status_t status)
{
    switch (status) {
        case BATTERY_STATUS_FULL:     return "full";
        case BATTERY_STATUS_GOOD:     return "good";
        case BATTERY_STATUS_LOW:      return "low";
        case BATTERY_STATUS_CRITICAL: return "critical";
        case BATTERY_STATUS_CHARGING: return "charging";
        default:                      return "unknown";
    }
}

// ============================================================================
// Public API Implementation
//
// PURPOSE: External functions called by main.c and cmd_parser.c
// ============================================================================

/**
 * @brief Initialize battery voltage monitoring
 *
 * PURPOSE:
 * Configure ADC1_CHANNEL_5 (GPIO6) for battery voltage measurement.
 * Sets up oneshot ADC driver and calibration.
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return ESP_OK on success, error code on failure
 *
 * INITIALIZATION:
 * 1. Create ADC oneshot unit for ADC1
 * 2. Configure channel (GPIO6) with attenuation
 * 3. Initialize calibration scheme
 *
 * CALLED FROM: app_main() in main.c
 */
#ifdef CONFIG_NCLE_BATTERY_CHARGE_STATUS
/* ===========================================================================
 * Charger status (CHRG / STDBY) -> charge state
 * ===========================================================================
 * The battery sense line reads ~4.2 V whenever USB power is present, whether a
 * full battery is fitted or none at all - so voltage alone cannot tell them
 * apart. The charger's two open-drain status pins can (active low, 10K pull-ups
 * on board):
 *
 *   CHRG low            -> charging
 *   STDBY low           -> charge complete (full)
 *   both high, stable   -> no charger input -> running on battery
 *   both toggling       -> no battery fitted (the TP4056 recharge-cycles when
 *                          there is nothing to hold the BAT node, blinking both
 *                          pins every few seconds)
 *
 * A small esp_timer samples the pins every 250 ms so the toggling case can be
 * told apart from a stable level. The result is cached and read lock-free.
 */
#define CHG_SAMPLE_MS      250
/* "No battery": on USB power but the cell reads near-empty (~0%). A real cell
 * being charged is never down here; with no cell fitted the sense node sits at
 * this low voltage. 3100mV is just above the 3000mV "empty" (0%) threshold. */
#define NO_BATT_MV         3100
/* Near end-of-charge the TP4056 alternates CHRG/STDBY every cycle, so the raw
 * state flaps charging<->full. Only commit a new state once it has held this
 * long, so the reported state (and the log) is steady, not flapping at 4 Hz. */
#define STATE_DEBOUNCE_TICKS 12           /* 12 * 250ms = 3 s */

static volatile battery_charge_state_t s_chg_state = BATTERY_CHG_UNKNOWN;
static esp_timer_handle_t s_chg_timer = NULL;

/* Last % measured while running on the battery (no USB), or -1 if not yet
 * measured since boot. While charging, the charger lifts the sense line to
 * ~4.2 V, so the voltage-based % reads too high (HW 2026-10-14: 89% -> 96%).
 * battery_get_display_percentage() shows this value instead. */
#define REAL_PCT_REFRESH_TICKS 40         /* 40 * 250ms = 10 s */
static volatile int s_last_real_pct = -1;

static void chg_sample_cb(void *arg)
{
    (void)arg;

    int chrg  = gpio_get_level(BATTERY_CHRG_GPIO);   /* 0 = charging */
    int stdby = gpio_get_level(BATTERY_STDBY_GPIO);  /* 0 = full     */
    uint32_t mv = battery_get_voltage_mv();
    bool power = (chrg == 0 || stdby == 0);          /* charger active -> USB in */

    /* "No battery": on USB power but the cell reads near-empty (~0%). A real
     * cell being charged is never down at empty; with no cell fitted the sense
     * node sits there. `power` keeps a genuinely empty cell running on battery
     * (no USB) classed as "discharging", not "no battery". */
    /* Three simple states: charging (on USB with a cell) / no_battery (on USB
     * but reads ~0%) / battery (running on the cell, no USB). */
    battery_charge_state_t inst;
    if (power && mv < NO_BATT_MV) {
        inst = BATTERY_CHG_ABSENT;        /* on USB but ~0% -> no cell        */
    } else if (power) {
        inst = BATTERY_CHG_CHARGING;      /* on USB with a cell               */
    } else {
        inst = BATTERY_CHG_DISCHARGING;   /* both pins high -> on battery      */
    }
    (void)stdby;

    /* Debounce: a new state must hold for STATE_DEBOUNCE_TICKS before it is
     * committed, so the charging<->full dither near full does not flap the
     * reported state. While it dithers, neither candidate reaches the count,
     * so the committed state simply holds (it is still topping off). */
    static battery_charge_state_t cand = BATTERY_CHG_UNKNOWN;
    static int cand_ticks = 0;
    if (inst == cand) {
        if (cand_ticks < 1000) cand_ticks++;
    } else {
        cand = inst;
        cand_ticks = 1;
    }

    if (cand_ticks >= STATE_DEBOUNCE_TICKS && s_chg_state != cand) {
        s_chg_state = cand;
        ESP_LOGI(TAG, "Charge state: %s (%lumV)", battery_charge_state_str(cand), mv);
    }

    /* On battery the voltage-based % is the real one: remember it (at once on
     * entering the state, then every 10 s) for display while charging.
     * Also require the pins to say "no USB" right now (inst): for the 3 s
     * debounce after a plug-in the committed state is still DISCHARGING while
     * the charger already lifts the voltage, and saving then gave a too-high %
     * (HW 2026-12-09: 83% on battery -> 88% after replug). */
    static int real_ticks = 0;
    if (s_chg_state == BATTERY_CHG_DISCHARGING && inst == BATTERY_CHG_DISCHARGING) {
        if (s_last_real_pct < 0 || ++real_ticks >= REAL_PCT_REFRESH_TICKS) {
            real_ticks = 0;
            s_last_real_pct = voltage_to_percentage(mv);
        }
    } else {
        real_ticks = REAL_PCT_REFRESH_TICKS;   /* refresh at once on unplug */
    }
}

static void charge_status_init(void)
{
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << BATTERY_CHRG_GPIO) | (1ULL << BATTERY_STDBY_GPIO),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,   /* board also has 10K pull-ups */
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGW(TAG, "charge-status GPIO config failed (CHRG=%d STDBY=%d)",
                 BATTERY_CHRG_GPIO, BATTERY_STDBY_GPIO);
        return;
    }
    const esp_timer_create_args_t args = {
        .callback = chg_sample_cb,
        .name = "batt_chg",
    };
    if (esp_timer_create(&args, &s_chg_timer) == ESP_OK) {
        esp_timer_start_periodic(s_chg_timer, (uint64_t)CHG_SAMPLE_MS * 1000);
        ESP_LOGI(TAG, "Charge status: CHRG=GPIO%d STDBY=GPIO%d",
                 BATTERY_CHRG_GPIO, BATTERY_STDBY_GPIO);
    }
}

battery_charge_state_t battery_get_charge_state(void)
{
    return s_chg_state;
}

uint8_t battery_get_display_percentage(void)
{
    battery_charge_state_t cs = s_chg_state;
    if (cs == BATTERY_CHG_ABSENT) {
        return 0;                               /* no cell fitted */
    }
    int real = s_last_real_pct;
    if ((cs == BATTERY_CHG_CHARGING || cs == BATTERY_CHG_FULL) && real >= 0) {
        return (uint8_t)real;                   /* last real % before USB */
    }
    /* On battery, or never measured on battery since boot (booted on USB):
     * the voltage-based % - possibly high while charging, as before. */
    return battery_get_percentage();
}
#else  /* CONFIG_NCLE_BATTERY_CHARGE_STATUS disabled */
battery_charge_state_t battery_get_charge_state(void)
{
    return BATTERY_CHG_UNKNOWN;
}
static inline void charge_status_init(void) { }
uint8_t battery_get_display_percentage(void)
{
    return battery_get_percentage();
}
#endif

const char *battery_charge_state_str(battery_charge_state_t state)
{
    switch (state) {
        case BATTERY_CHG_DISCHARGING: return "battery";     /* on the cell    */
        case BATTERY_CHG_CHARGING:
        case BATTERY_CHG_FULL:        return "charging";    /* on USB power    */
        case BATTERY_CHG_ABSENT:      return "no_battery";
        default:                      return "unknown";
    }
}

esp_err_t battery_init(void)
{
    if (s_initialized) {
        ESP_LOGW(TAG, "Already initialized");
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Initializing battery monitor on GPIO%d", BATTERY_ADC_GPIO);

    // Create ADC oneshot unit
    adc_oneshot_unit_init_cfg_t init_config = {
        .unit_id = BATTERY_ADC_UNIT,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    esp_err_t ret = adc_oneshot_new_unit(&init_config, &s_adc_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to create ADC unit: %s", esp_err_to_name(ret));
        return ret;
    }

    // Configure ADC channel
    adc_oneshot_chan_cfg_t chan_config = {
        .bitwidth = ADC_BITWIDTH_DEFAULT,
        .atten = BATTERY_ADC_ATTEN,
    };
    ret = adc_oneshot_config_channel(s_adc_handle, BATTERY_ADC_CHANNEL, &chan_config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure ADC channel: %s", esp_err_to_name(ret));
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
        return ret;
    }

    // Initialize calibration
    s_cali_available = init_adc_calibration(BATTERY_ADC_UNIT, BATTERY_ADC_ATTEN,
                                             &s_cali_handle);

    s_initialized = true;
    charge_status_init();   /* no-op unless CONFIG_NCLE_BATTERY_CHARGE_STATUS */
    ESP_LOGI(TAG, "Battery monitor initialized (divider ratio: %.2f)", s_divider_ratio);

    // Log initial reading
    uint32_t voltage = battery_get_voltage_mv();
    uint8_t percentage = battery_get_percentage();
    ESP_LOGI(TAG, "Initial battery: %lumV (%d%%)", voltage, percentage);

    return ESP_OK;
}

/**
 * @brief Deinitialize battery monitoring
 *
 * PURPOSE:
 * Release ADC resources.
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return ESP_OK on success
 */
esp_err_t battery_deinit(void)
{
    if (!s_initialized) {
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Deinitializing battery monitor");

    // Free calibration
    if (s_cali_handle != NULL) {
        deinit_adc_calibration(s_cali_handle);
        s_cali_handle = NULL;
    }

    // Delete ADC unit
    if (s_adc_handle != NULL) {
        adc_oneshot_del_unit(s_adc_handle);
        s_adc_handle = NULL;
    }

    s_cali_available = false;
    s_initialized = false;

    return ESP_OK;
}

/**
 * @brief Get battery voltage in millivolts
 *
 * PURPOSE:
 * Read ADC and calculate actual battery voltage accounting for divider.
 * Uses averaging and calibration for accurate readings.
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return Battery voltage in millivolts
 *
 * EXAMPLE:
 * If divider ratio is 2.0 and ADC reads 2000mV:
 * Battery voltage = 2000 * 2.0 = 4000mV (4.0V)
 */
uint32_t battery_get_voltage_mv(void)
{
    if (!s_initialized) {
        ESP_LOGW(TAG, "Not initialized");
        return 0;
    }

    // Read averaged raw ADC value
    uint32_t raw_adc = read_adc_averaged(BATTERY_ADC_SAMPLES);

    // Convert to battery voltage
    uint32_t voltage_mv = raw_to_battery_voltage_mv(raw_adc);

    ESP_LOGD(TAG, "ADC raw=%lu, voltage=%lumV", raw_adc, voltage_mv);

    return voltage_mv;
}

/**
 * @brief Get battery percentage
 *
 * PURPOSE:
 * Calculate estimated battery percentage based on voltage.
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return Battery percentage (0-100)
 *
 * NOTE:
 * Uses linear interpolation. For better accuracy with specific
 * battery chemistry, implement a voltage-to-SoC lookup table.
 */
uint8_t battery_get_percentage(void)
{
    uint32_t voltage_mv = battery_get_voltage_mv();
    return voltage_to_percentage(voltage_mv);
}

/**
 * @brief Get battery status
 *
 * PURPOSE:
 * Get current battery status (full, good, low, critical).
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return Battery status enumeration value
 */
battery_status_t battery_get_status(void)
{
    uint8_t percentage = battery_get_percentage();
    return percentage_to_status(percentage);
}

/**
 * @brief Get complete battery information
 *
 * PURPOSE:
 * Get all battery metrics in one call. More efficient than
 * calling individual functions when multiple values needed.
 *
 * INPUT:
 * @param info - Pointer to battery_info_t structure to fill
 *
 * OUTPUT:
 * @return ESP_OK on success, ESP_ERR_INVALID_ARG if info is NULL
 *
 * FILLED FIELDS:
 * - voltage_mv: Battery voltage in millivolts
 * - percentage: Estimated percentage (0-100)
 * - status: FULL, GOOD, LOW, or CRITICAL
 * - raw_adc: Raw ADC value for debugging
 */
esp_err_t battery_get_info(battery_info_t *info)
{
    if (info == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (!s_initialized) {
        ESP_LOGW(TAG, "Not initialized");
        memset(info, 0, sizeof(battery_info_t));
        info->status = BATTERY_STATUS_UNKNOWN;
        return ESP_ERR_INVALID_STATE;
    }

    // Read raw ADC once
    info->raw_adc = read_adc_averaged(BATTERY_ADC_SAMPLES);

    // Calculate voltage
    info->voltage_mv = raw_to_battery_voltage_mv(info->raw_adc);

    // Calculate percentage
    info->percentage = voltage_to_percentage(info->voltage_mv);

    // Determine status
    info->status = percentage_to_status(info->percentage);

    return ESP_OK;
}

/**
 * @brief Get battery status as JSON string
 *
 * PURPOSE:
 * Format battery information as JSON for mobile app.
 * Used by cmd_parser for battery status responses.
 *
 * INPUT:
 * @param buffer - Output buffer for JSON string
 * @param buffer_size - Size of output buffer
 *
 * OUTPUT:
 * @return Number of characters written
 *
 * JSON FORMAT:
 * {"device":"battery","voltage_mv":3850,"percentage":72,"status":"good"}
 */
int battery_get_json(char *buffer, size_t buffer_size)
{
    if (buffer == NULL || buffer_size == 0) {
        return 0;
    }

    battery_info_t info;
    battery_get_info(&info);

    return snprintf(buffer, buffer_size,
        "{\"device\":\"battery\",\"voltage_mv\":%lu,\"percentage\":%d,\"status\":\"%s\",\"state\":\"%s\"}",
        info.voltage_mv,
        info.percentage,
        status_to_string(info.status),
        battery_charge_state_str(battery_get_charge_state())
    );
}

/**
 * @brief Check if battery is low
 *
 * PURPOSE:
 * Quick check for low battery condition.
 * Used to trigger warnings or low-power mode.
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return true if battery voltage is below BATTERY_VOLTAGE_LOW_MV
 */
bool battery_is_low(void)
{
    uint32_t voltage_mv = battery_get_voltage_mv();
    return voltage_mv < BATTERY_VOLTAGE_LOW_MV;
}

/**
 * @brief Set voltage divider ratio
 *
 * PURPOSE:
 * Override the default voltage divider ratio at runtime.
 * Useful for calibration or different hardware configurations.
 *
 * INPUT:
 * @param ratio - New divider ratio (e.g., 2.0 for 100K/100K divider)
 *
 * OUTPUT: None
 *
 * EXAMPLE:
 * If your actual divider is slightly off, you can calibrate:
 * 1. Measure actual battery voltage with multimeter
 * 2. Call battery_get_voltage_mv() to get reported voltage
 * 3. Calculate: actual_ratio = actual_voltage / reported_voltage * current_ratio
 * 4. Call battery_set_divider_ratio(actual_ratio)
 */
void battery_set_divider_ratio(float ratio)
{
    if (ratio > 0.0f && ratio < 100.0f) {
        s_divider_ratio = ratio;
        ESP_LOGI(TAG, "Divider ratio set to %.3f", ratio);
    } else {
        ESP_LOGW(TAG, "Invalid divider ratio: %.3f (must be 0-100)", ratio);
    }
}

/**
 * @brief Get raw ADC value (for debugging)
 *
 * PURPOSE:
 * Read raw ADC value without voltage conversion.
 * Useful for debugging and calibration.
 *
 * INPUT: None
 *
 * OUTPUT:
 * @return Raw ADC value (0-4095 for 12-bit ADC)
 */
uint32_t battery_get_raw_adc(void)
{
    return read_adc_averaged(BATTERY_ADC_SAMPLES);
}
