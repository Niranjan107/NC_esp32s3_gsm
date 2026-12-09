/*
 * pricing.c - Layer-B local pricing (Part 2, Steps A + B + C).
 * See pricing.h and docs/superpowers/specs/standalone-local-pricing.md §7.
 */
#include "pricing.h"

#include <string.h>
#include <stdio.h>
#include <math.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "cJSON.h"
#include "cmd_parser.h"     /* cmd_parser_register + send_response */
#include "common.h"         /* STATUS_OK / STATUS_ERR */

static const char *TAG = "pricing";

#define NVS_NS        "pricing"
#define KEY_CHART     "chart"
#define KEY_CAL       "cal"
#define KEY_THFAT     "thfat"
#define KEY_THSNF     "thsnf"
#define KEY_DAIRY     "dairy"
#define KEY_CENTER    "center"
#define KEY_ROLE      "role"
#define KEY_UNIT      "unit"                 /* 0 = litre (default), 1 = kg */
#define KEY_DENS      "dens"                 /* kg per litre, milli-units   */

/* ---- in-RAM state (mirrors NVS) ---- */
static rate_chart_t s_chart;                 /* .valid = false until loaded/set */
static float s_cal_factor   = 1.0f;          /* WM calibration (÷) */
static bool  s_unit_kg      = false;         /* display unit: false=litre, true=kg */
static float s_density      = 1.0f;          /* kg per litre (app sends real value) */
static float s_fat_threshold = 3.0f;         /* reject if fat < this ... */
static float s_snf_threshold = 6.0f;         /* ... AND snf < this (both below) */
static char  s_dairy_name[32]  = "Nitara";    /* printed at top of receipt */
static char  s_center_name[40] = "";          /* collection-centre name line */
static int   s_role = 0;                      /* 0 = VLC (farmer), 1 = MCC (VLC-facing) */

/* ------------------------------------------------------------- NVS helpers */
static void save_chart(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_blob(h, KEY_CHART, &s_chart, sizeof(s_chart));
    nvs_commit(h);
    nvs_close(h);
}

static void save_cal(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    /* store as milli-units to keep them integer (blob-free) values */
    nvs_set_i32(h, KEY_CAL,  (int32_t)lroundf(s_cal_factor * 1000.0f));
    nvs_set_i32(h, KEY_UNIT, s_unit_kg ? 1 : 0);
    nvs_set_i32(h, KEY_DENS, (int32_t)lroundf(s_density * 1000.0f));
    nvs_commit(h);
    nvs_close(h);
}

static void save_threshold(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_i32(h, KEY_THFAT, (int32_t)lroundf(s_fat_threshold * 100.0f));
    nvs_set_i32(h, KEY_THSNF, (int32_t)lroundf(s_snf_threshold * 100.0f));
    nvs_commit(h);
    nvs_close(h);
}

void pricing_init(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t sz = sizeof(s_chart);
        if (nvs_get_blob(h, KEY_CHART, &s_chart, &sz) != ESP_OK || sz != sizeof(s_chart)) {
            memset(&s_chart, 0, sizeof(s_chart));   /* no chart yet */
        }
        int32_t milli = 1000;
        if (nvs_get_i32(h, KEY_CAL, &milli) == ESP_OK && milli > 0) {
            s_cal_factor = milli / 1000.0f;
        } else {
            s_cal_factor = 1.0f;
        }
        int32_t unit = 0;
        if (nvs_get_i32(h, KEY_UNIT, &unit) == ESP_OK) s_unit_kg = (unit != 0);
        int32_t dens = 1000;
        if (nvs_get_i32(h, KEY_DENS, &dens) == ESP_OK && dens > 0) {
            s_density = dens / 1000.0f;
        } else {
            s_density = 1.0f;
        }
        int32_t th;
        if (nvs_get_i32(h, KEY_THFAT, &th) == ESP_OK) s_fat_threshold = th / 100.0f;
        if (nvs_get_i32(h, KEY_THSNF, &th) == ESP_OK) s_snf_threshold = th / 100.0f;
        size_t dn = sizeof(s_dairy_name);
        if (nvs_get_str(h, KEY_DAIRY, s_dairy_name, &dn) != ESP_OK || s_dairy_name[0] == '\0') {
            snprintf(s_dairy_name, sizeof(s_dairy_name), "Nitara");
        }
        size_t cn = sizeof(s_center_name);
        if (nvs_get_str(h, KEY_CENTER, s_center_name, &cn) != ESP_OK) s_center_name[0] = '\0';
        int32_t role = 0;
        if (nvs_get_i32(h, KEY_ROLE, &role) == ESP_OK) s_role = role ? 1 : 0;
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Loaded: chart=%s cal=%.3f unit=%s density=%.3f threshold(fat<%.1f & snf<%.1f)",
             s_chart.valid ? "yes" : "none", s_cal_factor,
             s_unit_kg ? "kg" : "ltr", s_density,
             s_fat_threshold, s_snf_threshold);
}

