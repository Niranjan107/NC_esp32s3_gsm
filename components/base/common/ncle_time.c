#include "ncle_time.h"

#include <stdlib.h>   /* setenv */
#include <time.h>     /* time, localtime_r, strftime, tzset, mktime */
#include <string.h>
#include <stdio.h>    /* sscanf */
#include <sys/time.h> /* settimeofday */

#include "esp_netif_sntp.h"
#include "esp_sntp.h"
#include "esp_log.h"

static const char *TAG = "ncle_time";
static bool s_started = false;
static volatile bool s_synced = false;   /* true only after SNTP actually answered THIS power cycle */

/* Called by SNTP each time the server answers and the clock is set. This is the
 * ONLY place that marks the time as real - so a clock that merely survived a
 * chip reset (no power loss) does NOT count until we re-sync. */
static void on_sntp_sync(struct timeval *tv)
{
    (void)tv;
    s_synced = true;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    ESP_LOGI(TAG, "SNTP synced: %02d/%02d/%02d %02d:%02d (IST)",
             t.tm_mday, t.tm_mon + 1, (t.tm_year + 1900) % 100, t.tm_hour, t.tm_min);
}

void ncle_time_sync_start(void)
{
    /* IST = UTC+5:30. POSIX TZ offsets are the time to ADD to local to get UTC,
     * so UTC+5:30 is written with a minus: "IST-5:30". */
    setenv("TZ", "IST-5:30", 1);
    tzset();

    if (s_started) {
        return;                      /* esp_netif_sntp_init is one-shot */
    }
    esp_sntp_config_t cfg = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    cfg.start = true;                /* begin polling immediately */
    cfg.server_from_dhcp = false;
    cfg.sync_cb = on_sntp_sync;      /* mark s_synced only when the server answers */
    esp_err_t err = esp_netif_sntp_init(&cfg);
    if (err == ESP_OK) {
        s_started = true;
        ESP_LOGI(TAG, "SNTP started (pool.ntp.org, TZ=IST) - clock will set once it answers");
    } else {
        ESP_LOGW(TAG, "SNTP init failed: %s", esp_err_to_name(err));
    }
}

bool ncle_time_set_manual(const char *datetime)
{
    if (!datetime) return false;

    /* Accept "DD/MM/YY HH:MM" or "DD/MM/YY HH:MM:SS" (IST, as the app shows it). */
    int dd = 0, mo = 0, yy = 0, hh = 0, mi = 0, ss = 0;
    int n = sscanf(datetime, "%d/%d/%d %d:%d:%d", &dd, &mo, &yy, &hh, &mi, &ss);
    if (n < 5) return false;
    if (dd < 1 || dd > 31 || mo < 1 || mo > 12 ||
        hh < 0 || hh > 23 || mi < 0 || mi > 59) {
        return false;
    }

    /* Apply IST so mktime() reads the fields as local IST and yields UTC epoch. */
    setenv("TZ", "IST-5:30", 1);
    tzset();

    struct tm t = {0};
    t.tm_mday  = dd;
    t.tm_mon   = mo - 1;
    t.tm_year  = (yy < 100) ? (yy + 100) : (yy - 1900);   /* 26 -> 2026 */
    t.tm_hour  = hh;
    t.tm_min   = mi;
    t.tm_sec   = (n >= 6) ? ss : 0;
    t.tm_isdst = 0;

    time_t epoch = mktime(&t);
    if (epoch <= 0) return false;

    struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
    settimeofday(&tv, NULL);
    s_synced = true;      /* same gate NTP uses - from here NTP_DT fills from this */
    ESP_LOGI(TAG, "Clock set from app: %02d/%02d/%02d %02d:%02d (IST)",
             dd, mo, yy % 100, hh, mi);
    return true;
}

bool ncle_time_is_valid(void)
{
    /* Real only when SNTP actually answered this power cycle. We deliberately do
     * NOT trust the clock's year: the ESP32 internal timer survives a chip reset
     * (re-flash) without power loss, so it can hold a stale/UTC time from before
     * - which must NOT be reported as a fresh NTP stamp. */
    return s_synced;
}

bool ncle_time_now(char *date, size_t date_sz, char *tm, size_t tm_sz)
{
    if (date && date_sz) date[0] = '\0';
    if (tm && tm_sz)     tm[0] = '\0';
    if (!ncle_time_is_valid()) {
        return false;
    }
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    if (date && date_sz) strftime(date, date_sz, "%d/%m/%y", &t);   /* DD/MM/YY */
    if (tm && tm_sz)     strftime(tm, tm_sz, "%H:%M", &t);          /* HH:MM    */
    return true;
}
