/*
 * local_pricing.h - Standalone local pricing & printing entry point.
 *
 * Called from the reading path (mqtt_svc_publish_data) ONLY when the connector
 * is offline (no broker AND no app). PART 1 extracts the parameters from the
 * merged MA+WM reading and logs them for testing. PART 2 will add pricing and
 * printing. See docs/superpowers/specs/standalone-local-pricing.md.
 */
#ifndef LOCAL_PRICING_H
#define LOCAL_PRICING_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Process one merged MA reading (the cloud-format JSON produced after the WM
 * merge: {"device":"ma","wm":"..","data":".." | fat/snf/.., "model":N,..}).
 * Extracts the parameters, logs them, then prices + prints the receipt.
 *
 * Returns true if the reading was parsed into a usable measurement (at least
 * FAT was found), false if the payload was unparseable - corrupt bytes, a wrong
 * baud rate, or an unsupported model. The caller uses this to avoid buffering
 * garbage to flash while offline.
 *
 * *printed_out (may be NULL) is set true only if a slip was actually sent to
 * the printer - false for FAT-only meters, which cannot be priced and do not
 * print. The caller stamps it into the record as "printed". */
bool local_reading_process(const char *merged_json, int len, bool *printed_out);

/* Register the "local_test" command (extractor self-test). Call once after the
 * command parser is up. */
void local_pricing_register_cmds(void);

/* Run the extractor self-test against built-in known-good samples.
 * Returns the number of failures (0 = all pass). Logs each case. */
int local_selftest_run(void);

#ifdef __cplusplus
}
#endif
#endif /* LOCAL_PRICING_H */
