# Command Reference

Every command the firmware accepts, as of 2.1.0.1003. Verified against the
dispatch chain in `cmd_parser.c` and the component registrations in
`wifi_sta.c`, `local_pricing.c`, `pricing.c` and `main.c` (`set_rtc`) — 42 commands, nothing omitted.

> **New to this device? Read [The mode — `set_mode`](#the-mode--set_mode) first.**
> It is the one setting that decides which radio runs and where readings go.

**Format:** `{"command":"name", ...}#` — the `#` terminates it. Over USB, `\r`
or `\n` also works.

**Reply:** `{"response_message":"<name>","status_code":<n>,"data":<json>}`
where `status_code` is `0` for success and `-1` for failure. Some commands
reply without `data`; two (`diag`, `self_diagnosis`) emit a raw JSON object
instead of a wrapped response.

**Transports:** BLE, USB console, and MQTT (`clv4/<id>/cmd`). Six commands are
refused over MQTT — marked below.

---

## Connecting over BLE (for the app)

| | |
|---|---|
| Device name | `NitaraCLE5G` |
| Service | Nordic UART (NUS) `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` |
| Write (app → device) | `6E400002-...` |
| Notify (device → app) | `6E400003-...` |
| MTU | 500 — one message up to **497 bytes** |

The name is in the advertising packet and the service UUID is in the **scan
response** — scan with active scanning (the Android default) to filter by UUID.

**Connect sequence — wait for `nclite_connected` before sending commands:**

1. Connect, then request MTU 500.
2. Enable notifications (write `0x0001` to the notify characteristic's CCCD).
3. The device answers `{"response_message":"nclite_connected","status_code":0}`.
   **Only now is it ready** — anything sent before this has nowhere to reply to.
4. Send commands, e.g. `{"command":"diag"}#`.

The device sends `nclite_connected` as soon as notifications are on — there is
no fixed delay after connecting (an old 500 ms pause caused Android
**GATT 133** connect failures and was removed).

**The scanner shows N/A instead of a dBm value** when a phone is already
connected — only one phone can be connected at a time. Close the other app.

A reply longer than 497 bytes is not sent; the log shows
`Message too long for BLE (N > 497 bytes) - not sent`. No current command
produces one (`diag` is at most ~445 bytes).

---

## The mode — `set_mode`

**One command decides everything about delivery:** which radio runs, whether the
server is used, whether readings are stored, and what the phone receives.

| Command | Syntax | MQTT |
|---|---|---|
| Change mode | `{"command":"set_mode","mode":"gsm"}#` | **refused** |
| Read mode | `{"command":"get_mode"}#` | ok |

### The three modes

| | `gsm` *(default)* | `wifi` | `clv4` |
|---|---|---|---|
| **GSM radio** | on | off | off |
| **WiFi radio** | off | on | off |
| **Server (MQTT)** | on | on | **off** |
| **Flash storage** | on | on | **off** — stored readings are deleted |
| **Readings go to** | server; the phone only while the server is down | server; the phone only while the server is down | **the phone only** |
| **Phone format** | `mqtt` (merged) | `mqtt` (merged) | `raw` (can be changed to `mqtt`) |
| **LED** | solid ON when connected, fault code if not | solid ON when connected, fault code if not | heartbeat |
| **Use it for** | a normal site with a SIM | a site whose SIM failed but has a router | a site with no internet at all |

**Not changed by any mode:** MA, WM and printer settings, the WiFi name and
password, the APN, the device name.

### Sending `set_mode`

The reply comes **first**. Then, if the radio has to change, the device switches
it in the background — **up to 30 seconds**. The app should show "Switching…"
and check with `get_mode`.

| Send | Reply |
|---|---|
| `{"command":"set_mode","mode":"wifi"}#` | `{"response_message":"set_mode_success","status_code":0,"data":{"mode":"wifi","format":"mqtt","ble_data":"auto","store_forward":"app","cloud":"on","cleared":0,"state":"switching","wifi":"saved"}}` |
| the mode it is already in | the same, with `"state":"done"` — nothing restarts |
| `{"command":"set_mode","mode":"clv4"}#` | `{"mode":"clv4","format":"raw","ble_data":"always","store_forward":"off","cloud":"off","cleared":3,"state":"switching"}` — `cleared` = stored readings deleted |

**The `"wifi"` field** (only in the reply to `set_mode wifi`):

| Value | Meaning | What the app should do |
|---|---|---|
| `"saved"` | a WiFi name and password are already stored | nothing — the device joins that WiFi by itself |
| `"not_saved"` | no WiFi stored yet. The device still switches to WiFi (GSM off) and waits | **show the WiFi name / password screen**, then send `wifi_config` |

### App flow for the GSM / WiFi toggle

1. User moves the toggle to **WiFi** → app sends `{"command":"set_mode","mode":"wifi"}#`
2. Reply `"wifi":"not_saved"` → app shows the WiFi screen.
   Reply `"wifi":"saved"` → skip to step 4.
3. User enters the details → app sends `{"command":"wifi_config","ssid":"Site Router","password":"secret"}#`.
   WiFi is now running, so the device tests them at once: reply `{"state":"connecting"}`.
4. Result arrives by itself: `{"response_message":"wifi_connected",...}` (joined) or
   `{"response_message":"wifi_failed",...}` (wrong password or no router — ask again).
   Confirm with `wifi_status` → `"cloud":true` means readings reach the server.
5. Toggle back to **GSM** at any time → `{"command":"set_mode","mode":"gsm"}#`.

While WiFi has no details yet, readings are **saved to flash** (or sent to the
phone) and go to the server once WiFi connects. The LED shows **1 blink** (no
WiFi saved).

**Refusals** (`"response_message":"set_mode","status_code":-1`) — **nothing changes**:

| `data` | Meaning | What the app should do |
|---|---|---|
| `"busy - a mode switch is still running"` | a switch, or the start-up modem check in `clv4`, is still going | wait a few seconds and send again |
| `"invalid mode"` | the value is not `gsm`, `wifi` or `clv4` | fix the value |
| `"missing mode"` | no `mode` field | fix the command |
| `"mode not available in this build"` | `wifi` on a GSM-only firmware | — |

### Reading the mode — `get_mode`

```json
{"response_message":"get_mode","status_code":0,
 "data":{"mode":"gsm","format":"mqtt","ble_data":"auto","store_forward":"app","cloud":"on","radio":"gsm"}}
```

| Field | Values | Meaning |
|---|---|---|
| `mode` | `gsm` · `wifi` · `clv4` · `custom` | the current mode. `custom` only appears on a developer build where a setting was changed by hand |
| `cloud` | `on` · `off` | whether the server is used |
| `radio` | `gsm` · `wifi` · `off` | which radio is selected (`off` in `clv4`) |
| `format`, `ble_data`, `store_forward` | | the delivery settings the mode stands for — for information |

### Rules worth knowing

- **Saved across a restart.** A device switched off in `wifi` comes back in `wifi`.
- **Only from the phone or USB.** From the server it answers
  `command_not_allowed_remotely`, because a wrong switch could leave the device
  unreachable with nobody on site.
- **`clv4` deletes stored readings.** Check `get_storage_info` shows `"records":0`
  before switching to `clv4`.
- **A new firmware always resets the mode to `gsm`** — also from `wifi` — and
  deletes stored readings (USB flash or remote update — not a normal restart,
  which keeps the mode). Send stored readings first. A site on WiFi needs
  `set_mode wifi` again after an update.
- **In `clv4` the modem is kept off**, even after a restart: at start-up the
  device checks it and switches it off if it woke up.

---

## WiFi details and status

| Command | Syntax | MQTT |
|---|---|---|
| Save WiFi | `{"command":"wifi_config","ssid":"Net","password":"pass"}#` | refused |
| WiFi state | `{"command":"wifi_status"}#` | ok |
| Forget WiFi | `{"command":"wifi_erase"}#` | refused |
| Everything | `{"command":"diag"}#` | ok |

**`wifi_config`** — `password` is optional for an open network. Works in any
mode: with WiFi not running the details are stored untested and the reply
is `{"state":"saved"}`; with WiFi running they are tested first and the reply
is `{"state":"connecting"}`. The app should treat `saved` as unproven — a wrong
password only shows after `set_mode wifi`.

**`wifi_status`** — WiFi running:
`{"connected":true,"bars":4,"rssi":-48,"cloud":true}`. Not running (`gsm` or
`clv4` mode): `{"running":false,"provisioned":true,"ssid":"Site Router"}`.
`cloud` is the field that matters — `connected` only means the router was joined.

**`diag`** — emits a raw object, not a wrapped response: the active link and
its details, MQTT counters, buffer state, battery and the delivery settings.
It is kept under ~450 bytes so it fits in **one** BLE message. The MA/WM/printer
port settings are not in it — use `get_current_config` for those.
```json
{"device":"diag","device_id":"44bd8d68b33a","link":"gsm",
 "gsm":{"connected":true,"sim":"ready","registered":true,"rssi":31,"bars":5,"iccid":"8991...","fault":"ok"},
 "mqtt":{"connected":true,"broker":"wss://...","published":0,"dropped":0,"deduped":0,"buffered":0,"buffer_used_pct":0,"evicted":0},
 "battery":{"pct":90,"state":"charging"},"ble_data":"auto","ble_format":"mqtt","store_forward":"app"}
```

### Using a phone hotspot (the usual case in the field)

Most sites have no router — the operator's phone hotspot is the WiFi. That works,
with **one setting on the phone**:

**The hotspot must be 2.4 GHz.** The device cannot see a 5 GHz network at all;
it simply never connects.

| Phone | Setting |
|---|---|
| **iPhone** | Settings → Personal Hotspot → turn **Maximize Compatibility** ON |
| **Android** | Settings → Hotspot (or Mobile Hotspot & Tethering) → **AP band / Band** → **2.4 GHz** |

Good to know:

- **The phone's mobile data is used** to send readings — a reading is about 1 KB.
- **Hotspot turned off, or the phone taken away:** readings are saved in the
  device, which retries every 15 s. When the hotspot is back it reconnects by
  itself and sends everything that was saved.
- **New phone, or hotspot name / password changed:** send `wifi_config` again
  with the new details.
- **Hotspot "connected" but nothing reaches the server:** some phones give a
  broken DNS. The device falls back to public DNS (8.8.8.8 / 1.1.1.1)
  automatically — the log shows `Fallback DNS set`.

---

## Port configuration

| Command | Syntax | MQTT |
|---|---|---|
| Milk analyser | `{"command":"ma_port_config","model":1002,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` | ok |
| Weighing machine | `{"command":"wm_port_config","model":9001,"baud_rate":9600,"data_bits":8,"stop_bits":1,"parity":0,"stream":1}#` | ok |
| Printer | `{"command":"printer_port_config","model":8000,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` | ok |
| Read all | `{"command":"get_current_config"}#` | ok |
| Defaults | `{"command":"reset_config"}#` | refused |

`parity`: 0 none, 1 odd, 2 even. `stream`: 0 single-read, 1 continuous.

**All six keys are required**, including `stream` on the printer, which ignores
the value but fails the command if it is absent. Replies are
`<device>_config_success` or `<device>_config_fail`, with no data.

**`get_current_config`** sends four replies in sequence — `get_ma_config`,
`get_wm_config`, `get_printer_config`, then `get_current_config_success`. The
app must expect all four.

**`reset_config`** restores meter and printer defaults. WiFi details and the
mode (`set_mode`) are **not** affected.

---

## Printer

| Command | Syntax |
|---|---|
| Print | `{"command":"print_receipt","data":"Text to print","uid":"<reading uid>","printed":false}#` |
| Status | `{"command":"check_printer_status"}#` |
| Reprint last | `{"command":"reprint_last_receipt"}#` |

`data` must be a string. `check_printer_status` replies with a bare string —
`"ready"` or `"not_ready"` — not an object. `reprint_last_receipt` gives
`reprint_fail_no_receipt` if nothing is cached.

`print_receipt` prints in the **small font (Font B)** — the same size as the
offline receipt. The app can still switch to the large font with `|G` in the text.

**Duplicate-print guard.** Pass the reading's `printed` flag and `uid` (from the reading, see
§'What a reading looks like') into `print_receipt`. `uid` is optional — it is only
echoed back in the refusal, so the app knows which reading was skipped. If it is **`true`**, the connector
**refuses to print** and replies **`print_receipt_duplicate`** (`status_code` 0,
`data:{"uid","reason":"already_printed"}`). This stops the real problem: a board that
collected **hundreds of readings offline** already printed each slip itself (those readings
carry `"printed":true`); when they flush on reconnect, re-sending a print for each would be
a long duplicate run. Online readings carry `"printed":false` and print normally. A command
with **no `printed` field** still prints (back-compatible / testing). *(A rare QoS-1 re-send
printing once more is acceptable, so it is not deduped.)*

---

## Device information

| Command | Syntax | Reply |
|---|---|---|
| Device ID | `{"command":"ncle_get_unique_id"}#` | `"AABBCCDDEEFF"` |
| Version | `{"command":"get_firmware_version"}#` | `"2.1.0.1003"` |
| Battery | `{"command":"get_battery_status"}#` | `{"pct":85,"state":"battery"}` |
| Hardware check | `{"command":"self_diagnosis"}#` | see below |
| Set the clock | `{"command":"set_rtc","datetime":"07/12/26 12:38"}#` | `{"datetime":"07/12/26 12:38","source":"app"}` |

**`set_rtc`** — the board has **no clock chip**. It learns the time from the
internet (SNTP, `pool.ntp.org`) as soon as GSM or WiFi has an IP; until then it
has no time. `set_rtc` lets the **app** give it the phone's time — `datetime` is
**`"DD/MM/YY HH:MM"` in Indian time** (seconds optional: `"DD/MM/YY HH:MM:SS"`).
**The app should send it right after `nclite_connected`.** If the internet time
arrives later it replaces the app's time. Works over BLE, USB and MQTT.
Errors: `missing datetime` / `bad datetime, use DD/MM/YY HH:MM`.
The time is lost when the board is switched off, until the next sync or `set_rtc`.

| Mode | Where the time comes from |
|---|---|
| `gsm` | internet time over the **SIM**, ~1 min after the SIM connects |
| `wifi` | internet time over **WiFi**, a few seconds after WiFi connects |
| `clv4` | no internet — **only from the app** (`set_rtc`) |

Switching mode keeps the time already learned. It is re-checked every hour over
whichever link is up. Exactly the same as the WiFi product — GSM is just one
more way to reach the internet time.

**`get_battery_status`** replies under `response_message:"battery"`, not the
command name. `state` is one of:

| `state` | Meaning |
|---|---|
| `charging` | USB (or a charger) is plugged in and a battery is fitted |
| `battery` | running on the battery, no USB |
| `no_battery` | USB plugged in but no battery fitted — `pct` is `0` |
| `unknown` | the first ~3 s after power-on, before the charger pins settle |

While `charging`, `pct` shows the **last % measured on battery**, because the
charger lifts the voltage and the reading would be too high (e.g. 83% on battery
would read 95%). If the board has not run on battery since power-on, it shows the
reading on the charger, which can be a little high. On battery the % can wobble
by about ±3% as the GSM modem draws current. The same `pct` and `state` are in
`diag` (`"battery":{...}`) and `self_diagnosis`.

**`self_diagnosis`** sends an acknowledgement, then a raw object with firmware
version, hardware ID, and the connected state of the meters, printer and
battery. Note the field is `Printer_status` with a capital P.

---

## Stored readings and the individual settings

| Command | Syntax | MQTT |
|---|---|---|
| Buffer count | `{"command":"get_storage_info"}#` | ok |
| Wipe buffer | `{"command":"clear_buffer","confirm":true}#` | ok |
| Read phone format | `{"command":"get_ble_format"}#` | ok |
| Read phone delivery | `{"command":"get_ble_data"}#` | ok |
| Phone format | `{"command":"set_ble_format","format":"mqtt"}#` | ok — **`clv4` only** |
| Phone delivery | `{"command":"set_ble_data","mode":"auto"}#` | refused — **locked** |
| Storage | `{"command":"set_store_forward","mode":"app"}#` | refused — **locked** |

### How a reading is delivered in `gsm` and `wifi`

Every milk reading is **saved to flash first**, then sent from there, oldest first:

| At that moment | What happens |
|---|---|
| Server connected | Sent to the server, deleted once the server confirms it |
| Server down, phone connected | Sent to the phone, deleted straight after sending |
| Neither | Stays in flash until one of them comes back |
| Both connected | **The server has priority** — the phone gets nothing |

"Server down" includes the internet being down. The flash holds about 2,500
readings; when full, the oldest are overwritten. The choice is made per reading,
so delivery switches by itself when the phone or the server comes and goes.

In `clv4` nothing is stored: each reading goes straight to the phone in `raw`
format. A reading taken with no phone connected is lost.

### What a reading looks like (server and phone in `mqtt` format)

```json
{"device":"ma","stored":false,"NTP_DT":"07/12/26 16:38","uid":"28848580e56e-a3f91c08b7e45d21-00000011","printed":false,"wm":"0051.001Kg","data":"Provisional Acknowldgement Slip ...","model":1002}
{"device":"ma","stored":true,"NTP_DT":"","uid":"28848580e56e-a3f91c08b7e45d21-00000012","printed":true,"wm":"","data":"...receipt...","model":1002}
```

| Field | Meaning |
|---|---|
| `stored` | `false` = sent live (server or phone was there when it was taken). `true` = **no path at that moment**, it waited in flash and was sent later — **do not use the arrival time as the reading time** |
| `NTP_DT` | the board's clock **when the reading was taken**, `"DD/MM/YY HH:MM"` Indian time. `""` = the board did not know the time yet (no internet time and no `set_rtc` since power-on) |
| `uid` | **unique id for this reading**, `"<device-id>-<boot-random>-<counter>"`. Uses no clock and no stored counter, so it works offline and survives a reboot or factory erase. Same power-on → the counter differs; each reboot draws a new 64-bit random middle, so numbers never repeat. **Use it to de-duplicate / track readings** (e.g. never print or count the same reading twice) |
| `printed` | `true` = the connector already printed this reading itself (offline standalone slip). `false` = it did not (online, or an offline FAT-only reading, which cannot be priced and is not printed) — the phone/server should print it and **skip any `uid` already printed** |
| `wm` | weight from the weighing machine, `""` if none. A weight older than **3 s** is never attached, so it cannot carry over to the next farmer. A **zero or negative** weight (scale not tared) is never attached either — the log warns `WM weight negative ... scale not tared` |
| `data` | the analyser's own text, unchanged (its own date/time, if any, is inside here) |
| `model` | analyser model number |

Both `stored` and `NTP_DT` are fixed at the moment of the reading — a reading
sent hours later still shows the values from when it was taken.

**One reading per sample.** A continuous analyser (models 3xxx/4xxx, e.g. the
3006) repeats the same frame every ~0.5 s. Only the **first** copy is sent and
stored; byte-identical repeats are skipped (counted in `diag` → `"deduped"`).
A new reading goes out as soon as any value changes. So the log shows many
`MA data received` lines per sample but the server gets one message — this is
deliberate. Two different samples with exactly the same values in a row count
as one.

**FatoCare India LactoSure Eco — model `3006`.** Sends a `( … )` frame of six
4-digit values (each ÷ 100) and a checksum: **FAT · SNF · CLR · Water% ·
Protein% · Temp**. Example `(04400770253009000280311808038)` → FAT 4.40, SNF
7.70, CLR 25.30, Water 9.00, Protein 2.80, Temp 31.18. The frame goes to the
server unchanged in `data`; the offline receipt prints two extra rows
(CLR / Water and Protein / Temp) for this model only.

**Limits:** a reading sent to the phone is deleted without confirmation, so one
sent as the phone goes out of range is lost. A reading can reach the server
twice if a confirmation is lost, so the server must ignore repeats.

### The individual settings are locked

`set_mode` sets three settings underneath — `format`, `ble_data` and
`store_forward`. In the normal firmware they **cannot be changed one by one**,
so field staff cannot leave a device half-configured:

| Send | Reply |
|---|---|
| `set_ble_data` or `set_store_forward` | `{"response_message":"blocked","status_code":-1,"data":"individual settings disabled - use set_mode (clv4|wifi|gsm)"}` |
| `set_ble_format` in `gsm` or `wifi` | `{"response_message":"blocked","status_code":-1,"data":"set_ble_format only available in clv4 mode"}` |
| `set_ble_format` in `clv4` | `{"response_message":"set_ble_format_success","status_code":0,"data":{"format":"mqtt"}}` — the phone gets the merged message instead of separate `ma` / `wm` messages. Still `clv4` |

Read commands always work: `get_ble_format` → `{"format":"mqtt"}`,
`get_ble_data` → `{"mode":"auto","store_forward":"app"}`.

A developer can unlock all three in menuconfig (`Settings access →
NCLE_ADVANCED_SETTINGS`). On such a build `get_mode` reports `custom` after a
manual change, and the values are: `set_ble_format` `raw`/`mqtt`;
`set_ble_data` `auto` (phone only while the server is down) / `always` / `off`;
`set_store_forward` `app` / `flash` (server only) / `off` (never store, deletes
stored readings).

### Stored readings

**`get_storage_info`** → `{"total_bytes":...,"used_pct":0,"records":0,"capacity_left":...,"evicted":0}`.
`records` is how many readings are waiting.

**`clear_buffer`** needs `"confirm":true` as a JSON boolean — the number `1` is
rejected. It deletes unsent milk readings only; meter, printer and WiFi settings
are untouched. Check `get_storage_info` first.

---

## Offline pricing and receipt printing

When the connector is **offline** — no server connection (no SIM / no WiFi / `clv4`) **and** no phone app connected —, it can price the milk and print the
receipt on its own. The app/server configures it with the rate chart + WM calibration; the connector
stores both in flash and reports them back. These do **not** change what is stored/synced — the raw
reading still goes to the server as usual, and the **server re-prices** (source of truth). Local pricing
only drives the **offline paper receipt**. Full design: `docs/superpowers/specs/standalone-local-pricing.md`.

**`rate_chart_config`** — set the pricing chart (one chart per user; SEPARATE fat/snf rates). Re-send
only when `milkPriceId`/`milkPriceGuid`/`createdTimeStamp` change.
```json
{ "command":"rate_chart_config", "milkPriceId":123, "milkPriceGuid":"price-guid-from-server",
  "createdTimeStamp":"2026-11-30T10:15:00", "baseRate":40.0, "idealFat":4.0, "idealSNF":8.5,
  "fatExceedRate":0.30, "fatDecreaseRate":0.40, "snfExceedRate":0.20, "snfDecreaseRate":0.25,
  "fatConditionalRate":0.15, "snfConditionalRate":0.15 }
```
Reply: `{"response_message":"rate_chart_config","status_code":0}`

**`clear_rate_config`** — erase the stored rate chart (keeps calibration / unit / reject). Pricing then
falls back to the analyser's own rate, or `N/A`. Used to test the fallback, or to switch a connector
back to analyser-driven pricing.
```json
{ "command":"clear_rate_config" }
```
Reply: `{"response_message":"clear_rate_config","status_code":0}`

**Rate / Amount source — priority order** (the offline receipt uses the first that applies):
1. **User rate chart stored** → the box **calculates** the rate (formula below) — `amount = rate × qty`.
2. **No chart, but the analyser slip carries its own `RATE`** (labeled models 1001 / 5001) → use the
   **analyser's rate**; `amount = analyser_rate × qty` (our qty, i.e. the WM weight — never the
   analyser's own printed amount).
3. **Neither** → print **`Rate: N/A  Amount: N/A`**.

The slip **always prints** (chart, analyser, or N/A); the calculation runs **only** when a chart is sent.

Pricing math (paisa-for-paisa with the app), used **only in case 1**:
```
fatDiff = (fat − idealFat) × 10 ;  snfDiff = (snf − idealSNF) × 10
if fat < idealFat AND snf > idealSNF:                 // conditional
    fatRate = fatDiff × fatConditionalRate ;  snfRate = snfDiff × snfConditionalRate
else:
    fatRate = fatDiff × (fatExceedRate if fatDiff≥0 else fatDecreaseRate)
    snfRate = snfDiff × (snfExceedRate if snfDiff≥0 else snfDecreaseRate)
finalRate = | baseRate + fatRate + snfRate | ;  amount = finalRate × | quantity |
```

**`set_wm_calibration`** — the WM factor from the app's Sample Test, plus the quantity unit and the
kg↔litre conversion. **All three fields are optional** — an omitted field keeps its current value.
```json
{ "command":"set_wm_calibration", "factor":1.03, "unit":"ltr", "density":1.03 }
```
| field | meaning | default |
|---|---|---|
| `factor` | scale calibration: `quantity = weight ÷ factor`. `0`/negative stored as **1.0** (never ÷0) | 1.0 |
| `unit` | `"ltr"` or `"kg"` — how **Qty** prints on the receipt | `ltr` |
| `density` | kg per litre for the kg↔litre conversion (`litre = kg ÷ density`); `0`/negative → **1.0** | 1.0 |

Reply: `{"response_message":"set_wm_calibration","status_code":0,"data":{"factor":1.030,"unit":"ltr","density":1.030}}`

Quantity order for a **WM-sourced** weight: **1) unit convert (kg↔litre) → 2) ÷ calibration → Qty →
Amount = rate × Qty**. `factor` and `density` are **separate** settings. Defaults (unit `ltr`, density
`1.0`, factor `1.0`) leave the weight unchanged.

