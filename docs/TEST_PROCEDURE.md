# Test Procedure — NCLite GSM Connector

**For:** the hardware team, testing a board before it goes to a site.

You do not need to know anything about the firmware. Follow the steps in
order, tick each result, and note anything that does not match. Every step
says what you should see and what it means if you see something else.

**Time:** about 3 hours for the full set. Section 1 alone is 15 minutes and
catches most faults.

---

## What you need

- The connector board, powered
- A SIM card with an active data plan, in the holder
- A USB cable to a PC
- A phone with the Nitara app, or any BLE terminal app
- A WiFi network you can connect to — a phone hotspot is fine
- The milk analyser and weighing machine, or their simulators

---

## How to send commands

Commands go in over the USB cable or over BLE from the phone. Both work the
same way.

**Over USB:** open a serial terminal at **115200 baud**, type the command, and
press Enter.

**Over BLE:** connect to the device named **NitaraCLE5G** and send the command
as text. Wait until the phone shows
`{"response_message":"nclite_connected","status_code":0}` — only then is the
device ready for commands.

**BLE connect check (do this once):** connect and disconnect from the phone
**5 times**.

| Result | What it means |
|---|---|
| ✅ Pass | Connects every time; each time the log shows `Notifications enabled` and the phone gets `nclite_connected` |
| ❌ Fail | The phone shows **GATT 133** / "failed to connect", or the log shows `l2cble_start_conn_update ... pending` — **report it with the log** |

If the scanner shows **N/A** instead of a signal value (dBm), another phone or
app is still connected — close it first. Only one phone can connect at a time.

Every command looks like this and **must end with `#`**:

```
{"command":"diag"}#
```

The device answers with a line of JSON. If you see
`{"response_message":"undefined_command"}` you have mistyped the command name.

---

## Section 1 — First power-up (15 minutes)

### 1.1 Does it start?

Connect the USB cable and watch the terminal. Within 3 seconds you should see:

```
NCLite ESP32-S3 Starting...
Firmware version: 2.1.0.1003
```

**Write down the version number.** If nothing appears, check the cable and
that the terminal is set to 115200 baud.

| | |
|---|---|
| ✅ Pass | Version line appears |
| ❌ Fail | Nothing, or the text is garbled |

### 1.2 Do all the parts start?

Keep watching. You should see each of these:

```
WM Module: Enabled
MA Module: Enabled
Printer Module: Enabled
Battery Module: Enabled
BLE SPP Module: Enabled (Device: NitaraCLE5G)
```

| | |
|---|---|
| ✅ Pass | All five appear |
| ❌ Fail | Any one missing — note which |

### 1.3 How much memory is free?

Look for:

```
Memory: Free heap: 89328 bytes
```

**Write down the number.** It should be **between 85,000 and 95,000**.

| | |
|---|---|
| ✅ Pass | 85,000 – 95,000 |
| ⚠️ Check | Below 70,000 — report it, the board may still work but something is wrong |

### 1.4 Does the SIM work?

Wait up to 60 seconds. You should see the six-stage check:

```
[1/6] MODEM ......... OK
[2/6] SIM ........... OK
[3/6] SIGNAL ........ OK
[4/6] NETWORK ....... OK
[5/6] DATA .......... OK
[6/6] INTERNET ...... OK
```

**If any stage says FAILED, the line underneath tells you what to fix.** For
example:

```
[2/6] SIM ........... FAILED (absent)
  -> insert a SIM card
```

| Stage that fails | What to check |
|---|---|
| 1 MODEM | Module power (3.8–4.2 V) and the TX/RX wiring |
| 2 SIM | SIM is inserted the right way round and seated |
| 3 SIGNAL | Antenna is connected |
| 4 NETWORK | SIM is active and has credit |
| 5 DATA | SIM has a data plan |
| 6 INTERNET | Data plan not exhausted |

**A SIM with no data balance** still connects and gets an IP address — stages
1–5 pass — but nothing gets through. It looks like this:

```
=== PING RESULT: 4 sent, 0 received, 100% loss ===
=== HTTP REDIRECTED by the network (status 302) - carrier page, usually NO DATA BALANCE ===
[6/6] INTERNET ...... FAILED (IP assigned, but no data gets through)
>>> ACTION : Recharge the data pack - the SIM has no active data
GSM_TASK: ... data=1 (DATA mode) FAULT=no_internet (Recharge the data pack ...)
```

The LED shows **5 blinks**. **Recharge the SIM** — the device re-checks every
minute and prints `=== INTERNET RESTORED ===` by itself, with no restart.

### Reading the GSM status line

Every 10 seconds the log prints a line like this:

```
GSM_TASK: alive=1 sim=ready reg=1 rssi=17 bars=3 net=1 data=1 (DATA mode)
```

| Field | Meaning | Good value |
|---|---|---|
| `alive` | Modem is responding | `1` |
| `sim` | SIM card state: `ready`, `absent`, `pin_required` or `error` | `ready` |
| `reg` | Registered on a mobile network | `1` |
| `rssi` | Signal strength, 0–31 (99 = unknown). Below **10** is weak | 10 or more |
| `bars` | The same signal as 0–5 bars, like a phone | 3 or more |
| `net` | Network state: 1 home, 5 roaming, 2 searching, 3 refused, 0 not registered | `1` or `5` |
| `data` | Internet data link is up | `1` |
| `(DATA mode)` | The link is carrying internet traffic | — |

How `rssi` turns into `bars`:

| rssi | 0 or 99 | 1–6 | 7–12 | 13–18 | 19–24 | 25–31 |
|---|---|---|---|---|---|---|
| bars | 0 | 1 | 2 | 3 | 4 | 5 |

**In DATA mode the signal does not update.** While the internet link is up
the modem cannot be asked for its signal, so `rssi` and `bars` show the last
reading taken **just before** the link came up. They refresh the next time
the link drops and reconnects.

If something is wrong, the line ends with the fault and what to do, for
example:

```
... data=0 FAULT=sim_absent (Insert a SIM card into the holder)
```

**`rssi` below 10 (2 bars or fewer)** works, but the link may drop from time
to time. Check the antenna is screwed on firmly, or move it higher or nearer a
window.

### The same status, sent to the app over BLE

If a phone is connected over BLE, the device also sends this status to the
app as one JSON line:

```
{"device":"gsm","alive":1,"sim":"ready","registered":1,"data":1,"rssi":17,"bars":3,"net":1,"iccid":"8991...","fault":"ok","problem":"Everything working","action":"No action needed"}
```

It carries the same values as the log line, plus:

| Field | Meaning |
|---|---|
| `iccid` | The SIM card's serial number (printed on the SIM) — use it to tell SIMs apart |
| `fault` | Short name of the first thing that failed, or `ok` |
| `problem` | What is wrong, in plain words — the app can show it as is |
| `action` | What the user should do about it |

