/*
 * receipt.h - Standalone offline receipt (Part 2, Step D).
 *
 * Formats the priced reading into a printer-width slip and sends it to the
 * printer UART. Reuses the analyser's own header fields (§4b precedence) and
 * fills fallbacks for encoded models. Rejected readings are flagged, NOT printed.
 * See docs/superpowers/specs/standalone-local-pricing.md §8.
 */
#ifndef RECEIPT_H
#define RECEIPT_H

#include <stdbool.h>
#include "ma_extract.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Build + print the offline receipt. `qty` is the final (calibrated) quantity,
 * `rate`/`amount` the locally computed price. If `reject` is true, nothing is
 * printed (the reading is still logged/stored elsewhere). */
/* `priced` false => no rate source (no chart, no analyser rate) => Rate/Amount
 * print as "N/A". `reject` overrides to the REJECTED marker. */
void receipt_print(const ma_reading_t *r, float qty, float rate, float amount,
                   bool reject, bool priced);

#ifdef __cplusplus
}
#endif
#endif /* RECEIPT_H */