**`get_rate_config`** — read back the stored rate chart + the calibration/unit/density in use.
```json
{ "command":"get_rate_config" }
```
Reply (chart set):
```json
{"response_message":"get_rate_config","status_code":0,"data":{
  "valid":true,"milkPriceId":123,"milkPriceGuid":"...","createdTimeStamp":"...",
  "baseRate":40.00,"idealFat":4.00,"idealSNF":8.50,
  "fatExceedRate":0.30,"fatDecreaseRate":0.40,"snfExceedRate":0.20,"snfDecreaseRate":0.25,
  "fatConditionalRate":0.15,"snfConditionalRate":0.15,"calibration":1.030,
  "unit":"ltr","density":1.030,"rejectFatBelow":3.00,"rejectSnfBelow":6.00 }}
```
Reply (no chart yet — still reports calibration/unit/density **and the reject limits**):
`…"data":{"valid":false,"calibration":1.030,"unit":"ltr","density":1.030,"rejectFatBelow":3.00,"rejectSnfBelow":6.00}`.

> Unit conversion **and** calibration apply only to the **WM-sourced** quantity (encoded models). Models
> that carry their own quantity (labeled receipts, 4750, 5002) use it as-is — neither step is applied.

**`set_reject_threshold`** — mark milk as **REJECTED** on the receipt when **both** FAT and SNF are
below these values. Omitted fields keep their current value.
```json
{ "command":"set_reject_threshold", "fat":3.0, "snf":6.0 }
```
Reply: `{"response_message":"set_reject_threshold","status_code":0,"data":{"fat":3.00,"snf":6.00}}`

