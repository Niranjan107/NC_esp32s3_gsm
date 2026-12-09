/*
 * local_pricing.c - standalone local pricing & printing (PART 1: extract+log).
 * See local_pricing.h and docs/superpowers/specs/standalone-local-pricing.md.
 */
#include "local_pricing.h"
#include "ma_extract.h"
#include "pricing.h"
#include "receipt.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include <math.h>

#include "esp_log.h"
#include "cJSON.h"
#include "cmd_parser.h"   /* cmd_parser_register + send_response */
#include "common.h"       /* STATUS_OK / STATUS_ERR */

static const char *TAG = "local_price";

/* Parse the numeric value out of a merged WM string, honouring any prefix the
 * scale sends: "N0001.75=lt" -> 1.75, "+0008.50Kg" -> 8.50, "-0010.15Kg" ->
 * -10.15, "0033.45Kg" -> 33.45. Plain strtof() returns 0 for anything that does
 * not START with a digit/sign (e.g. the 'N' prefix), which silently zeroed the
 * quantity. Mirrors wm_to_val() in wm_capture.c. */
static float wm_merged_to_val(const char *s)
{
    const char *p = s;
    while (*p && (*p < '0' || *p > '9')) p++;      /* skip N / L / + / spaces */
    if (p > s && *(p - 1) == '-') p--;             /* keep a leading minus */
    return (*p) ? strtof(p, NULL) : 0.0f;
}

