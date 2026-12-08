/*
 * receipt.c - Standalone offline receipt (Part 2, Step D).
 * Matches the standard server/app "Milk Collection Receipt" layout (spec §8).
 */
#include "receipt.h"
#include "pricing.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "printer_uart.h"
#include "common.h"            /* timing_get_ms(TIMING_T0..T5) for the bottom line */

static const char *TAG = "receipt";

/* Printer width in characters. Font B (small, like the app) fits ~42 chars on
 * a 58 mm head; Font A fit 32. Tune after a test print if the head differs. */
#define RW 42

/* Centre `s` within RW columns. */
static void centre(char *dst, size_t sz, const char *s)
{
    int len = (int)strlen(s);
    int pad = (RW - len) / 2;
    if (pad < 0) pad = 0;
    snprintf(dst, sz, "%*s%s", pad, "", s);
}

/* Two-column row: `left` at col 0, `right` flush to column RW. */
static void row2(char *dst, size_t sz, const char *left, const char *right)
{
    int ll = (int)strlen(left), rl = (int)strlen(right);
    int gap = RW - ll - rl;
    if (gap < 1) gap = 1;
    snprintf(dst, sz, "%s%*s%s", left, gap, "", right);
}

/* Last 4 characters of a code (per spec §9b-3), or the whole string if shorter. */
static const char *last4(const char *s)
{
    int n = (int)strlen(s);
    return (n > 4) ? s + (n - 4) : s;
}