**`set_local_config`** — the names printed at the top of the receipt, and the role (decides whether
the slip says **Qty** or **Quantity**). All fields optional.
```json
{ "command":"set_local_config", "dairy_name":"NITARA DEMO", "center_name":"PEERNAGAR", "role":"vlc" }
```
`role`: `"vlc"` (village collection centre, default) or `"mcc"` (milk chilling centre).
Reply: `{"response_message":"set_local_config","status_code":0,"data":{"dairy_name":"NITARA DEMO","center_name":"PEERNAGAR","role":"vlc"}}`

**`local_test`** — developer self-test: runs the built-in receipt samples of every analyser model
through the extractor and reports how many were read correctly. Details in the log.
```json
{ "command":"local_test" }
```
Reply: `{"response_message":"local_test","status_code":0,"data":{"pass":N,"fail":0,"total":N}}`
(`status_code` -1 if any sample failed).

**What the log shows offline:** an unreadable analyser frame (corrupt bytes / wrong model) is **not
saved** while offline — `offline reading unparseable -> not buffered`. Online, every frame is still
sent, so the server stays the judge of what it cannot read.

How to test it step by step: [TEST_PROCEDURE.md](TEST_PROCEDURE.md) Section 9.

---

## Firmware update over the network

| Command | Syntax |
|---|---|
| Update | `{"command":"fota_start","url":"https://.../firmware.bin"}#` |
| Revert | `{"command":"fota_rollback"}#` |