/* ------------------------------------------------------------- accessors   */
bool  pricing_has_chart(void)  { return s_chart.valid; }
float pricing_calibration(void) { return (s_cal_factor > 0.0f) ? s_cal_factor : 1.0f; }
const char *pricing_dairy_name(void) { return s_dairy_name; }
const char *pricing_center_name(void) { return s_center_name; }
int   pricing_role(void) { return s_role; }

float pricing_apply_calibration(float raw_qty)
{
    float f = pricing_calibration();     /* 0 -> 1.0 guard inside */
    return raw_qty / f;
}

/* ---- quantity unit (litre vs kg) ---- */
bool        pricing_unit_is_kg(void)     { return s_unit_kg; }
float       pricing_density(void)        { return (s_density > 0.0f) ? s_density : 1.0f; }
const char *pricing_qty_unit_label(void) { return s_unit_kg ? "Kg" : "L"; }

/* The weighing machine reports kg. Return it in the user's display unit:
 * litre = kg / density (density = kg per litre). Default density 1.0 keeps
 * litre == kg until the app team sends the real conversion. */
float pricing_qty_to_display(float qty_kg)
{
    if (s_unit_kg) return qty_kg;                 /* keep kg */
    return qty_kg / pricing_density();            /* kg -> litre */
}

/* ------------------------------------------------------------- the formula */
bool pricing_compute(float fat, float snf, float qty,
                     float *rate_out, float *amount_out, bool *reject_out)
{
    if (!s_chart.valid) return false;

    float fatDiff = (fat - s_chart.ideal_fat) * 10.0f;
    float snfDiff = (snf - s_chart.ideal_snf) * 10.0f;
    float fatRate, snfRate;

    if (fat < s_chart.ideal_fat && snf > s_chart.ideal_snf) {      /* conditional case */
        fatRate = fatDiff * s_chart.fat_conditional;
        snfRate = snfDiff * s_chart.snf_conditional;
    } else {
        fatRate = fatDiff * (fatDiff >= 0 ? s_chart.fat_exceed : s_chart.fat_decrease);
        snfRate = snfDiff * (snfDiff >= 0 ? s_chart.snf_exceed : s_chart.snf_decrease);
    }

    float rate = fabsf(s_chart.base_rate + fatRate + snfRate);
    float amount = rate * fabsf(qty);

    if (rate_out)   *rate_out   = rate;
    if (amount_out) *amount_out = amount;
    if (reject_out) *reject_out = (fat < s_fat_threshold && snf < s_snf_threshold);
    return true;
}

/* ------------------------------------------------------------- commands    */
static float jnum(cJSON *root, const char *key, float dflt)
{
    cJSON *j = cJSON_GetObjectItem(root, key);
    return cJSON_IsNumber(j) ? (float)j->valuedouble : dflt;
}

static void jstr(cJSON *root, const char *key, char *dst, size_t sz)
{
    cJSON *j = cJSON_GetObjectItem(root, key);
    if (cJSON_IsString(j) && j->valuestring) {
        snprintf(dst, sz, "%s", j->valuestring);
    } else {
        dst[0] = '\0';
    }
}

/* {"command":"rate_chart_config","milkPriceId":123,"milkPriceGuid":"..",
 *  "createdTimeStamp":"..","baseRate":40.0,"idealFat":4.0,"idealSNF":8.5,
 *  "fatExceedRate":0.30,"fatDecreaseRate":0.40,"snfExceedRate":0.20,
 *  "snfDecreaseRate":0.25,"fatConditionalRate":0.15,"snfConditionalRate":0.15} */
