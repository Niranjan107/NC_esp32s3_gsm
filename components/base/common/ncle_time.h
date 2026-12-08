/**
 * @file ncle_time.h
 * @brief NTP (SNTP) wall-clock time for the connector.
 *
 * The board has no RTC. When a network link comes up we sync the clock from
 * SNTP; once synced it keeps running (from the CPU's internal timer) for the
 * rest of the power cycle, even if the link later drops. A power off/on loses
 * it until the next sync. NOTE: the internal timer can survive a chip reset
 * (re-flash) without power loss and hold a stale/UTC time - so "valid" is gated
 * on an SNTP sync actually completing THIS power cycle, not on the clock's year.
 * Used to stamp a reading's date/time when the analyser slip does not carry its
 * own (see the reading path + the offline receipt).
 */
#ifndef NCLE_TIME_H
#define NCLE_TIME_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Start SNTP sync. Call once a link has an IP (safe to call again - a second
 * call only re-applies the timezone). Sets the timezone to IST (UTC+5:30). */
void ncle_time_sync_start(void);

/* Set the clock manually from a date/time string the app pushed over BLE/MQTT
 * (the `set_rtc` command). Accepts "DD/MM/YY HH:MM" or "DD/MM/YY HH:MM:SS" in
 * IST. On success sets the system clock and marks the time valid (same gate as
 * NTP), so every later reading's NTP_DT fills from it - works offline when the
 * app is connected but WiFi is not. Returns false on a malformed string. */
bool ncle_time_set_manual(const char *datetime);

/* True only once the clock was actually set this power cycle - by SNTP
 * answering, or by set_rtc. A clock that merely survived a chip reset does
 * NOT count. */
bool ncle_time_is_valid(void);

/* Fill `date` as "DD/MM/YY" and `tm` as "HH:MM" from the current local (IST)
 * time. Returns true if the clock is valid; if it has never synced, returns
 * false and writes "" to both. date needs >= 9 bytes, tm >= 6. */
bool ncle_time_now(char *date, size_t date_sz, char *tm, size_t tm_sz);

#ifdef __cplusplus
}
#endif
#endif /* NCLE_TIME_H */