**When it is sent** — the device checks the modem every 10 seconds (the log
line), but only sends to the app when it matters, so the app is not flooded:

| When | Sent |
|---|---|
| Something changed: modem, SIM, registration, data link, fault, or the number of bars | Within **10 seconds** (at the next check) |
| Nothing changed | Every **60 seconds**, so the app knows the device is still there |

So on a working connection the app gets one message a minute; pull the SIM
and it hears within 10 seconds.

Small changes in `rssi` alone do not trigger a message; a change in `bars`
does.

`fault` values and what they mean:

| `fault` | Problem | LED (Section 7) |
|---|---|---|
| `ok` | Everything working | Solid ON |
| `modem_dead` | GSM module is not responding | 1 blink |
| `sim_absent` | No SIM card detected | 2 blinks |
| `sim_locked` | SIM card is PIN locked | 2 blinks |
| `sim_failure` | SIM card is present but faulty | 2 blinks |
| `no_signal` | No mobile signal at all | 3 blinks |
| `weak_signal` | Signal too weak — connection will drop | 3 blinks |
| `sim_barred` | Network refused this SIM | 4 blinks |
| `no_coverage` | No mobile network found here | 4 blinks |
| `no_data_link` | Registered, but could not get an IP address | 5 blinks |
| `no_internet` | Got an IP address, but no data is flowing | 5 blinks |

**To check it:** connect the app (or a BLE terminal such as nRF Connect) and
confirm a `{"device":"gsm",...}` line arrives within a minute, and that it
matches the log line.

### 1.5 Does it reach the server?

```
MQTT_SVC: Connected to broker
```

| | |
|---|---|
| ✅ Pass | The line appears within 60 seconds of power-up |
| ❌ Fail | It does not — note what the six stages said |

### 1.6 Check it all at once

Send:

```
{"command":"diag"}#
```

You get one long line back. Look for these three things:

- `"link":"gsm"` — the SIM is being used
- `"connected":true` inside `"mqtt"` — the server is reachable
- `"buffered":0` — no unsent readings

**Section 1 complete.** If everything passed, the board is working. The rest
tests specific features.

---

## Section 2 — Meters and printer (15 minutes)

### 2.1 Weighing machine

Put a weight on the scale, or run the simulator. In the terminal you should
see a line like:

```
{"device":"wm","data":"0001.25Kg","model":9001}
```

| | |
|---|---|
| ✅ Pass | A weight appears when the scale changes |
| ❌ Fail | Nothing — check the WM cable on **GPIO44** |

### 2.2 Milk analyser

Take a reading, or run the simulator. You should see a block of text:

```
{"device":"ma","data":"Provisional Acknowldgement Slip ... FAT: 4.10% SNF: 8.7% ...","model":1002}
MQTT_SVC: MA stamp: stored=false NTP_DT="07/12/26 16:38"
```

`NTP_DT` is the board's time. It is empty (`""`) for the first ~minute after
power-on, until the internet time arrives (log: `ncle_time: SNTP synced: ...`).
It comes over the SIM in `gsm` mode and over WiFi in `wifi` mode; in `clv4`
only the app can set it (`set_rtc`, section 8.1).

**Weight does not carry over:** put a weight on the scale, take a reading, then
**remove the weight**, wait 5 s and take another reading. In MQTTX the first
has `"wm":"<weight>"`, the second `"wm":""`.

Then immediately after:

```
SF: Buffered reading -> /sf/0000000001.json (buffered=1)
MQTT_SVC: Flushed /sf/0000000001.json (published=1, buffered left=0)
```

The first line means the reading was saved. The second means it reached the
server and the saved copy was deleted.

| | |
|---|---|
| ✅ Pass | Both lines appear, `buffered left=0` |
| ❌ Fail | No reading — check the MA cable on **GPIO39/40** |
| ❌ Fail | Buffered but never flushed — the server is not reachable |

### 2.3 Printer

```
{"command":"check_printer_status"}#
```

Expect `"ready"`. Then print something:

```
{"command":"print_receipt","data":"TEST PRINT 123"}#
```

| | |
|---|---|
| ✅ Pass | Paper comes out with the text on it |
| ❌ Fail | `"not_ready"` — check paper and the printer cable |

### 2.4 Battery

```
{"command":"get_battery_status"}#
```

Expect a percentage and a `state`. The charger cuts in when USB is plugged in,
and unplugging USB also stops the Mac log, so send the command **over MQTT**
(publish to `clv4/<id>/cmd`, reply on `clv4/<id>/resp`) or from the **phone app**
for steps 2 and 3.

| ✓ | Do | Expect |
|---|---|---|
| ☐ | Battery fitted, USB in, wait 15 s | `"state":"charging"` (boot log: `BATTERY: Charge state: charging`) |
| ☐ | **Unplug USB**, wait 10 s, send again | `"state":"battery"` and the real %, e.g. `84` — note it |
| ☐ | **Plug USB back in**, wait 10 s, send again | `"state":"charging"`, `pct` within about 3 of the previous step — it must **not** jump to 95+ |
| ☐ | No battery fitted, USB only | `"state":"no_battery"`, `"pct":0` |

---

## Section 3 — Losing the network (20 minutes)

This is the important section. It proves readings are not lost when the
network fails.

### 3.1 Take the SIM out while it is running

With the device connected and working, **pull the SIM card out**.

Within about 30 seconds you should see:

```
GSM: PPP lost IP - data link is down
GSM_TASK: ... sim=absent ... FAULT=sim_absent (Insert a SIM card into the holder)
```

| | |
|---|---|
| ✅ Pass | The device notices within 60 seconds and says the SIM is absent |
| ❌ Fail | It keeps claiming to be connected — **report this** |

**Leave it without a SIM for 5 minutes.** The device switches the GSM modem off
and on about once a minute to look for the SIM again (`power-cycling modem
(attempt 1..4)`), then every ~5 minutes (`retrying every ~5 min (device keeps
running offline)`). **The board itself must not restart** — the log keeps
counting up and never shows `NCLite ESP32-S3 Starting...` again. The phone stays
connected and the clock is kept.

| | |
|---|---|
| ✅ Pass | No restart in 5 minutes; putting the SIM back still connects |
| ❌ Fail | `Starting...` appears again — **report this** |

### 3.2 Take readings with no network

**Disconnect any phone first.** Take **three milk analyser readings** while the
SIM is out.

You should see, for each one:

```
SF: Buffered reading -> /sf/0000000001.json (buffered=1)
```

With no phone connected the device keeps the reading itself and sends it once
the network is back. **`{"command":"get_storage_info"}#` should show
`"records":3`.**

| | |
|---|---|
| ✅ Pass | Each reading is buffered, and `records` is 3 |
| ❌ Fail | `Broker offline, dropped reading` — the reading is lost, **report this** |