static void handle_rate_chart(cJSON *root)
{
    rate_chart_t c;
    memset(&c, 0, sizeof(c));
    cJSON *j = cJSON_GetObjectItem(root, "milkPriceId");
    c.price_id = cJSON_IsNumber(j) ? j->valueint : 0;
    jstr(root, "milkPriceGuid",    c.guid, sizeof(c.guid));
    jstr(root, "createdTimeStamp", c.ts,   sizeof(c.ts));
    c.base_rate       = jnum(root, "baseRate",           0.0f);
    c.ideal_fat       = jnum(root, "idealFat",           0.0f);
    c.ideal_snf       = jnum(root, "idealSNF",           0.0f);
    c.fat_exceed      = jnum(root, "fatExceedRate",      0.0f);
    c.fat_decrease    = jnum(root, "fatDecreaseRate",    0.0f);
    c.snf_exceed      = jnum(root, "snfExceedRate",      0.0f);
    c.snf_decrease    = jnum(root, "snfDecreaseRate",    0.0f);
    c.fat_conditional = jnum(root, "fatConditionalRate", 0.0f);
    c.snf_conditional = jnum(root, "snfConditionalRate", 0.0f);
    c.valid = true;

    s_chart = c;
    save_chart();
    ESP_LOGI(TAG, "Rate chart stored: id=%d base=%.2f idealFAT=%.2f idealSNF=%.2f",
             c.price_id, c.base_rate, c.ideal_fat, c.ideal_snf);
    send_response("rate_chart_config", STATUS_OK, NULL);
}

/* {"command":"clear_rate_config"} - erase the stored rate chart so pricing falls
 * back to the analyser's own rate, or N/A. Calibration/unit/reject are kept. */
static void handle_clear_rate(cJSON *root)
{
    (void)root;
    memset(&s_chart, 0, sizeof(s_chart));   /* .valid = false */
    save_chart();                            /* persist the cleared chart */
    ESP_LOGI(TAG, "Rate chart cleared (pricing now falls back to analyser rate / N/A)");
    send_response("clear_rate_config", STATUS_OK, NULL);
}

static void handle_get_rate(cJSON *root)
{
    (void)root;
    if (!s_chart.valid) {
        /* No chart yet, but still report the calibration/unit so they can be
         * read and verified before a chart is sent. */
        char nc[160];
        snprintf(nc, sizeof(nc),
                 "{\"valid\":false,\"calibration\":%.3f,\"unit\":\"%s\",\"density\":%.3f,"
                 "\"rejectFatBelow\":%.2f,\"rejectSnfBelow\":%.2f}",
                 pricing_calibration(), s_unit_kg ? "kg" : "ltr", s_density,
                 s_fat_threshold, s_snf_threshold);
        send_response("get_rate_config", STATUS_OK, nc);
        return;
    }
    char data[512];
    snprintf(data, sizeof(data),
        "{\"valid\":true,\"milkPriceId\":%d,\"milkPriceGuid\":\"%s\",\"createdTimeStamp\":\"%s\","
        "\"baseRate\":%.2f,\"idealFat\":%.2f,\"idealSNF\":%.2f,"
        "\"fatExceedRate\":%.2f,\"fatDecreaseRate\":%.2f,"
        "\"snfExceedRate\":%.2f,\"snfDecreaseRate\":%.2f,"
        "\"fatConditionalRate\":%.2f,\"snfConditionalRate\":%.2f,\"calibration\":%.3f,"
        "\"unit\":\"%s\",\"density\":%.3f,"
        "\"rejectFatBelow\":%.2f,\"rejectSnfBelow\":%.2f}",
        s_chart.price_id, s_chart.guid, s_chart.ts,
        s_chart.base_rate, s_chart.ideal_fat, s_chart.ideal_snf,
        s_chart.fat_exceed, s_chart.fat_decrease,
        s_chart.snf_exceed, s_chart.snf_decrease,
        s_chart.fat_conditional, s_chart.snf_conditional, pricing_calibration(),
        s_unit_kg ? "kg" : "ltr", s_density,
        s_fat_threshold, s_snf_threshold);
    send_response("get_rate_config", STATUS_OK, data);
}