bool local_reading_process(const char *merged_json, int len, bool *printed_out)
{
    if (printed_out) *printed_out = false;
    if (!merged_json || len <= 0) return false;

    cJSON *root = cJSON_ParseWithLength(merged_json, len);
    if (!root) {
        ESP_LOGW(TAG, "offline reading: JSON parse failed");
        return false;
    }

    int model = 0;
    cJSON *jm = cJSON_GetObjectItem(root, "model");
    if (cJSON_IsNumber(jm)) model = jm->valueint;

    const char *raw_for_log = "(binary)";

    /* WM weight comes merged as a string ("" if none). */
    float wm = 0.0f;
    cJSON *jwm = cJSON_GetObjectItem(root, "wm");
    if (cJSON_IsString(jwm) && jwm->valuestring[0]) wm = wm_merged_to_val(jwm->valuestring);

    ma_reading_t r;
    bool ok = false;

    cJSON *jfat = cJSON_GetObjectItem(root, "fat");
    cJSON *jdata = cJSON_GetObjectItem(root, "data");

    if (cJSON_IsNumber(jfat)) {
        /* Binary models (5002) arrive already decoded as fields, not raw text. */
        memset(&r, 0, sizeof(r));
        r.model = model; r.shift = '-';
        r.fat = (float)jfat->valuedouble; r.has_fat = true;
        cJSON *j;
        if (cJSON_IsNumber(j = cJSON_GetObjectItem(root, "snf")))  { r.snf = (float)j->valuedouble; r.has_snf = true; }
        if (cJSON_IsNumber(j = cJSON_GetObjectItem(root, "qty")))  { r.qty = (float)j->valuedouble; r.has_qty = true; }
        if (cJSON_IsNumber(j = cJSON_GetObjectItem(root, "memid"))) {
            snprintf(r.farmer_code, sizeof(r.farmer_code), "%d", j->valueint);
            r.has_code = true;
        }
        ok = true;
    } else if (cJSON_IsString(jdata)) {
        /* cJSON has already un-escaped \n etc. back to a real receipt string. */
        raw_for_log = jdata->valuestring;
        ok = ma_extract(model, jdata->valuestring, &r);
    } else {
        ESP_LOGW(TAG, "offline reading model=%d: no data/fat field", model);
    }

    if (!ok) {
        /* Log the raw payload too, so a field fault is diagnosable from the
         * serial log: GARBAGE bytes here => wrong baud / corrupt line; whereas
         * NO "MA data received" line at all => analyser not sending. */
        ESP_LOGW(TAG, "offline reading model=%d: UNPARSEABLE (no FAT - wrong baud / "
                      "corrupt) raw=\"%.80s\"", model, raw_for_log);
        cJSON_Delete(root);
        return false;
    }

    /* §4b precedence - fall back only for what the analyser did not provide. */
    bool qty_from_wm = false;
    if (!r.has_qty && wm > 0.0f) { r.qty = wm; r.has_qty = true; qty_from_wm = true; } /* WM fills qty */

    /* Receipt date/time priority: the analyser's OWN (already extracted above)
     * wins; only if the slip had none do we fall back to the NTP clock (the
     * NTP_DT field, "DD/MM/YY HH:MM"); else it stays ----. NTP_DT is NTP-only, so
     * the MA's own date/time is never overwritten. */
    if (!r.has_date || !r.has_time) {
        cJSON *jdt = cJSON_GetObjectItem(root, "NTP_DT");
        if (cJSON_IsString(jdt) && jdt->valuestring[0]) {
            const char *s = jdt->valuestring;
            const char *sp = strchr(s, ' ');
            if (sp) {
                if (!r.has_date) {
                    size_t dl = (size_t)(sp - s);
                    if (dl < sizeof(r.date)) { memcpy(r.date, s, dl); r.date[dl] = '\0'; r.has_date = true; }
                }
                if (!r.has_time) { snprintf(r.time, sizeof(r.time), "%s", sp + 1); r.has_time = true; }
            }
        }
    }
    if (!r.has_milk && r.has_fat && r.has_snf) {                     /* §6 inference */
        r.milk = ma_infer_milk(r.fat, r.snf);
        r.has_milk = true;
    }

    /* Build a one-line copy of the raw payload (newlines -> ' | ') so the input
     * sits next to the extracted values and can be checked against the simulator. */
    char rawlog[160];
    {
        size_t j = 0;
        for (const char *p = raw_for_log; *p && j + 1 < sizeof(rawlog); p++) {
            char c = *p;
            if (c == '\n' || c == '\r') { if (j && rawlog[j-1] != '|') rawlog[j++] = '|'; }
            else rawlog[j++] = c;
        }
        rawlog[j] = '\0';
    }

    /* PART 1: log the RAW input and the extracted values on one line, so you can
     * confirm each simulator reading was parsed correctly. */
    ESP_LOGI(TAG, "RAW[%d]: %s", model, rawlog);
    ESP_LOGI(TAG,
        "LOCAL-EXTRACT model=%d FAT=%.2f SNF=%.2f CLR=%.2f WATER=%.2f PROT=%.2f TEMP=%.2f QTY=%.2f milk=%s "
        "code=%s name=%s mcc=%s vlcc=%s date=%s time=%s shift=%c ss=%d%s",
        r.model,
        r.has_fat ? r.fat : 0.0f,
        r.has_snf ? r.snf : 0.0f,
        r.has_clr ? r.clr : 0.0f,
        r.has_water   ? r.water   : 0.0f,
        r.has_protein ? r.protein : 0.0f,
        r.has_temp    ? r.temp    : 0.0f,
        r.has_qty ? r.qty : 0.0f,
        r.has_milk ? ma_milk_str(r.milk) : "-",
        r.has_code ? r.farmer_code : "General",
        r.has_name ? r.name : "-",
        r.has_mcc  ? r.mcc  : "-",
        r.has_vlcc ? r.vlcc : "-",
        r.has_date ? r.date : "----",
        r.has_time ? r.time : "----",
        r.has_shift ? r.shift : '-',
        r.has_ss ? r.sscounter : -1,
        r.standby ? " [STANDBY-FRAME]" : "");

    /* PART 2 (A+B+C) - exactly per the app-team spec:
     *   - the picked quantity is used AS-IS, in the selected unit.
     *   - a WM weight gets its calibration factor (raw / wm_factor); the
     *     analyser's own quantity gets NOTHING (no calibration).
     *   - density (milk_convertor) is NEVER applied to this quantity or the
     *     amount - it only fills the OTHER unit for the record. So it is not
     *     here at all.
     *   - Amount = rate * Qty (pricing_compute, below).
     */
    float qty_final = r.has_qty ? r.qty : 0.0f;
    if (qty_from_wm) {
        qty_final = pricing_apply_calibration(qty_final);  /* WM only: raw / wm_factor */
    }
    /* Round to what the slip prints (2 decimals) BEFORE pricing, like the app
     * (19.13 x 53.58 = 1024.99). Otherwise the slip says Qty 86.26 but the
     * amount was worked out on 86.258 and a farmer checking it is paise out. */
    qty_final = roundf(qty_final * 100.0f) / 100.0f;

    if (r.has_fat && r.has_snf) {
        /* Rate/Amount source priority (per the app-team scenario):
         *   1. user rate chart stored -> CALCULATE (chart formula)
         *   2. no chart, analyser slip has its OWN rate -> use the analyser rate
         *   3. neither -> N/A (no rate, no amount)
         * Amount is ALWAYS rate x our qty (the WM quantity), never the analyser's
         * own printed amount, because the quantity comes from the WM. */
        float rate = 0.0f, amount = 0.0f; bool reject = false; bool priced = false;
        const char *src = "N/A";
        if (pricing_compute(r.fat, r.snf, qty_final, &rate, &amount, &reject)) {
            priced = true; src = "chart";                 /* 1. user chart calculates */
        } else if (r.has_rate) {
            rate = r.rate; amount = rate * qty_final;      /* 2. analyser rate x our qty */
            priced = true; src = "analyser";
        }                                                  /* 3. else -> N/A */
        if (priced) {
            /* Rate as printed (2 decimals), then Amount = printed Rate x printed
             * Qty, rounded to paise - so the slip always adds up. */
            rate   = roundf(rate * 100.0f) / 100.0f;
            amount = roundf(rate * qty_final * 100.0f) / 100.0f;
        }
        ESP_LOGI(TAG,
            "LOCAL-PRICE model=%d FAT=%.2f SNF=%.2f qty=%.2f%s src=%s RATE=%.2f AMOUNT=%.2f%s",
            r.model, r.fat, r.snf, qty_final, qty_from_wm ? "(cal)" : "",
            src, rate, amount, reject ? "  [REJECT - below threshold]" : "");
        /* ALWAYS print now - chart, analyser, or N/A all produce a slip. */
        receipt_print(&r, qty_final, rate, amount, reject, priced);
        if (printed_out) *printed_out = true;      /* a slip went to the printer */
    } else {
        /* FAT-only meters (2002/4001/4002) still can't be priced - no SNF - and
         * do not print (kept per the earlier decision; reading is still buffered). */
        ESP_LOGI(TAG, "LOCAL-PRICE model=%d: NOT PRICED - %s (pricing needs FAT + SNF)",
                 r.model, !r.has_snf ? "model sends no SNF (FAT-only)" : "no FAT");
    }

    cJSON_Delete(root);
    return true;   /* a usable measurement was extracted (FAT present) */
}