**Then with a phone.** Connect the phone with the SIM still out, and wait a few
seconds. The three stored readings should arrive on the phone, oldest first:

```
MQTT_SVC: Flushed /sf/0000000001.json to the app over BLE (buffered left=2)
```

Now take one more reading. It is saved first and sent straight after:

```
SF: Buffered reading -> /sf/0000000004.json (buffered=1)
MQTT_SVC: Flushed /sf/0000000004.json to the app over BLE (buffered left=0)
```

| | |
|---|---|
| ✅ Pass | All four arrive on the phone in order, and `records` is 0 |
| ❌ Fail | A reading is missing, or arrives twice |

To test step 3.3's delivery to the server instead, disconnect the phone and take
another reading before putting the SIM back. It should appear on the server after
reconnecting.

**Then at the moment the link drops.** This is the hardest moment for the device:
it does not yet know the SIM has gone. Put the SIM back and wait for the server
connection, then connect the phone.

1. Take a reading, and pull the SIM straight away.
2. Take another reading within a few seconds.
3. Keep the phone connected and wait for two minutes.

Every reading must show `SF: Buffered reading`, and each must then end up on the
server or on the phone:

| | |
|---|---|
| ✅ Pass | Each reading is on the server or the phone. `Flush ACK timeout ... retry later` is normal here |
| ❌ Fail | A reading has no `Buffered reading` line, or is in neither place — **report this** |

A reading on both the server and the phone is possible here if an acknowledgement
was lost. Note it on the result sheet: the server is expected to ignore repeats.

### 3.3 Put the SIM back

Reinsert the SIM. The device should recover by itself:

```
GSM: Power OFF sequence...
GSM: Power ON sequence...
GSM_TASK: SIM state changed: absent -> ready
GSM: APN 'airtelgprs.com' WORKED
MQTT_SVC: Connected to broker
```

The SIM is found at the next modem power cycle. The power cycle is deliberate —
the modem only looks at the SIM slot when it starts up. Every reading saved
while the SIM was out is then sent, oldest first, with `"stored":true`
(`Flushed ... buffered left=0`).

| SIM out for | Back on the server within |
|---|---|
| less than ~4 minutes (power cycles 1–4, about one a minute) | **1 to 2 minutes** |
| longer (power cycles every ~5 minutes) | **up to 6 minutes** |

A short `FAULT=no_coverage` / LED code 4 just after the SIM is found is normal —
the SIM is ready but not yet registered on the network.

| | |
|---|---|
| ✅ Pass | Back to the server within the time above, no intervention, `buffered left=0` |
| ❌ Fail | Still down after 7 minutes — **report this** |

### 3.4 Take a reading again

One more milk reading. It should buffer and flush as in step 2.2.

---

## Section 4 — Switching to WiFi (20 minutes)

Only if the site may use WiFi. Skip if the product is GSM-only.

### 4.1 Enter the WiFi details

While still on GSM, send:

```
{"command":"wifi_config","ssid":"YOUR_NETWORK","password":"YOUR_PASSWORD"}#
```

Expect `{"state":"saved"}`.

**`saved` means stored but not tested.** A wrong password will not show up
until the next step.

#### Using a phone hotspot (the usual case in the field)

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
- **New phone, or hotspot name / password changed:** send again with the new details:
  `{"command":"wifi_config","ssid":"YOUR_NETWORK","password":"YOUR_PASSWORD"}#`
- **Hotspot "connected" but nothing reaches the server:** some phones give a
  broken DNS. The device falls back to public DNS (8.8.8.8 / 1.1.1.1)
  automatically — the log shows `Fallback DNS set`.

### 4.2 Switch to WiFi

```
{"command":"set_mode","mode":"wifi"}#
```

Expect `set_mode_success` with `"mode":"wifi","cloud":"on","state":"switching"`
straight away, then over the next 30 seconds:

```
LINK_MODE: switching gsm -> wifi
LINK_MODE: stopping GSM
GSM: Power OFF complete (modem stopped answering)
WIFI_STA: Connected to AP: YOUR_NETWORK
WIFI_STA: Got IP: 192.168.1.50
MQTT_SVC: Network changed (gsm -> wifi) - restarting MQTT on the new link
MQTT_SVC: Connected to broker
```

The reply also says `"wifi":"saved"` (WiFi from 4.1 is stored). If no WiFi had
been saved, it would say `"wifi":"not_saved"`: the device still switches to
WiFi and waits for `wifi_config` — that is how the app's GSM/WiFi toggle works
(tested in 8.5).

| | |
|---|---|
| ✅ Pass | WiFi joins and the server is reached within 60 seconds |
| ❌ Fail | `Disconnected from AP` repeatedly — wrong password, or a 5 GHz network. **The device only works on 2.4 GHz.** |

### 4.3 Check it

```
{"command":"diag"}#
```

Look for `"link":"wifi"` and `"connected":true`. `{"command":"get_mode"}#`
shows `"mode":"wifi","radio":"wifi"`.

### 4.4 Take a reading over WiFi

One milk reading. Same as step 2.2 — buffered, then flushed.

### 4.5 Switch off and on again

Power the device down, wait 5 seconds, power it up.

It should come back **on WiFi**, without being told:

```
LINK_MODE: stored mode: wifi
LINK_MODE: mode: wifi
```

| | |
|---|---|
| ✅ Pass | Comes back on WiFi by itself |
| ❌ Fail | Reverts to GSM — **report this** |

### 4.6 Switch back to GSM

```
{"command":"set_mode","mode":"gsm"}#
```

Should return to GSM within 60 seconds (`switching wifi -> gsm`, then
`Connected to broker`). **Leave the device on GSM** when you
finish — that is the normal setting for a site.

---

## Section 5 — Remote firmware update (30 minutes)

Only if you have been given a firmware file and a URL for it.

### 5.1 Note the current version

```
{"command":"get_firmware_version"}#
```

Write it down.

### 5.2 Start the update

```
{"command":"fota_start","url":"<the URL you were given>"}#
```

Expect `{"state":"started"}`, then progress every 10%:

```
FOTA: {"fota":"downloading","percent":10}
FOTA: {"fota":"downloading","percent":20}
...
FOTA: {"fota":"success"}
```

**This takes 5 to 8 minutes.** Do not power the device off during it.

| | |
|---|---|
| ✅ Pass | Reaches 100% and says `success` |
| ❌ Fail | Stops partway — note the percentage and any error |

### 5.3 Check the new version

The device reboots by itself. Check:

```
{"command":"get_firmware_version"}#
```

It should be the **new** version.

| | |
|---|---|
| ✅ Pass | Version has changed, device works normally |
| ❌ Fail | Still the old version, or it will not start |

---

## Section 6 — Leave it running (overnight, optional)

Leave the device powered and connected overnight with the terminal logging.

Next morning check:

- Still says `Connected to broker`
- `{"command":"diag"}#` shows `"buffered":0`
- Free heap has not dropped much — compare with step 1.3

| | |
|---|---|
| ✅ Pass | Still connected, memory steady |
| ⚠️ Report | Memory dropped by more than 10,000 bytes |
| ❌ Fail | Disconnected and did not recover |

---

## Section 7 — Status LED (20 minutes)

In GSM mode there is no app, so the LED is how a user knows the device is
online. Check that it tells the truth in every mode.

**What the LED means:**

| LED | Meaning |
|---|---|
| **Solid ON** | Connected — GSM or WiFi up, and the server (MQTT) reachable |
| **Double blink**, pause | Connecting |
| **1–5 blinks**, long pause | Fault — count the blinks (tables below) |
| **Heartbeat** (short flash every second) | `clv4` mode — phone only, no radio |
| **5 quick blinks** | A reading was received |
| **Fast steady blink** | Firmware update — do not unplug |

A fault code shows only after the fault has lasted **40 seconds**. Before that
the LED shows "connecting". So after each step below, **wait at least 40
seconds** before judging.

| GSM blinks | Problem | WiFi blinks | Problem |
|---|---|---|---|
| 1 | Modem not responding | 1 | No WiFi saved |
| 2 | SIM missing, locked or faulty | 2 | Cannot join the router |
| 3 | No signal / weak signal | 3 | WiFi up, no internet |
| 4 | SIM barred / no coverage | | |
| 5 | No data, or server not reachable | | |

Every change of pattern is also printed in the log, for example:

```
LED: connecting
LED: connected
LED: fault, code 2
```

### 7.1 GSM connected

In GSM mode with a working SIM and antenna, power the device on.

| | |
|---|---|
| ✅ Pass | Double blink, then **solid ON** once `Connected to broker` appears |
| ❌ Fail | Never goes solid, or goes solid before the server is connected |

### 7.2 GSM faults

With the device solid ON, try each fault in turn and put it back afterwards.
Wait for solid ON again before the next one.

| Do this | Expected LED (after 40 s) | Result |
|---|---|---|
| Pull the SIM out | 2 blinks | ☐ |
| Unplug the antenna | 3 blinks (may take longer — the modem holds on to a weak signal) | ☐ |
| Fit a SIM with no data plan (optional — only if you have one) | 5 blinks | ☐ |

Putting the fault right should bring the LED back to double blink, then
solid ON.

### 7.3 A reading while connected

Take a milk analyser reading.

| | |
|---|---|
| ✅ Pass | 5 quick blinks, then back to **solid ON** |

### 7.4 WiFi

Switch to WiFi mode (Section 4).

| Do this | Expected LED |
|---|---|
| Router working | Double blink, then **solid ON** |
| Switch the router off | 2 blinks after 40 s |
| Router back on | Back to solid ON |

### 7.5 clv4 mode (phone only)

Send `{"command":"set_mode","mode":"clv4"}#`.

| | |
|---|---|
| ✅ Pass | **Heartbeat** straight away (no fault code) |

Switch back to GSM afterwards: `{"command":"set_mode","mode":"gsm"}#`.

### 7.6 Firmware update

During the update in Section 5, watch the LED.

| | |
|---|---|
| ✅ Pass | **Fast steady blink** for the whole download |

---

## Section 8 — Every command (45 minutes)

This section tries **all 35 core commands** (the 7 offline-pricing commands are tested in Section 9) the device accepts, one by one. Send
each command exactly as written (copy and paste it), compare the reply with
the "You should see" column, and tick the box.

- Send over **USB** or **BLE** — both work the same.
- Every command **ends with `#`**.
- `status_code` **0 = success**, **-1 = failure**.
- Values in replies (signal, battery %, ID) will differ on your board — check
  the **shape**, not the exact numbers.
- Do the groups **in order**. The last groups change settings; each says how to
  put things back.

The full technical detail for each command is in [commands.md](commands.md).

### 8.1 Device information

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"get_firmware_version"}#` | `{"response_message":"get_firmware_version","status_code":0,"data":"2.1.0.1003"}` — the version on the label |
| ☐ | `{"command":"ncle_get_unique_id"}#` | `"data":"AABBCCDDEEFF"` — 12 letters/numbers, different on every board. **Write it on the result sheet.** |
| ☐ | `{"command":"get_battery_status"}#` | `{"response_message":"battery",...,"data":{"pct":85,"state":"battery"}}` — note the reply name is `battery`. `0` / `no_battery` on USB power with no battery is normal |
| ☐ | `{"command":"self_diagnosis"}#` | An acknowledgement, then one line with the firmware version, hardware ID, and the connected state of MA, WM, `Printer_status` and battery |
| ☐ | `{"command":"set_rtc","datetime":"07/12/26 12:38"}#` (use today's date and time) | `"data":{"datetime":"07/12/26 12:38","source":"app"}`. Log: `Clock set from app`. The next reading has `NTP_DT` filled |
| ☐ | `{"command":"set_rtc","datetime":"hello"}#` | `status_code -1`, `bad datetime, use DD/MM/YY HH:MM` |
| ☐ | `{"command":"diag"}#` | One line with the active link (`gsm`), its SIM and signal, MQTT counters, buffer state, battery and delivery settings. Over BLE it must arrive **whole** (no `Message too long` in the log). Port settings are in `get_current_config` |

### 8.2 WiFi details

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"wifi_status"}#` | While in GSM mode: `"data":{"running":false,"provisioned":false,...}` (`true` and an `ssid` if WiFi was saved before) |
| ☐ | `{"command":"wifi_config","ssid":"YourWiFi","password":"YourPassword"}#` — use your own network | `"data":{"state":"saved"}` (saved but not tested yet, because WiFi is not running) |

Switching to WiFi is done with `set_mode` and is tested in **8.5**.

`wifi_erase` is tested in 8.7, because it removes the WiFi you just saved.

### 8.3 Meter and printer settings

First read what is set now, so you can put it back:

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"get_current_config"}#` | **Four replies** in a row: `get_ma_config`, `get_wm_config`, `get_printer_config`, then `get_current_config_success`. **Write down the MA, WM and printer values.** |

Now set each one. Use the values your meters actually need — the examples
below are common ones:

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"ma_port_config","model":1002,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` | `ma_config_success` |
| ☐ | `{"command":"wm_port_config","model":9001,"baud_rate":9600,"data_bits":8,"stop_bits":1,"parity":0,"stream":1}#` | `wm_config_success` |
| ☐ | `{"command":"printer_port_config","model":8000,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` | `printer_config_success` |
| ☐ | `{"command":"ma_port_config","model":1002,"baud_rate":1200}#` — keys missing on purpose | `ma_config_fail` — **all six settings are required** |
| ☐ | `{"command":"get_current_config"}#` | The four replies again, showing the values you just set |