/* {"command":"set_wm_calibration","factor":1.03,"unit":"ltr","density":1.03}
 * All three fields are optional - any omitted field keeps its current value.
 *   factor  : WM scale calibration (true weight = raw / factor)
 *   unit    : "ltr" (default) or "kg" - how Qty prints on the receipt
 *   density : kg per litre for the kg<->litre conversion (app sends real value;
 *             default 1.0 means no conversion). */
static void handle_set_cal(cJSON *root)
{
    float f = jnum(root, "factor", s_cal_factor);   /* keep current if omitted */
    if (f <= 0.0f) f = 1.0f;                         /* 0 / negative -> 1.0 guard */
    s_cal_factor = f;

    cJSON *ju = cJSON_GetObjectItem(root, "unit");
    if (cJSON_IsString(ju) && ju->valuestring) {
        s_unit_kg = (strcasecmp(ju->valuestring, "kg") == 0);
    }
    float d = jnum(root, "density", s_density);      /* keep current if omitted */
    if (d > 0.0f) s_density = d;

    save_cal();
    ESP_LOGI(TAG, "WM calibration set: factor=%.3f unit=%s density=%.3f",
             s_cal_factor, s_unit_kg ? "kg" : "ltr", s_density);
    char data[80];
    snprintf(data, sizeof(data), "{\"factor\":%.3f,\"unit\":\"%s\",\"density\":%.3f}",
             s_cal_factor, s_unit_kg ? "kg" : "ltr", s_density);
    send_response("set_wm_calibration", STATUS_OK, data);
}

/* {"command":"set_reject_threshold","fat":3.0,"snf":6.0} - reject when BOTH below. */
static void handle_set_threshold(cJSON *root)
{
    s_fat_threshold = jnum(root, "fat", s_fat_threshold);
    s_snf_threshold = jnum(root, "snf", s_snf_threshold);
    save_threshold();
    ESP_LOGI(TAG, "Reject threshold set: fat<%.2f & snf<%.2f", s_fat_threshold, s_snf_threshold);
    char data[48];
    snprintf(data, sizeof(data), "{\"fat\":%.2f,\"snf\":%.2f}", s_fat_threshold, s_snf_threshold);
    send_response("set_reject_threshold", STATUS_OK, data);
}

/* {"command":"set_local_config","dairy_name":"NITARA DEMO","role":"vlc"} */
static void handle_set_local_config(cJSON *root)
{
    cJSON *jd = cJSON_GetObjectItem(root, "dairy_name");
    if (cJSON_IsString(jd) && jd->valuestring[0]) {
        snprintf(s_dairy_name, sizeof(s_dairy_name), "%s", jd->valuestring);
    }
    cJSON *jc = cJSON_GetObjectItem(root, "center_name");
    if (cJSON_IsString(jc)) {
        snprintf(s_center_name, sizeof(s_center_name), "%s", jc->valuestring);
    }
    cJSON *jr = cJSON_GetObjectItem(root, "role");
    if (cJSON_IsString(jr)) {
        s_role = (strcasecmp(jr->valuestring, "mcc") == 0) ? 1 : 0;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, KEY_DAIRY, s_dairy_name);
        nvs_set_str(h, KEY_CENTER, s_center_name);
        nvs_set_i32(h, KEY_ROLE, s_role);
        nvs_commit(h);
        nvs_close(h);
    }
    ESP_LOGI(TAG, "Local config set: dairy='%s' center='%s' role=%s",
             s_dairy_name, s_center_name, s_role ? "MCC" : "VLC");
    char data[160];
    snprintf(data, sizeof(data), "{\"dairy_name\":\"%s\",\"center_name\":\"%s\",\"role\":\"%s\"}",
             s_dairy_name, s_center_name, s_role ? "mcc" : "vlc");
    send_response("set_local_config", STATUS_OK, data);
}

void pricing_register_cmds(void)
{
    cmd_parser_register("rate_chart_config",    handle_rate_chart);
    cmd_parser_register("clear_rate_config",    handle_clear_rate);
    cmd_parser_register("get_rate_config",      handle_get_rate);
    cmd_parser_register("set_wm_calibration",   handle_set_cal);
    cmd_parser_register("set_reject_threshold", handle_set_threshold);
    cmd_parser_register("set_local_config",     handle_set_local_config);
}
