# Modes — gsm, wifi or clv4

How the connector chooses which radio runs and where readings go, and the one
command that changes it: **`set_mode`**.

Exact command syntax and every reply are in [commands.md](commands.md#the-mode--set_mode).
How to test it step by step is in [TEST_PROCEDURE.md](TEST_PROCEDURE.md) (sections 4, 7.5 and 8.5).

---

## The three modes at a glance

| | `gsm` *(default)* | `wifi` | `clv4` |
|---|---|---|---|
| GSM radio | **on** | off | off |
| WiFi radio | off | **on** | off |
| Server (MQTT) | on | on | **off** |
| Readings stored in flash | yes | yes | **no** — and stored readings are deleted |
| Readings go to | server; phone only while the server is down | server; phone only while the server is down | **phone only** |
| Format the phone gets | merged (`mqtt`) | merged (`mqtt`) | `raw` (can be changed to `mqtt`) |
| LED | solid ON when connected | solid ON when connected | heartbeat |
| Clock (`NTP_DT`) | internet time over the SIM | internet time over WiFi | only from the app (`set_rtc`) |
| Free memory | ~85 KB | ~64 KB | ~115 KB |
| For | a normal site with a SIM | a site whose SIM failed but has a router | a site with no internet at all |

**Only one radio ever runs at a time** — see [Why only one](#why-only-one).
**BLE always works, in every mode.** It is how the operator changes the mode.

---

## Changing the mode

From the phone app (BLE) or a USB cable:

```
{"command":"set_mode","mode":"gsm"}#
{"command":"set_mode","mode":"wifi"}#
{"command":"set_mode","mode":"clv4"}#
```

What happens:

1. **The reply comes first** — `set_mode_success` with `"state":"switching"`
   (or `"state":"done"` if the radio is already right).
2. **Then the radio switches** in the background. The old radio is switched off
   completely, then the new one is started:

| From → to | Takes about |
|---|---|
| `gsm` → `wifi` | 10–25 s |
| `wifi` → `gsm` | 20–30 s |
| any → `clv4` | 5–15 s (the GSM modem is shut down and checked to be off) |
| `clv4` → `gsm` | 20–30 s |
| `clv4` → `wifi` | 5–10 s |

3. **The server reconnects on the new radio** by itself, and the LED goes solid ON.

The app should show "Switching…" after the reply and confirm with
`{"command":"get_mode"}#`, which shows `"radio":"gsm"`, `"wifi"` or `"off"`.

**The mode is saved.** A device switched off in `wifi` comes back in `wifi`.
Field machines are powered off between the morning and evening collections; a
mode that reset each time would mean re-switching twice a day.

**`set_mode` is refused from the server** (`command_not_allowed_remotely`).
Switching cuts the link the command arrived on, and a mode that cannot connect
would leave the device unreachable with nobody on site. The operator must be in
BLE range — exactly where they need to be to fix a switch that goes wrong.

### Refused — nothing changes

| Reply `data` | Why |
|---|---|
| `busy - a mode switch is still running` | the previous switch is not finished — wait a few seconds |
| `invalid mode` | only `gsm`, `wifi` and `clv4` exist |
| `missing mode` | the command has no `mode` field |
| `mode not available in this build` | `wifi` on a GSM-only firmware |

---

## Typical use

**A site's SIM stops working, but there is a router.** In the app, the operator:

1. Moves the toggle to **WiFi** — the app sends `{"command":"set_mode","mode":"wifi"}#`.
   GSM turns off and WiFi turns on, **even if no WiFi is saved yet**.
2. If the reply says `"wifi":"not_saved"`, the app asks for the WiFi name and
   password and sends `{"command":"wifi_config","ssid":"Site Router","password":"secret"}#`.
   The device tests them straight away and answers `wifi_connected` or `wifi_failed`.
3. If it said `"wifi":"saved"`, the device joins the saved WiFi by itself.

Until WiFi connects, readings wait in flash (or go to the phone) — nothing is
lost. The LED shows 1 blink while no WiFi is saved.

The device keeps sending readings to the same server, over WiFi instead of the
SIM. When the SIM is replaced: `{"command":"set_mode","mode":"gsm"}#`.

**Using a phone hotspot (the usual case in the field)**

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

**A site with no internet at all.** `{"command":"set_mode","mode":"clv4"}#` —
both radios off, readings go straight to the phone app, and the app is the only
delivery path.

---

## What the LED shows

| Mode | Connected | Connecting | Fault (after 40 s) |
|---|---|---|---|
| `gsm` | Solid ON | Double blink | 1 modem · 2 SIM · 3 signal · 4 network/carrier · 5 data, internet or server |
| `wifi` | Solid ON | Double blink | 1 no WiFi saved · 2 cannot join router · 3 no internet or server |
| `clv4` | Heartbeat (short flash every second) | — | — |

"Solid ON" means readings are reaching the server — the radio is up **and** the
server is connected. In every mode, 5 quick blinks mean a reading was received,
and a fast steady blink means a firmware update is running.

---

## How readings are delivered

### In `gsm` and `wifi`

Every milk reading is **saved to flash first**, then sent from there, oldest first:

| At that moment | What happens |
|---|---|
| Server connected | Sent to the server, deleted once the server confirms it |
| Server down, phone connected | Sent to the phone, deleted straight after sending |
| Neither | Stays in flash until one comes back — and, if a rate chart is set, the device **prices it and prints the receipt itself** (see [commands.md — Offline pricing](commands.md#offline-pricing-and-receipt-printing)) |
| Both connected | **The server has priority** — the phone gets nothing |

"Server down" includes the internet being down. The decision is made reading by
reading, so delivery moves between server and phone by itself. The flash holds
about 2,500 readings; when it is full the oldest are overwritten.

### In `clv4`

Nothing is stored. Each reading goes straight to the phone, in `raw` format: a
separate `{"device":"ma",...}` message for the analyser and continuous
`{"device":"wm",...}` messages for the weight. With
`{"command":"set_ble_format","format":"mqtt"}#` the phone instead gets the same
merged message the server would (weight inside the reading). **A reading taken
with no phone connected is lost** — the phone is the only path.

### Limits

- A reading sent to the phone is deleted without confirmation (BLE has none), so
  one sent just as the phone goes out of range is lost.
- A reading can reach the server twice if its confirmation is lost, so the
  server must ignore repeats.

---

## What does not change with the mode

- MA, WM and printer settings
- The WiFi name and password
- The APN and the device name

The **only** thing deleted is stored readings, and only when switching **to
`clv4`** (the reply's `cleared` says how many). Check
`{"command":"get_storage_info"}#` shows `"records":0` first.

---

## Firmware updates and the mode

The first start of a **new firmware** — USB flash or remote update — puts the
mode back to **`gsm`** and deletes stored readings, the same as the WiFi product.
This happens **from `wifi` and from `clv4` alike** — the GSM radio is switched
back on and the log shows `Self-clean: radio wifi -> gsm (new firmware always
starts on GSM)`. WiFi details and meter settings are kept, so `set_mode wifi`
afterwards reconnects by itself.

**An ordinary restart changes nothing** — the device comes back in the mode it
was in.

**Remote update of a site running on WiFi** (because its SIM does not work):
after the update the device goes to GSM and, with no working SIM, **goes
offline**. Someone on site then sends `set_mode wifi` from the app. Plan such
updates with the site.

**Before updating a device in the field, make sure its stored readings have been
sent** (`get_storage_info` shows `"records":0`).

---

## Keeping the GSM modem off in `clv4` and `wifi`

Restarting the ESP32 can wake the GSM modem by itself (seen on every restart on
the bench). In `clv4` and `wifi` it would then sit idle and drain the battery.
So after every start-up in those modes the device asks the modem whether it is
on, and if it answers, shuts it down with the modem's own power-off command
(`AT+QPOWD=1`), then checks it stopped answering. The log shows one of:

```
GSM: GSM modem is off (clv4)          or  GSM: GSM modem is off (wifi)
GSM: GSM modem was on in clv4 - switching it off
GSM: GSM modem was on in wifi - switching it off
GSM: Power OFF complete (modem stopped answering)
```

**When it runs:**

| Mode | Check runs |
|---|---|
| `clv4` | straight away at start-up (takes up to ~15 s) |
| `wifi` | **after the server connects** (`Connected to broker`, normally ~6–8 s). If the server does not connect within **30 s** (wrong WiFi password, no WiFi saved, hotspot off, no internet) it runs anyway |

In `wifi` it waits because the check and the secure server connection both need
memory at start-up; run together, the server connection failed
(`PK verify failed with error 0x4290`) and connected 15 s late. In `wifi` the
check also talks to the modem directly with a small UART driver (~1 KB) instead
of the full modem library (~20 KB), which does not fit next to WiFi. Measured on
hardware 2026-12-08: free heap at start-up unchanged (~58.7 KB), server
connected in 6–8 s, modem off ~7 s later.

A `set_mode` sent while the check itself runs (a few seconds) is answered
`busy`; send it again a moment later.

The same verified power-off is used whenever GSM is switched off (to `wifi` or
`clv4`), including a switch sent while the modem is still powering on.
Verified on hardware: after a restart in `clv4`, `set_mode gsm` shows
`Module not responding, trying power-on`, so the modem really was off.

---

## Measured behaviour

Figures from hardware, firmware 2.1.0.1003.

| | GSM | WiFi |
|---|---|---|
| Boot to server connected | ~20–36 s | ~10 s |
| Switch away from | ~12 s | ~1 s |
| Switch to (until server connected) | ~24 s | ~8 s |
| Free heap while running | ~85 KB | ~64 KB |

### Firmware update headroom

| | GSM | WiFi |
|---|---|---|
| Free heap before starting | 41.6 KB | 14.5 KB |
| After MQTT is suspended | 86.8 KB | 59.9 KB |
| **While downloading** | **38.8 KB** | **7.3 KB** |
| Time | 422 s | 307 s |

Suspending MQTT frees about 45 KB of TLS session, which is what makes either
possible. The 7 KB margin in `wifi` mode is worth knowing: if a future change
grows memory use in `wifi` mode, the remote update is the first thing that would
break.

---

## Why only one

Both network stacks in memory at once leaves 43 KB of heap free. A firmware
update needs about 45 KB to download, so a device with both running could not
update itself. Starting WiFi only when it is selected keeps `gsm` at ~85 KB and
`wifi` at ~64 KB, both clear of that floor. This is also why there is no
automatic GSM↔WiFi failover: it would need both stacks resident.

---

## Building without WiFi

Set `CONFIG_NCLE_WIFI_ENABLE=n` for a GSM-only product:

| | WiFi build | GSM-only build |
|---|---|---|
| Firmware size | 1,761 KB | 1,469 KB |
| Free heap at boot | 89.7 KB | **123.7 KB** |
| WiFi commands registered | 3 | 0 |

On a GSM-only build `set_mode wifi` is refused with
`"mode not available in this build"`; `gsm` and `clv4` work as normal. A device
whose saved radio is WiFi, re-flashed with a GSM-only build, switches itself to
GSM on the next start rather than failing every time.

---

## For developers

- The three settings under `set_mode` (`format`, `ble_data`, `store_forward`) are
  locked in normal builds; `set_ble_format` works in `clv4` only. Unlock all
  three with menuconfig `Settings access → NCLE_ADVANCED_SETTINGS`.
- The radio is switched by `link_mode` (`link_mode_switch`), called from
  `set_mode` through `cmd_parser_set_link_select_fn`. There is no separate radio
  command any more — `set_link_mode` and `get_link_mode` were removed.
- MQTT restarts itself on the new radio when the active link changes
  (`Network changed (gsm -> wifi)` in the log).