`parity`: 0 none, 1 odd, 2 even. `stream`: 0 one reading at a time, 1
continuous. The printer needs `stream` too, even though it ignores it.

After setting the ports, take one reading from each meter (Section 2) to prove
they still work.

### 8.4 Printer

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"check_printer_status"}#` | `"data":"ready"` (printer connected and on) or `"data":"not_ready"` |
| ☐ | `{"command":"reprint_last_receipt"}#` **before** printing anything since power-on | `reprint_fail_no_receipt` — nothing to reprint yet |
| ☐ | `{"command":"print_receipt","data":"TEST RECEIPT 123"}#` | The printer prints **TEST RECEIPT 123** in the **small font** (same size as the offline receipt); reply `print_receipt_success` |
| ☐ | `{"command":"reprint_last_receipt"}#` | The printer prints **TEST RECEIPT 123** again; reply `reprint_success` |
| ☐ | `{"command":"print_receipt","data":"DUP TEST","uid":"test-1","printed":true}#` | **Nothing prints**; reply `print_receipt_duplicate` with `{"uid":"test-1","reason":"already_printed"}` |
| ☐ | `{"command":"print_receipt","data":"DUP TEST","uid":"test-1","printed":false}#` | Prints **DUP TEST**; reply `print_receipt_success` |

### 8.5 Mode (`set_mode`) — where readings go and which radio runs

`set_mode` is **the only delivery setting field staff use**. It has three values:

| Mode | Radio | Server | Readings go to | Flash storage |
|---|---|---|---|---|
| `gsm` *(default)* | GSM on, WiFi off | On | Server; the phone only while the server is down | On — every reading is saved first |
| `wifi` | WiFi on, GSM off | On | Server; the phone only while the server is down | On — every reading is saved first |
| `clv4` | **GSM and WiFi both off** | Off | **Phone only**, raw format | Off — **stored readings are deleted** |

The reply comes **first**; switching the radio then takes up to **30 s**
(`"state":"switching"`). If the radio is already the right one the reply says
`"state":"done"`. The mode is saved and survives a restart. MA, WM, printer and
WiFi settings are **never** changed by `set_mode`.

Start from the default. If you have changed the mode, send
`{"command":"set_mode","mode":"gsm"}#` first and wait until the LED is solid ON.

**Mode:**

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"get_mode"}#` | `"data":{"mode":"gsm","format":"mqtt","ble_data":"auto","store_forward":"app","cloud":"on","radio":"gsm"}` — the defaults |
| ☐ | `{"command":"set_mode","mode":"gsm"}#` again | `set_mode_success`, `"state":"done"` — already in that mode, nothing restarts |
| ☐ | `{"command":"wifi_erase"}#`, then `{"command":"set_mode","mode":"wifi"}#` | `set_mode_success` with `"state":"switching","wifi":"not_saved"`. Log: `switching gsm -> wifi`, GSM powers off. After 40 s the LED shows **1 blink** (no WiFi saved) |
| ☐ | `{"command":"wifi_config","ssid":"YourWiFi","password":"YourPassword"}#` | `"data":{"state":"connecting"}` — tested at once because WiFi is running. Then `wifi_connected` arrives, the log shows `Connected to broker`, LED solid ON |
| ☐ | `{"command":"set_mode","mode":"gsm"}#`, wait for solid ON, then `{"command":"set_mode","mode":"wifi"}#` | `"state":"switching","wifi":"saved"`. Log: `switching gsm -> wifi`, `Connected to broker` within ~30 s with no `wifi_config` needed. LED: solid ON |
| ☐ | **Restart the board** while in `wifi` | Comes back in `wifi`, `Free heap` ~58 KB, `Connected to broker` within ~10 s. **After that**, within ~20 s: `GSM modem was on in wifi - switching it off` → `Power OFF complete (modem stopped answering)`, or `GSM modem is off (wifi)`. ❌ Fail: no GSM line within 45 s, or `PK verify failed` / `-0x2880` before `Connected to broker` |
| ☐ | wait 30 s, then `{"command":"get_mode"}#` | `"mode":"wifi","radio":"wifi"` |
| ☐ | Take an MA reading | It reaches the **server** (MQTTX), not the phone |
| ☐ | `{"command":"set_mode","mode":"clv4"}#` | `"mode":"clv4","format":"raw","ble_data":"always","store_forward":"off","cloud":"off","state":"switching"`. Log: `MQTT stopped - clv4`, `switching wifi -> off`. **This deletes stored readings**; `cleared` says how many |
| ☐ | `{"command":"get_mode"}#` | `"mode":"clv4","cloud":"off","radio":"off"`. LED: heartbeat |
| ☐ | Take an MA reading with the phone connected | The phone gets it in **raw** format (`{"device":"ma",...}`). Log: `reading delivered to the app over BLE`. **Nothing** reaches the server |
| ☐ | **Restart the board** while in `clv4` | Comes back in `clv4` (`stored mode: off`), no GSM, no WiFi. Within ~15 s either `GSM modem is off (clv4)` or `GSM modem was on in clv4 - switching it off` followed by `Power OFF complete (modem stopped answering)` |
| ☐ | `{"command":"set_mode","mode":"gsm"}#` | `"state":"switching"`. Log: `switching off -> gsm`, `Module not responding, trying power-on` (the modem really was off), then `Connected to broker`. LED: solid ON within ~1 min |
| ☐ | Take an MA reading | It reaches the **server** again |
| ☐ | `{"command":"set_mode","mode":"xyz"}#` | `"status_code":-1,"data":"invalid mode"` |
| ☐ | Restart the board, then `{"command":"get_mode"}#` | Still `"mode":"gsm"` — the choice survives a restart |

In the first ~15 s after a restart in `clv4`, a `set_mode` may reply
`"busy - a mode switch is still running"` while the modem check runs. Send it
again a few seconds later.

**Individual settings are locked:**

The three individual delivery settings are **switched off** in the normal
firmware so field staff cannot misconfigure them. They can only be enabled by
a developer in menuconfig (`Settings access → NCLE_ADVANCED_SETTINGS`).

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"set_ble_data","mode":"always"}#` | `"response_message":"blocked","status_code":-1,"data":"individual settings disabled - use set_mode (clv4|wifi|gsm)"` |
| ☐ | `{"command":"set_store_forward","mode":"off"}#` | The same `blocked` reply |
| ☐ | In `gsm` mode: `{"command":"set_ble_format","format":"raw"}#` | `"blocked"`, `"data":"set_ble_format only available in clv4 mode"` |
| ☐ | In `clv4` mode: `{"command":"set_ble_format","format":"mqtt"}#` | `set_ble_format_success` — the phone now gets the merged format. `get_mode` still shows `"mode":"clv4"`. Switching back to `gsm`/`wifi` sets it to `mqtt` again |
| ☐ | `{"command":"get_ble_format"}#`, `{"command":"get_ble_data"}#` | Read commands always work: `"format":"mqtt"`, and `"mode":"auto","store_forward":"app"` in `gsm` |