/* ======================================================================
 * Self-test: run known-good sample strings (from the user-confirmed Excel
 * + the wiki) through ma_extract and report PASS/FAIL. Lets us verify every
 * parser without an analyser or simulator. Triggered by {"command":"local_test"}.
 * ====================================================================== */
typedef struct {
    int         model;
    const char *raw;
    float       fat;   /* expected; <0 = don't check */
    float       snf;
    float       clr;
    const char *code;  /* expected farmer code; NULL = don't check */
} selftest_case_t;

static const selftest_case_t SELFTESTS[] = {
    /* A - labeled receipt (1001/1002/1003 share a format) */
    { 1001, "Provisional Acknowldgement Slip\nDIARY CRAFT PVT LTD\nPEERNAGAR\n"
            "MCC Code: MCC_001\nVLCC Code: 00000215\nDate: 05/12/23 Time: 07:01\n"
            "Code: 0011 10002150011\nName:\nMilk Type: Mix Quantity: 7.86\n"
            "FAT: 6.36% SNF: 8.4%\nRate (Rs.): 47.41\nAmount: 372.64\nCLR: 27.7\n"
            "Shift: M SSCounter: 3", 6.36f, 8.40f, 27.70f, "0011" },
    { 1004, "Provisional Acknowldgement Slip\nBenny Impex Private Limited\nNew Delhi\n"
            "Date: 27/11/24 Time: 14:40\nCode: 0011\nMilk Type: Mix Quantity: 7.86\n"
            "FAT: 4.6 SNF: 7.1%\nRate(Rs.): 1.00 Amount: 1.00", 4.60f, 7.10f, -1.0f, "0011" },
    { 5001, "FIRM : KHATAL\n1000209\nNAYA GAUN\n--------------\n05/03/26(E) 14:47 !\n"
            "CODE: 23 22 -MIX\nNAME:\nQTY : 1.78 Lit.\nFAT : 6.5  %\nSNF : 9.0  %\n"
            "RATE Rs. 57.41\nAMOUNT Rs. 102.19\nTHANK YOU", 6.50f, 9.00f, -1.0f, "2322" },
    /* B - dot-leader */
    { 2001, "Milk Analyzer\nSN: 38344 Mode: 2\nTemp. 31.4 C\nFat 6.6%\nSNF 8.9%\n"
            "Density 29.9\nProtein 3.3%", 6.60f, 8.90f, -1.0f, NULL },
    { 2006, "Fat........... 5.4%\nSNF........... 7.8%\nDensity........26.8\n"
            "Protein........ 3.0%\nFr. point.. -0.534 C", 5.40f, 7.80f, -1.0f, NULL },
    /* C - direct */
    { 2002, "6.35", 6.35f, -1.0f, -1.0f, NULL },
    /* D - delimited / # */
    { 2003, "LE3.33|A|CH1|F07.20|S08.40|C26.00|P03.10|L04.60|s00.70|W00.00|T27.87",
            7.20f, 8.40f, 26.00f, NULL },
    { 2004, "#06.40 08.20 26.00 03.69 00.62 03.89 29.08 00.00 -0.520 2 23098128 00.00 620.0",
            6.40f, 8.20f, 26.00f, NULL },
    { 2005, "#13.10 05.30", 13.10f, 5.30f, -1.0f, NULL },
    { 4003, "#02.10 08.40 30.41 03.00 04.60 00.60 30.66 01.01 00.00 0 0000 00.00 000.0",
            2.10f, 8.40f, 30.41f, NULL },
    /* E - paren digit-chunks /100 */
    { 3001, "(063004401090154056300300019000400227M)", 6.30f, 4.40f, 10.90f, NULL },
    { 3002, "(0041017800008503000000008722)", 0.41f, 1.78f, -1.0f, NULL },
    { 3003, "(04880762249419130000000000000)", 4.88f, 7.62f, -1.0f, NULL },
    { 3004, "(07620883274800000000000000000)", 7.62f, 8.83f, -1.0f, NULL },
    { 3005, "(04300770251008000423028205215)", 4.30f, 7.70f, 25.10f, NULL },
    /* F - short / fixed-width */
    { 4001, "%0480", 4.80f, -1.0f, -1.0f, NULL },
    { 4002, "%0480", 4.80f, -1.0f, -1.0f, NULL },
    { 4750, "A000555.5503.2008.5031.511750.38", 3.20f, 8.50f, -1.0f, "0005" },
};