Progress is published to `clv4/<id>/resp` and BLE as
`{"fota":"downloading","percent":N}` in 10% steps, then
`{"fota":"success"}` before rebooting.

Errors: `"missing url"`, `"fota_start_fail_busy"` if one is already running,
`"start failed"` otherwise. `fota_rollback` gives `"no_previous_firmware"` if
there is nothing to revert to.

Measured on hardware with a 1.77 MB image: 422 s over GSM, 307 s over WiFi.
Both allowed over MQTT.

---

## Firmware update over BLE

For a device with no network. The app sends the image in chunks.

| Command | Syntax |
|---|---|
| Start | `{"command":"ota_begin","size":1808832}#` |
| Send chunk | `{"command":"ota_write","seq":0,"data":"<base64>"}#` |
| Finish | `{"command":"ota_end"}#` |
| Cancel | `{"command":"ota_abort"}#` |
| Progress | `{"command":"ota_status"}#` |

Each chunk must decode to **512 bytes or fewer** — larger fails with
`"decode failed"`. `ota_write` replies `{"pct":N,"seq":N}`. `ota_end` verifies
the image and reboots after one second.

---

## Development

| Command | Syntax |
|---|---|
| MA frame timing | `{"command":"get_cycle_timing"}#` |
| Timing logs | `{"command":"set_timing_debug","enable":true}#` |