**Stored readings:**

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"get_storage_info"}#` | `"data":{"total_bytes":...,"used_pct":0,"records":0,"capacity_left":...,"evicted":0}` — `records` is how many readings are stored; normally `0` while connected |
| ☐ | `{"command":"clear_buffer","confirm":1}#` | `"status_code":-1,"data":"confirm_required"` — `confirm` must be the word `true`, not `1` |
| ☐ | `{"command":"clear_buffer","confirm":true}#` | `"data":{"deleted":N}` — how many were removed. `get_storage_info` now shows `"records":0` |

**Do not send `set_mode` `clv4` or `set_store_forward` `off` on a board holding
readings you need.** Both delete every stored reading.

### 8.6 Development commands

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"get_cycle_timing"}#` | `"data":{"t0":...,"wm":...,"ma_rx":...,"print":...,"total":...}` in milliseconds; `-1` for a stage that has not run yet |
| ☐ | `{"command":"set_timing_debug","enable":true}#` | `"data":{"receipt_timing":true}`; extra timing lines appear in the log on the next reading |
| ☐ | `{"command":"set_timing_debug","enable":false}#` | `"data":{"receipt_timing":false}`; the extra lines stop |

### 8.7 Settings that are hard to undo — do these last

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"wifi_erase"}#` | Success. `wifi_status` now shows `"provisioned":false` |
| ☐ | `{"command":"reset_config"}#` | `reset_config_success`. `get_current_config` shows the factory port settings. **WiFi and the mode (`set_mode`) are not changed** |

After `reset_config`, **set the ports back** to the values you wrote down in
8.3, and take one reading from each meter.

### 8.8 Firmware update commands

`fota_start` is tested in **Section 5**. The others:

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"fota_start"}#` — no `url` on purpose | `"status_code":-1,"data":"missing url"` — refused safely |
| ☐ | `{"command":"fota_rollback"}#` **only after Section 5** | `"data":{"state":"rolling_back"}`, then the device reboots into the previous firmware — check with `get_firmware_version`. On a board that was never updated: `"data":"no_previous_firmware"` |
| ☐ | `{"command":"ota_status"}#` | `"data":{"state":0,"pct":0,"recv":0,"total":0}` — all zero when no update is running |
| ☐ | `{"command":"ota_abort"}#` | `"response_message":"ota_abort","status_code":0` — nothing happens, there is no update to cancel |

`ota_begin`, `ota_write` and `ota_end` send a new firmware **over BLE** in
hundreds of pieces. They cannot be typed by hand — test them only with the
Nitara app's BLE update feature, if the app has it. Otherwise mark N/A.

### 8.9 Commands from the server (MQTT)

Six commands are **refused when they come from the server**, because each one
could cut the device off from the cloud. If you can send commands from the
server side, send this one on `clv4/<device-id>/cmd`:

```
{"command":"set_mode","mode":"clv4"}
```

| ✓ | Expect |
|---|---|
| ☐ | `command_not_allowed_remotely` — and the device **stays** in GSM mode |

The six are: `wifi_config`, `wifi_erase`, `reset_config`, `set_ble_data`,
`set_store_forward`, `set_mode`. Everything else, including `get_mode`, works
from the server.

### 8.10 Mistakes

The device must answer mistakes clearly, not hang:

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"hello"}#` | `undefined_command` |
| ☐ | `{"cmd":"diag"}#` | `command_not_found` — the key must be `command` |
| ☐ | `{"command":"diag"#` — missing `}` | `invalid_json_string` |
| ☐ | `{"command":"set_link_mode","mode":"wifi"}#` | `undefined_command` — **removed**; use `set_mode` |
| ☐ | `{"command":"apn_config","apn":"airtelgprs.com"}#` | `undefined_command` — **this command does not exist yet**, even though some GSM error messages mention it. The APN is found automatically |

### 8.11 Put everything back

Before the board leaves the bench, confirm:

| ✓ | Send | Must show |
|---|---|---|
| ☐ | `{"command":"get_mode"}#` | `"mode":"gsm","cloud":"on","radio":"gsm"` |
| ☐ | `{"command":"get_current_config"}#` | the port settings the site needs |
| ☐ | `{"command":"get_storage_info"}#` | `0` stored |

---

## Section 9 — Offline pricing and printing (25 minutes)

This is the **standalone** feature: when the board has **no server connection and no app**, it prices the milk and
prints the receipt **by itself**. You do not need the server or the phone for this section — in fact
you must be **offline**, because when the board is connected the reading goes to the server instead
and nothing prints locally.

**You need:** the analyser + weighing machine (or their simulators) and the thermal printer.

**Analyser model commands used in this section** — copy the one you need. The baud
rate must be the **same as the simulator's** MA baud (1200 below):

| Model | Command |
|---|---|
| 1001 (labeled slip, has its own rate) | `{"command":"ma_port_config","model":1001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` |
| 2001 (FAT + SNF, no own rate) | `{"command":"ma_port_config","model":2001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` |
| 2002 (FAT only) | `{"command":"ma_port_config","model":2002,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` |

### 9.1 Go offline

Make the board lose the server, and make sure the phone app is **not** connected. The easiest way:

- in `gsm` mode: **take the SIM out** (or unscrew the antenna), or
- in `wifi` mode: turn the hotspot / router **off**, or
- switch to `clv4` (`{"command":"set_mode","mode":"clv4"}#`) — no radio at all.

Confirm:

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"diag"}#` | `"mqtt":{"connected":false,...}` |

If `"connected":true`, you are online — the reading goes to the server and nothing prints locally.

### 9.2 Send the pricing setup (once)

| ✓ | Send | You should see |
|---|---|---|
| ☐ | `{"command":"rate_chart_config","milkPriceId":123,"baseRate":40,"idealFat":4.0,"idealSNF":8.5,"fatExceedRate":0.30,"fatDecreaseRate":0.40,"snfExceedRate":0.20,"snfDecreaseRate":0.25,"fatConditionalRate":0.15,"snfConditionalRate":0.15}#` | `status_code:0` |
| ☐ | `{"command":"set_wm_calibration","factor":1.0,"unit":"ltr","density":1.03}#` | `factor:1.000, unit:ltr, density:1.030` |
| ☐ | `{"command":"set_local_config","dairy_name":"NITARA DEMO","center_name":"PEERNAGAR","role":"vlc"}#` | `role:vlc` |
| ☐ | `{"command":"get_rate_config"}#` | the chart + `calibration`, `unit`, `density` |

### 9.3 A normal reading prices and prints