static bool near_eq(float a, float b) { return fabsf(a - b) < 0.015f; }

int local_selftest_run(void)
{
    int n = sizeof(SELFTESTS) / sizeof(SELFTESTS[0]);
    int fails = 0;
    ESP_LOGI(TAG, "==== EXTRACTOR SELF-TEST (%d models) ====", n);
    for (int i = 0; i < n; i++) {
        const selftest_case_t *t = &SELFTESTS[i];
        ma_reading_t r;
        bool ok = ma_extract(t->model, t->raw, &r);

        bool pass = ok;
        char why[96]; why[0] = '\0';
        if (!ok) { snprintf(why, sizeof(why), "extract-returned-false"); }
        if (ok && t->fat >= 0 && !(r.has_fat && near_eq(r.fat, t->fat)))
            { pass = false; snprintf(why, sizeof(why), "FAT %.2f!=%.2f", r.fat, t->fat); }
        if (ok && t->snf >= 0 && !(r.has_snf && near_eq(r.snf, t->snf)))
            { pass = false; snprintf(why, sizeof(why), "SNF %.2f!=%.2f", r.snf, t->snf); }
        if (ok && t->clr >= 0 && !(r.has_clr && near_eq(r.clr, t->clr)))
            { pass = false; snprintf(why, sizeof(why), "CLR %.2f!=%.2f", r.clr, t->clr); }
        if (ok && t->code && !(r.has_code && strcmp(r.farmer_code, t->code) == 0))
            { pass = false; snprintf(why, sizeof(why), "code %s!=%s", r.farmer_code, t->code); }

        if (pass) {
            ESP_LOGI(TAG, "  %-4d PASS  FAT=%.2f SNF=%.2f CLR=%.2f%s%s",
                     t->model, r.has_fat ? r.fat : 0, r.has_snf ? r.snf : 0,
                     r.has_clr ? r.clr : 0,
                     r.has_code ? " code=" : "", r.has_code ? r.farmer_code : "");
        } else {
            fails++;
            ESP_LOGE(TAG, "  %-4d FAIL  (%s)", t->model, why);
        }
    }
    ESP_LOGI(TAG, "==== SELF-TEST: %d/%d PASS (5002 binary tested live) ====", n - fails, n);
    return fails;
}

static void handle_local_test(cJSON *root)
{
    (void)root;
    int fails = local_selftest_run();
    int total = sizeof(SELFTESTS) / sizeof(SELFTESTS[0]);
    char data[64];
    snprintf(data, sizeof(data), "{\"pass\":%d,\"fail\":%d,\"total\":%d}",
             total - fails, fails, total);
    send_response("local_test", fails ? STATUS_ERR : STATUS_OK, data);
}

void local_pricing_register_cmds(void)
{
    cmd_parser_register("local_test", handle_local_test);
}