`get_cycle_timing` reports the milk-reading cycle in milliseconds, with `-1`
where a stage has not run.

---

## Refused over MQTT

Six commands, each of which could cut the device off from the cloud:

`wifi_config` · `wifi_erase` · `reset_config` · `set_ble_data` ·
`set_store_forward` · `set_mode`

They answer `command_not_allowed_remotely`. Everything else is allowed —
including `fota_start`, `fota_rollback` and `clear_buffer`.

---

## Errors common to every command

| Reply | Cause |
|---|---|
| `invalid_json_string` | the JSON did not parse |
| `command_not_found` | no `"command"` field, or it is not a string |
| `undefined_command` | the name is not recognised — including the removed `set_link_mode` / `get_link_mode` (use `set_mode` / `get_mode`) |

---

## Known gap: `apn_config` does not exist

GSM fault messages tell the operator to set the APN from the mobile app:

```
-> set it over BLE/USB: {"command":"apn_config",...}
"Set the correct APN from the mobile app (apn_config)"
```

**There is no such command.** Nor `sim_status` or `gsm_status`, which
`docs/GSM_PORT_PLAN.md` also lists. The underlying functions exist
(`gsm_apn_set_and_connect`, `gsm_apn_store`, `gsm_apn_get`) but nothing is
wired to JSON, so sending `apn_config` returns `undefined_command`.

The APN is discovered automatically by trying a list of candidates, so the
command is not needed — but the message is misleading and should either be
corrected or the command added. SIM and signal state are visible through
`diag` meanwhile.