| ✓ | Do | Expect in the log / on the slip |
|---|---|---|
| ☐ | Send `{"command":"ma_port_config","model":1001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` | `ma_config_success` |
| ☐ | Simulator: send a weight (e.g. `0022.85Kg`), **then** a 1001 reading | log `LOCAL-PRICE model=1001 ... src=chart RATE=.. AMOUNT=..` |
| ☐ | | a **full receipt** prints — no freeze, no restart |
| ☐ | | `Amount = Rate × Qty` |

### 9.4 Quantity unit (kg ↔ litre)

| ✓ | Send, then take a reading | You should see on the slip |
|---|---|---|
| ☐ | `{"command":"set_wm_calibration","unit":"kg"}#` | `Qty: X.XXKg` |
| ☐ | `{"command":"set_wm_calibration","unit":"ltr"}#` | `Qty: X.XXL` |

The number stays the same; only the label changes.

### 9.5 Qty / Quantity by role

| ✓ | Send, then take a reading | Slip label |
|---|---|---|
| ☐ | `{"command":"set_local_config","role":"vlc"}#` | `Qty:` |
| ☐ | `{"command":"set_local_config","role":"mcc"}#` | `Quantity:` |

### 9.6 No weight → still prints

Simulator: send a 1001 reading with **no** weight before it (wait 5 s after any weight).

| ✓ | Expect |
|---|---|
| ☐ | slip prints with `Qty: 0.00` and `Amount: 0.00Rs` (proves the box is alive — a missing weight is not a dead box) |

### 9.7 Negative weight warning

Put a negative value on the scale (or simulate `-0005.25Kg`).

| ✓ | Expect in the log |
|---|---|
| ☐ | `WM weight negative (...) - scale not tared` — **once**, not repeated. A positive weight after clears it. |

### 9.8 Wrong model / corrupt data is dropped

| ✓ | Do | Expect in the log |
|---|---|---|
| ☐ | Send `{"command":"ma_port_config","model":1001,"baud_rate":9600,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` (wrong baud — the simulator stays at 1200), then send a 1001 reading | `UNPARSEABLE (no FAT ...)` and `not buffered` — garbage is not stored and not printed |
| ☐ | Send `{"command":"ma_port_config","model":1001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#` to put it back | `ma_config_success` |

### 9.9 Reject (bad milk)

| ✓ | Send, then take a reading | Expect |
|---|---|---|
| ☐ | `{"command":"set_reject_threshold","fat":8.0,"snf":10.0}#` then a normal reading | slip shows `*** REJECTED ***` and `Amount: 0.00Rs` |
| ☐ | `{"command":"set_reject_threshold","fat":3.0,"snf":6.0}#` | reset to normal |

### 9.10 Rate source — chart / analyser / N/A

| ✓ | Do | Expect |
|---|---|---|
| ☐ | Chart set (9.2), model 1001: send a 1001 reading | `src=chart`, calculated Rate/Amount |
| ☐ | Send `{"command":"clear_rate_config"}#`, then a 1001 reading (has its own rate) | `src=analyser`, the analyser's rate × qty |
| ☐ | Send `{"command":"ma_port_config","model":2001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#`, then a 2001 reading (no own rate) | `src=N/A`, slip shows `Rate: N/A  Amount: N/A` |
| ☐ | Re-send the `rate_chart_config` command from 9.2 | back to `src=chart` |

> No printer on the bench? The board also **dumps the receipt into the log** after every print:
> look for `---- RECEIPT (what the printer prints) ----` — you can read the whole slip there.

### 9.11 Reading ID (`uid`) and `printed` flag — no double slips

Every milk reading carries a unique `uid` and a `printed` flag. `printed:true` means the
board already printed the slip itself, so nobody should print it again. Watch the server
side on MQTT: subscribe to `clv4/<id>/data` (e.g. `clv4/44bd8d6a12d6/data`; the id is in
the boot log line `MQTT_SVC: Device id=...`).

| ✓ | Do | Expect |
|---|---|---|
| ☐ | Offline (9.1). Send `{"command":"ma_port_config","model":1001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#`, then a 1001 reading | Slip prints. Log: `MA stamp: stored=true ... uid=<id>-<random>-00000001` |
| ☐ | Still offline. Send `{"command":"ma_port_config","model":2002,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#`, then a 2002 reading (e.g. `4.10`) | **No slip** (`NOT PRICED - model sends no SNF`). Log: `uid=...-00000002` |
| ☐ | Go back online (SIM in, phone app disconnected) — wait for `Connected to broker` | Both readings arrive on `clv4/<id>/data`: the 1001 one with `"printed":true`, the 2002 one with **`"printed":false`**, different `uid`s, both `"stored":true` |
| ☐ | Online. Send `{"command":"ma_port_config","model":1001,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#`, then one more 1001 reading | `"stored":false`, `"printed":false`, the board prints **nothing** itself |
| ☐ | Send `{"command":"print_receipt","data":"Test","uid":"test-1","printed":true}#` | `print_receipt_duplicate`, `{"uid":"test-1","reason":"already_printed"}` — **nothing prints** |
| ☐ | Send `{"command":"print_receipt","data":"Test","uid":"test-1","printed":false}#` | `print_receipt_success`, "Test" prints |

> The `uid` counter starts again at `00000001` after a restart, but the random middle part
> changes, so a `uid` never repeats.
>
> If the server sends `print_receipt` **without** a `printed` field for a reading that came
> in with `"printed":true`, the board prints it again — that is a server/app issue (it must
> skip those readings or pass `"printed":true`), not a board fault.

---

## Section 10 — FatoCare analyser, model 3006 (15 minutes)

The FatoCare India LactoSure Eco reports **six** values instead of the usual
FAT/SNF. This section checks they are read correctly, print on the offline slip,
and do not change the slip of any other analyser.

Keep the board **offline** as in 9.1 (no server, no phone connected), so it
prints the slip itself.

### 10.1 Six values read from the frame

Set the model:

```
{"command":"ma_port_config","model":3006,"baud_rate":9600,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#
```

> ⚠️ **Match the baud rate on both sides.** If the simulator sends at 1200 while the
> board listens at 9600, **nothing decodes**. Set the simulator's MA baud to the
> same value, reconnect, then send.

Send the frame `(04400770253009000280311808038)`. In the log:

```
local_price: LOCAL-EXTRACT model=3006 FAT=4.40 SNF=7.70 CLR=25.30 WATER=9.00 PROT=2.80 TEMP=31.18 ...
```

The frame is **six 4-digit numbers ÷ 100** in this order — **FAT, SNF, CLR, Water%,
Protein%, Temp** — then a 5-digit checksum (the sum of the six; ignored). Here:
`0440 0770 2530 0900 0280 3118` → 4.40, 7.70, 25.30, 9.00, 2.80, 31.18, and the
checksum `08038 = 440+770+2530+900+280+3118`.

| | |
|---|---|
| ✅ Pass | All six values in `LOCAL-EXTRACT` match the frame |
| ❌ Fail | No `LOCAL-EXTRACT` line (usually a baud mismatch), or the numbers are wrong |