void receipt_print(const ma_reading_t *r, float qty, float rate, float amount,
                   bool reject, bool priced)
{
    /* A REJECTED reading (bad milk - FAT and SNF both below threshold) is still
     * PRINTED, marked "*** REJECTED ***" with a 0 amount: a printed slip proves
     * the connector + printer are alive (so a reject is not mistaken for a dead
     * box), and the operator sees the FAT/SNF that caused it. No payment. */

    /* STATIC, not on the stack: ~900 bytes of locals deep in the MA task's call
     * chain overflowed its stack and reset the board. receipt_print runs one at
     * a time (single MA task + printer mutex), so static buffers are safe. */
    static char buf[768];
    static char line[64], lft[40], rgt[40];
    int n = 0;
    #define OUT(...) do { n += snprintf(buf + n, sizeof(buf) - n, __VA_ARGS__); } while (0)

    /* ---- centered header (no leading feed: the previous receipt's trailing
     * lines already separate them, so content starts at the top) ---- */
    centre(line, sizeof(line), pricing_dairy_name());           OUT("%s\n", line);
    OUT("\n");
    centre(line, sizeof(line), "Milk Collection Receipt");      OUT("%s\n", line);
    if (pricing_center_name()[0]) {
        centre(line, sizeof(line), pricing_center_name());      OUT("%s\n", line);
        snprintf(lft, sizeof(lft), "%s %s", pricing_center_name(), pricing_role() ? "MCC" : "VLC");
        centre(line, sizeof(line), lft);                        OUT("%s\n", line);
    }
    OUT("\n");

    /* ---- Date / Time (two-col) ---- */
    snprintf(lft, sizeof(lft), "Date: %s", r->has_date ? r->date : "----");
    snprintf(rgt, sizeof(rgt), "Time: %s", r->has_time ? r->time : "----");
    row2(line, sizeof(line), lft, rgt);                         OUT("%s\n", line);

    /* ---- codes ---- */
    if (r->has_mcc)  OUT("MCC Code: %s\n", r->mcc);
    if (r->has_vlcc) OUT("VLC Code: %s\n", last4(r->vlcc));
    OUT("Farmer Code: %s\n", r->has_code ? r->farmer_code : "General");

    /* ---- Milk Type / Qty ---- */
    snprintf(lft, sizeof(lft), "Milk Type: %s", r->has_milk ? ma_milk_str(r->milk) : "-");
    /* VLC prints "Qty:", MCC prints "Quantity:" - match the app receipt. */
    snprintf(rgt, sizeof(rgt), "%s: %.2f%s", pricing_role() ? "Quantity" : "Qty",
             qty, pricing_qty_unit_label());
    row2(line, sizeof(line), lft, rgt);                         OUT("%s\n", line);

    /* ---- FAT / SNF ---- */
    snprintf(lft, sizeof(lft), "FAT: %.2f%%", r->fat);
    snprintf(rgt, sizeof(rgt), "SNF: %.2f%%", r->snf);
    row2(line, sizeof(line), lft, rgt);                         OUT("%s\n", line);

    /* ---- Extra parameters: ONLY for analysers that report them (FatoCare
     * 3006: Water/Protein/Temp). Gated on these extras so labeled slips (1004
     * etc.) keep their original receipt unchanged - CLR alone does NOT add a
     * row here. ---- */
    if (r->has_water || r->has_protein || r->has_temp) {
        /* CLR / Water */
        if (r->has_clr) snprintf(lft, sizeof(lft), "CLR: %.2f", r->clr);
        else            snprintf(lft, sizeof(lft), "CLR: -");
        if (r->has_water) snprintf(rgt, sizeof(rgt), "Water: %.2f%%", r->water);
        else              snprintf(rgt, sizeof(rgt), "Water: -");
        row2(line, sizeof(line), lft, rgt);                     OUT("%s\n", line);
        /* Protein / Temp */
        if (r->has_protein) snprintf(lft, sizeof(lft), "Protein: %.2f%%", r->protein);
        else                snprintf(lft, sizeof(lft), "Protein: -");
        if (r->has_temp) snprintf(rgt, sizeof(rgt), "Temp: %.2f", r->temp);
        else             snprintf(rgt, sizeof(rgt), "Temp: -");
        row2(line, sizeof(line), lft, rgt);                     OUT("%s\n", line);
    }

    /* ---- Rate / Amount (box-computed), or REJECTED marker ----
     * 2 decimals + "Rs", like the app's own receipt ("Rate Rs: 53.58",
     * "Amt Rs: 1024.99"). Amount = Rate x Qty exactly as printed. */
    if (reject) {
        centre(line, sizeof(line), "*** REJECTED ***");         OUT("%s\n", line);
        centre(line, sizeof(line), "Amount: 0.00Rs");         OUT("%s\n", line);
    } else if (priced) {
        /* Both 2 decimals (rupees and paise), like the app receipt. */
        snprintf(lft, sizeof(lft), "Rate: %.2fRs", rate);
        snprintf(rgt, sizeof(rgt), "Amount: %.2fRs", amount);
        row2(line, sizeof(line), lft, rgt);                     OUT("%s\n", line);
    } else {
        /* No rate source (no chart, no analyser rate) -> N/A, N/A. */
        snprintf(lft, sizeof(lft), "Rate: N/A");
        snprintf(rgt, sizeof(rgt), "Amount: N/A");
        row2(line, sizeof(line), lft, rgt);                     OUT("%s\n", line);
    }

    /* ---- Shift / SS Counter ---- */
    char shbuf[4] = {'-', 0, 0, 0};
    if (r->has_shift) { shbuf[0] = r->shift; shbuf[1] = 0; }
    snprintf(lft, sizeof(lft), "Shift: %s", shbuf);
    if (r->has_ss) snprintf(rgt, sizeof(rgt), "SS Counter: %d", r->sscounter);
    else           snprintf(rgt, sizeof(rgt), "SS Counter: -");
    row2(line, sizeof(line), lft, rgt);                         OUT("%s\n", line);

    OUT("\n");
    centre(line, sizeof(line), "Powered by Nitara");            OUT("%s\n", line);
    OUT("\n");

    /* ---- server-side fields: come from the server; N/A offline (aligned colons) ---- */
    OUT("%-14s: N/A\n", "Rate Code");
    OUT("%-14s: N/A\n", "Effective From");

    /* ---- bottom timing line T0*T1*T2*T3*T4*T5 - only on the FIRST print after
     * boot (diagnostic); later receipts omit it. T3/T4/T5 read 0 offline. ---- */
    static bool s_first_print = true;
    if (s_first_print) {
        s_first_print = false;
        long ts[6];
        ts[0] = timing_get_ms(TIMING_T0_MA_FIRST);  ts[1] = timing_get_ms(TIMING_T1_MA_DONE);
        ts[2] = timing_get_ms(TIMING_T2_APP_SENT);  ts[3] = timing_get_ms(TIMING_T3_CMD_RX);
        ts[4] = timing_get_ms(TIMING_T4_PRINT_FIRST); ts[5] = timing_get_ms(TIMING_T5_PRINT_DONE);
        for (int i = 0; i < 6; i++) if (ts[i] < 0) ts[i] = 0;
        OUT("\n%ld*%ld*%ld*%ld*%ld*%ld\n", ts[0], ts[1], ts[2], ts[3], ts[4], ts[5]);
    }

    /* ---- trailing feed so the receipt can be torn off cleanly ---- */
    OUT("\n\n\n");

    #undef OUT

    /* Select Font B (small) first - this is the dense font the app prints with,
     * so our slip matches it. The RW=42 layout above is sized for Font B. */
    printer_set_font_b();
    printer_print_raw(buf);
    /* Also dump the exact slip text to the log, so it can be verified without a
     * physical printer attached. */
    ESP_LOGI(TAG, "Receipt PRINTED (%d bytes): code=%s qty=%.2f rate=%.2f amount=%.2f",
             n, r->has_code ? r->farmer_code : "General", qty, rate, amount);
    ESP_LOGI(TAG, "---- RECEIPT (what the printer prints) ----\n%s"
                  "-------------------------------------------", buf);
}
