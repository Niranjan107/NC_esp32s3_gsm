/*
 * ma_extract.h - Standalone-mode Layer-A extraction.
 *
 * Pulls the milk parameters (FAT, SNF, CLR, quantity) and any header fields
 * (farmer code, MCC/VLCC, date/time, shift, SScounter, milk type) out of the
 * raw analyser message for every supported model, so the connector can price
 * and print on its own when neither the cloud (MQTT) nor the app (BLE) is
 * connected.
 *
 * This is PART 1 (extraction + logging). Pricing/printing is Part 2.
 *
 * Model families (see docs/superpowers/specs/standalone-local-pricing.md §4):
 *   A labeled receipt      1001-1004, 5001
 *   B dot-leader labeled   2001
 *   C direct value         2002
 *   D delimited / '#' sep  2003, 2004, 2005, 4003
 *   E paren digit-chunks   3001-3006   (4 digits each / 100; 3006 = FatoCare)
 *   F short / fixed-width  4001, 4002, 4750
 *   G binary               5002        (decoded upstream in ma_uart, not here)
 */
#ifndef MA_EXTRACT_H
#define MA_EXTRACT_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MILK_UNKNOWN = 0,
    MILK_COW,
    MILK_BUFFALO,
    MILK_MIX,
} milk_type_t;

/* One extracted reading. `has_*` says whether the analyser actually provided
 * the field - callers use that for the §4b precedence (reuse the analyser's
 * value, fall back only for what is missing). */
typedef struct {
    int   model;

    /* measured parameters */
    float fat;   bool has_fat;
    float snf;   bool has_snf;
    float clr;   bool has_clr;
    float qty;   bool has_qty;   /* from the receipt; else filled from WM later */
    float rate;  bool has_rate;  /* analyser's OWN printed rate (labeled models) */

    /* extra measured parameters some analysers report (e.g. FatoCare India
     * LactoSure Eco, model 3006): added-water %, protein %, sample temperature. */
    float water;   bool has_water;
    float protein; bool has_protein;
    float temp;    bool has_temp;

    /* header fields (labeled models carry these; encoded models do not) */
    char  farmer_code[16]; bool has_code;
    char  name[32];        bool has_name;
    char  mcc[20];         bool has_mcc;
    char  vlcc[20];        bool has_vlcc;
    char  date[16];        bool has_date;
    char  time[12];        bool has_time;
    char  shift;           bool has_shift;   /* 'M' / 'A' / 'E' */
    int   sscounter;       bool has_ss;
    milk_type_t milk;      bool has_milk;

    bool  standby;          /* 3005: this frame looked like an idle/standby frame */
} ma_reading_t;

/* Extract from the raw (already un-escaped) analyser payload for `model`.
 * Returns true if at least FAT was decoded. `out` is zeroed first. */
bool ma_extract(int model, const char *raw, ma_reading_t *out);

/* Infer milk type from FAT/SNF when the analyser did not say (§6). */
milk_type_t ma_infer_milk(float fat, float snf);

const char *ma_milk_str(milk_type_t m);

#ifdef __cplusplus
}
#endif
#endif /* MA_EXTRACT_H */