### 10.2 The 3006 slip prints the six values

The slip from 10.1 has two **extra** rows:

```
CLR: 25.30        Water: 9.00%
Protein: 2.80%    Temp: 31.18
```

| | |
|---|---|
| ✅ Pass | The CLR/Water and Protein/Temp rows appear on the 3006 slip |
| ❌ Fail | Rows missing |

> No printer on the bench? Read the slip in the log after
> `---- RECEIPT (what the printer prints) ----`.

### 10.3 Other analysers unchanged

Set a labeled model and take a reading (baud = the simulator's MA baud):

```
{"command":"ma_port_config","model":1004,"baud_rate":1200,"data_bits":8,"stop_bits":1,"parity":0,"stream":0}#
```

Its slip must look **exactly as before** — **no** CLR/Water/Protein/Temp rows. The
extra rows are for 3006 only.

| | |
|---|---|
| ✅ Pass | The 1001–1004 slip has no extra rows |
| ❌ Fail | Extra rows on a labeled slip |

### 10.4 App print and board print use the same font

The slip the **app** prints (online) uses the **same small font** as the slip the
**board** prints (offline). Print one of each and compare.

1. Board slip — any offline reading from 10.1 or 10.3.
2. App slip — connect the app and send `{"command":"print_receipt","data":"Test"}#`.

| | |
|---|---|
| ✅ Pass | Both slips are the same small size (Font B) |
| ❌ Fail | The app slip is noticeably **larger** than the board slip |

> Only the **font size** is shared — the app's text and fields print exactly as it sends them.

When done, set the analyser back to the model actually fitted (`ma_port_config`).

---

## Result sheet

Board serial number: ______________  Date: ____________

Tester: ______________

| Section | Result | Notes |
|---|---|---|
| 1.1 Starts | ☐ Pass ☐ Fail | Version: __________ |
| 1.2 All modules | ☐ Pass ☐ Fail | |
| 1.3 Memory | ☐ Pass ☐ Check | Free heap: __________ |
| 1.4 Six stages | ☐ Pass ☐ Fail | Failed stage: ______ |
| 1.4 GSM status on BLE | ☐ Pass ☐ Fail ☐ N/A | rssi / bars: ______ |
| 1.5 Reaches server | ☐ Pass ☐ Fail | |
| 2.1 Weighing machine | ☐ Pass ☐ Fail | |
| 2.2 Milk analyser | ☐ Pass ☐ Fail | |
| 2.3 Printer | ☐ Pass ☐ Fail | |
| 2.4 Battery | ☐ Pass ☐ Fail | |
| BLE connects 5 times, no GATT 133 | ☐ Pass ☐ Fail | |
| 2.2 Reading has `stored` + `NTP_DT`; weight does not carry over | ☐ Pass ☐ Fail | |
| 8.1 `set_rtc` sets the time | ☐ Pass ☐ Fail | |
| 3.1 Notices SIM removed | ☐ Pass ☐ Fail | |
| 3.2 Readings stored, none lost | ☐ Pass ☐ Fail | |
| 3.3 Recovers on SIM back | ☐ Pass ☐ Fail | Took: ______ sec |
| 4.2 Switches to WiFi | ☐ Pass ☐ Fail ☐ N/A | |
| 4.5 Remembers after reboot | ☐ Pass ☐ Fail ☐ N/A | |
| 5.2 Firmware update | ☐ Pass ☐ Fail ☐ N/A | |
| 6 Overnight | ☐ Pass ☐ Fail ☐ N/A | |
| 7.1 LED solid ON when connected | ☐ Pass ☐ Fail | |
| 7.2 LED fault codes (SIM / antenna / data) | ☐ Pass ☐ Fail | Wrong code: ______ |
| 7.3 LED reading blink | ☐ Pass ☐ Fail | |
| 7.4 LED in WiFi mode | ☐ Pass ☐ Fail ☐ N/A | |
| 7.5 LED heartbeat in clv4 mode | ☐ Pass ☐ Fail | |
| 7.6 LED during update | ☐ Pass ☐ Fail ☐ N/A | |
| 8.5 set_mode gsm / wifi / clv4 switching | ☐ Pass ☐ Fail | |
| 8.5 clv4 restart: modem stays off | ☐ Pass ☐ Fail | |
| 8.5 Individual settings blocked | ☐ Pass ☐ Fail | |
| 8 All commands (8.1–8.11) | ☐ Pass ☐ Fail | Failed commands: ______ |
| 9.11 uid + printed flag, duplicate print refused | ☐ Pass ☐ Fail | |
| 10.1 FatoCare 3006: six values read | ☐ Pass ☐ Fail | |
| 10.2 FatoCare 3006: slip has the extra rows | ☐ Pass ☐ Fail | |
| 10.3 Other analysers' slips unchanged | ☐ Pass ☐ Fail | |
| 10.4 App print = board print font | ☐ Pass ☐ Fail | |
| Device ID (8.1) | | ______________ |

---

## If something fails

**Send the log.** The terminal output is what identifies the problem — a
description of the symptom usually is not enough. Copy everything from
power-up to the failure.

**Note the board serial number** so the fault can be traced to a specific
unit.

**The six-stage check names the fix.** If a stage fails it prints what to
check underneath. Try that first.

---

## Things that look wrong but are not

**`GSM: Module not responding, trying power-on...`** at startup — normal. The
modem is off when the board powers up, so the device turns it on. Takes about
20 seconds.

**`New firmware image ... Self-clean: cleared N stored reading(s)`** on the
first start after a new firmware (USB flash or remote update) — normal. A new
firmware **always** puts the mode back to `gsm` — even from `wifi` (log:
`Self-clean: radio wifi -> gsm`) — and deletes stored readings. It does not
happen on an ordinary restart: a restart keeps the mode. **Make sure stored
readings have been sent (`get_storage_info` shows 0) before updating.**

**`WM_UART: N junk bytes removed ... - check the WM baud rate`** — the
weighing machine is sending at a different speed from the one set. Check the
WM `baud_rate` in `wm_port_config`. A few junk bytes while the scale is
switched on or the cable is plugged in are also normal.

**`Certificate validated`** repeatedly during a firmware update — normal. Each
piece of the download opens a fresh secure connection.

**`Battery: 0mV (0%)`** / `Charge state: no_battery` on USB power — normal if no battery is fitted.

**`OTA partition already valid (state=-1)`** — normal. It means the firmware
has confirmed itself as working.

**The LED double-blinks for a minute or two after power-on** — normal. It is
connecting. A fault code only appears once a problem has lasted 40 seconds.

**A pause of up to 2 minutes before the network comes up** — normal on a SIM
the device has not seen before. It tries several network settings in turn.
Afterwards it remembers the one that worked and connects in about 6 seconds.
