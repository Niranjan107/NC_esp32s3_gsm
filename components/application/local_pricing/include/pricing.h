/*
 * pricing.h - Layer-B local pricing (standalone, model-independent).
 *
 * Holds the rate chart (sent by the app via `rate_chart_config`) + the WM
 * calibration factor in NVS, and computes Rate + Amount from an extracted
 * FAT/SNF/Quantity. Part 2, Steps A (storage) + B (pricing) + C (calibration).
 *
 * See docs/superpowers/specs/standalone-local-pricing.md §7.
 */
#ifndef PRICING_H
#define PRICING_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One rate chart (per user). SEPARATE fat/snf rates (app-team format). */
typedef struct {
    bool  valid;                 /* a chart has been stored */
    int   price_id;              /* milkPriceId */
    char  guid[48];              /* milkPriceGuid */
    char  ts[32];                /* createdTimeStamp (change detection) */
    float base_rate;             /* baseRate */
    float ideal_fat;             /* idealFat */
    float ideal_snf;             /* idealSNF */
    float fat_exceed;            /* fatExceedRate */
    float fat_decrease;          /* fatDecreaseRate */
    float snf_exceed;            /* snfExceedRate */
    float snf_decrease;          /* snfDecreaseRate */
    float fat_conditional;       /* fatConditionalRate */
    float snf_conditional;       /* snfConditionalRate */
} rate_chart_t;

/* Load rate chart + calibration + threshold from NVS. Call once at boot. */
void pricing_init(void);

/* Register rate_chart_config / get_rate_config / set_wm_calibration commands.
 * Call once after the command parser is up. */
void pricing_register_cmds(void);

/* True when a rate chart has been stored (local pricing possible). */
bool pricing_has_chart(void);

/* Current WM calibration factor (default 1.0; a stored 0.0 reads back as 1.0). */
float pricing_calibration(void);

/* Correct a raw WM weight into the true quantity: raw / factor. */
float pricing_apply_calibration(float raw_qty);

/* ---- Quantity unit (litre vs kg) -------------------------------------------
 * The weighing machine reports kg. Some sites want the receipt in litres
 * instead. The display unit and the kg<->litre conversion are set together with
 * the calibration (set_wm_calibration: "unit" + "density"). density = kg per
 * litre (milk ~1.03); default 1.0 means litre and kg are 1:1, so the receipt is
 * unchanged until the app team sends the real conversion value. */
bool        pricing_unit_is_kg(void);        /* true = kg, false = litre (default) */
float       pricing_density(void);           /* kg per litre; default 1.0 (no conv) */
const char *pricing_qty_unit_label(void);    /* "Kg" or "L" for the receipt */
float       pricing_qty_to_display(float qty_kg);  /* kg -> user's display unit */

/* Compute Rate + Amount from fat/snf/qty with the stored chart (§7).
 * Returns false if no chart is stored. *reject_out = both below threshold. */
bool pricing_compute(float fat, float snf, float qty,
                     float *rate_out, float *amount_out, bool *reject_out);

/* Receipt-identity config (set via set_local_config; fallbacks for the receipt). */
const char *pricing_dairy_name(void);   /* default "Nitara" */
const char *pricing_center_name(void);  /* collection-centre name line ("" if unset) */
int         pricing_role(void);         /* 0 = VLC (farmer), 1 = MCC (VLC-facing) */

#ifdef __cplusplus
}
#endif
#endif /* PRICING_H */
