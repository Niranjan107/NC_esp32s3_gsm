# Spec — Standalone Local Pricing & Printing

> Status: **DRAFT for review** (2026-11-30). No code until approved.
> Goal: the connector prices milk and prints the receipt **on its own — no phone, no server** —
> so it is a clean, standalone, sellable product.
> Working notes + rationale: `docs/superpowers/plans/standalone-local-pricing-WORKING.md`.

---

## 1. When the connector does it (activation rule)

The connector prices + prints locally **only when the cloud (MQTT) is disconnected AND no app (BLE) is
connected** — i.e. `!mqtt_connected && !ble_connected`. This is based on the **MQTT-connected state, NOT
the WiFi link state**, so it correctly covers "WiFi up but broker unreachable" too (the server can't get
the reading → can't send a print command → box must print so the farmer still gets a receipt).

**HOOK LOCATION (smart move):** the firmware already merges WM weight into the MA reading
(`wm_capture_merge_into_ma`) into ONE combined reading `{"device":"ma","wm":"<weight>","data":"<MA
receipt>","model":...}` just before it is stored in flash (store-and-forward). The local-print feature
hooks **right there** — operating on that single merged reading — so there is no separate WM/MA handling
and it reuses the existing store path. Fires only when offline.

```
single merged reading ready to store → MQTT connected OR BLE app connected?
    YES → work as today (store/send; server/app prices + prints). Box stays quiet.
    NO  → LOCAL MODE: from this one reading → extract (data→fat/snf/qty, wm→weight) → price →
          print → store the printed record
```

Confirmed trigger table:
| WiFi | Cloud (MQTT) | App (BLE) | Local print? |
|---|---|---|---|
| down | down | none | ✅ yes |
| — | — | connected | ❌ no (app handles it) |
| up | up | none | ❌ no (server handles it) |
| up | **down** | none | ✅ **yes** (broker down → server can't; farmer still needs a receipt) |

- No double-printing (box only acts when nobody else will).
- The reading is still **store-and-forward buffered**; it syncs to the server when connectivity returns.
- Firmware already tracks both states (`mqtt_connected`, BLE connected — seen in `diag`).

## 2. Settings in flash — TWO separate commands (kept as independent features)

Calibration and rate setting are **separate features** with **different sources**, so they are two
separate commands, each saved to its own NVS, loaded at boot. `wm_port_config` stays **unchanged**.
- **Calibration** originates in the **app** (Sample Test / WM calibration) → app → connector.
- **Rate config** originates on the **server** → downloaded to app → app → connector.
Different origins + different update times (calibration at setup, rate config at login/price change) =
keep them independent.

**2a. WM calibration (the WM factor)** — set during the WM Sample Test / calibration step:
```json
{ "command": "set_wm_calibration", "factor": 1.03 }
```
- `factor` (float) → connector computes `weight = WM reading ÷ factor`.
- Default **1.0**; `0.0` treated as **1.0** (never ÷0).
- Response: `{"response_message":"wm_calibration_success","status_code":0}`.

**2b. Rate chart** — the app team's **actual** command `rate_chart_config` (received 2026-11-30), with
SEPARATE FAT/SNF rates. Full field list + formula in §7:
```json
{ "command": "rate_chart_config", "milkPriceId":123, "milkPriceGuid":"...",
  "createdTimeStamp":"2026-11-30T10:15:00", "baseRate":40.0, "idealFat":4.0, "idealSNF":8.5,
  "fatExceedRate":0.30, "fatDecreaseRate":0.40, "snfExceedRate":0.20, "snfDecreaseRate":0.25,
  "fatConditionalRate":0.15, "snfConditionalRate":0.15 }
```
- Saved to its own NVS, re-fetched only when `milkPriceId`/`milkPriceGuid`/`createdTimeStamp` change.
- Response: `{"response_message":"rate_chart_config_success","status_code":0}`.

**2c. Receipt-identity + threshold** — NOT part of `rate_chart_config`. ⏳ Still to confirm with the app
team whether these ride in `rate_chart_config`, in a separate command, or are set once at provisioning:
`threshold.fat`/`threshold.snf` (min only, default 3.0/6.0), `mcc`, `vlcc`, `role` (vlc/mcc),
`dairy_name` (default "Nitara"), and `pricing_mode` (local vs analyser, default local).

Defaults on a fresh box: calibration `1.0`; `pricing_mode=local`; `threshold fat=3 snf=6`; rate chart
empty (no local pricing until a chart arrives); mcc/vlcc empty; dairy_name `Nitara`.

## 3. Processing pipeline (LOCAL MODE, per reading)

```
raw MA data
  │
  1. identify model  (existing framing: TIMEOUT 1xxx/2xxx, PARENTHESES 3xxx, NEWLINE 4xxx, binary 5xxx)
  2. EXTRACT fat, snf, qty, and (if present) milk type / farmer code / rate / amount   ← Layer A, per model
  3. CALIBRATE weight:  qty = WM reading ÷ calibration   (0.0 → 1.0; raw weight if no WM)
  4. MILK TYPE:  use MA's type; else infer from fat/snf (§6)
  5. PRICE (if pricing_mode=local):  reject-check + rate + amount   ← Layer B (§7)
     (if pricing_mode=analyser:  reuse the MA's own rate/amount)
  6. BUILD receipt (§8) and PRINT
  7. STORE the printed (priced) record in the SF buffer for later sync (stored:true)
```

## 4. Extraction (Layer A) — 20 models → ~5 families — VERIFIED

| Family | Models | Format | Status |
|---|---|---|---|
| A. Labeled receipt | 1001–1004, 5001 | `FAT: 6.36%  SNF: 8.4% ... Quantity: 7.86 ...` | verified |
| B. Dot-leader labeled | 2001 | `Fat......6.6%` | verified |
| C. Direct value | 2002 | the number itself (`6.35`) | verified |
| D. Delimited / `#` sep | 2003, 2004, 2005, 4003 | `|F07.20|S08.40|` / `#06.40 08.20 ...` | verified |
| E. Parenthesis digit-chunks ÷100 | 3001, 3002, 3003, 3004, 3005 | `(0630 0440 ...)` 4-digit ÷100 | verified |
| F. Short / fixed-width prefixed | 4001, 4002, 4750 | `%0480` / `A000555.55...` | verified |
| G. Binary | 5002 | bit-marker binary frame | already parsed in firmware |

Labeled models (A/B) carry everything (codes, name, milk type, qty, rate/amount). Encoded models (D/E/F)
carry only fat/snf(/clr) → the box fills the rest (milk type inferred, `Code: General`, no date unless NTP).

### Confirmed extraction rules — AUTHORITATIVE (VERIFIED)

**Sources, by confidence:**
1. **User-confirmed Excel** (`docs/reference/Milk_Analyzer_Configuration_16_Models.xlsx`, Notes sheet:
   *"Models 1–16 reviewed and confirmed by the user"*) — the 16 models 1001–4003. **HIGH confidence.**
2. **Azure wiki** `../nitara_wiki/Nc-simulator-data-formats.md` — adds **3005, 4750, 5001, 5002**
   (not in FigJam/Excel). MEDIUM confidence (simulator doc). Accepted into v1 per user (2026-11-30).

⚠️ **Baud rate = the Excel's "Baud Rate" column, NOT the config name.** Config names mislead:
`Fatocare-N-1-2400`→**9600** (2003), `Indiz-C-2-2400`→**9600** (4002), `Fatocare-N-2-2400`→**9600** (4003).
Port config (baud/bits/stop/parity) comes from the app's `ma_port_config`, not from parsing the name.

**A. Receipts (labeled text) — find label, read value:**
- **1001 / 1002 / 1003** (same receipt): `FAT:` (2dec) `SNF:` (1dec) `Quantity:` (2dec) `Rate (Rs.):`
  `Amount:` `CLR:` (1dec) `Milk Type:` (Mix/Cow/Buffalo) `Code: <short> <long>` (farmer=short) `Shift:`(M/E).
- **1004** shorter, no MCC/VLCC/CLR/shift; spaces around colon: `FAT :  4.6` `SNF :  7.1` `Quantity : ..`
  `Code : 0011` `Milk Type :` `Rate(Rs.) :` `Amount :` (FAT/SNF 1dec). Sample qty/rate/amount may be `.....`
- **5001 STIPL** (wiki): `FAT : 6.5  %` `SNF : 9.0  %` `QTY : 1.78 Lit.` `RATE Rs. 57.41` `AMOUNT Rs. 102.19`
  `CODE: 23 22 -MIX` (two codes + type), date `05/03/26(E)` (shift in brackets). Code 0000 = `CODE:  0  0`.

**B. Dot-leader labeled — `Label....value`:**
- **2001 Kurien**: `Fat......6.6%` `SNF......8.9%` + Density/Protein/Lactose/Salts/Added water/Freezing
  point/pH/Conductivity/Temp. No qty/rate in text → qty from WM.

**C. Direct value (qty from WM):**
- **2002 REIL**: whole payload = FAT % (2dec), e.g. `6.35`. FAT only.

**D. Delimited / `#` space-separated (qty from WM):**
- **2003 FatoCare LactoSure**: split `|`; field = LETTER+number: `F`=FAT `S`=SNF `C`=CLR `P`=protein
  `L`=lactose `s`=salts `W`=water `T`=temp. Match the alphabet, read the number. `F07.20`→7.20, `S08.40`→8.40.
- **2004 Essae**: `#` then space-sep. FAT=1st, SNF=2nd, **C=3rd**, **T=7th**. `#06.40 08.20 26.00 ... 29.08 ..`
  → FAT 6.40, SNF 8.20, CLR 26.00, T 29.08. `00.00` may be 0 or N/A.
- **2005 Lactoscan**: `#` then 2 values. FAT=1st, SNF=2nd. `#13.10 05.30` → FAT 13.10, SNF 5.30.
- **4003 Solar Powered**: `#` then space-sep. FAT=1st, SNF=2nd, CLR=3rd, **Water=8th**, **T=7th**.
  `#02.10 08.40 30.41 ...` → FAT 2.10, SNF 8.40, CLR 30.41.

**E. Parenthesis digit-chunks ÷100** — inside `( )`, each parameter = 4 digits ÷ 100, in order:
- **3001 Akashganga**: F, S, CLR, [unknown/keep], Water, Protein, Lactose, Salts, then Fp = `NNNN`+`M`
  (`M`=negative, ÷1000; `0227M`→ -0.227). `(0630 0440 1090 ...)` → FAT 6.30, SNF 4.40, CLR 10.90.
- **3002 Ekomilk Ultra Pro**: FAT, SNF, Density, Water, Lactose, Protein, [remaining=keep as-is].
- **3003 IndiZ**: FAT, SNF, Density, Water, then zeros. `(0488 0762 2494 1913 0...)`→ FAT 4.88, SNF 7.62.
- **3004 Prompt iSmart**: FAT, SNF, Density, Water, then zeros. `(0762 0883 2748 0...)`→ FAT 7.62, SNF 8.83.
- **3005 ESSAE Plus** (wiki): FAT, SNF, CLR (÷100, 4 digits each) then zeros. `(0430 0770 2510 0...)`
  → FAT 4.30, SNF 7.70, CLR 25.10. **Quirk: skip the standby frame** (e.g. `(0060000...9960)`) — only
  parse real readings. Repeats every 500 ms (continuous).
- Rule: for **E**, FAT = 1st 4 digits ÷100, SNF = 2nd 4 digits ÷100 (all five models). `0000` may be 0/N/A.

**F. Short / fixed-width prefixed (NEWLINE):**
- **4001 Fatomatic / 4002 Indiz Milkofat**: `%` + FAT×100 (4 digits) — FAT only. `%0480`→4.80.
- **4750 Expert Pro Plus DPS** (wiki): `A` + farmer(4) + qty(5) + FAT(5) + SNF(5) + rate(5) + amount(7),
  **fixed-width, no separators**. `A000555.5503.2008.5031.511750.38` → farmer 0005, qty 55.55, FAT 3.20,
  SNF 8.50 (ignore its rate/amount — re-price locally). Code 0000 frame has code `0000`.

**G. Binary:** **5002 AccuMilk Tricom** (wiki) — bit-marker binary frame (units digit has `0x80` set,
decimal point after it), frame repeated 3×. Gives farmer, FAT, SNF, qty (ignore its rate/amount).
**Already parsed in firmware** — reuse.

**Summary: all 20 extractable.** 16 from the confirmed Excel (1001–4003), + 3005/4750/5001/5002 from the
wiki. No undefined models remain for v1.

> ⚠️ Sample-value sanity note: the 3001/3002 sample frames decode to non-physical values (SNF 4.40 / 1.78)
> — those captured samples are idle/test frames, not the rule being wrong. 3003/3004 decode to real milk
> values, confirming the 4-digit-chunk family. Treat such frames at runtime with the reject threshold.

### 4b. Field precedence — REUSE the analyser's header fields, don't blank them

The labeled receipts (**1001–1003**, and **5001**) already print MCC, VLCC, farmer code, date, time,
shift, SSCounter and milk type. **The box must parse and reuse those**, not overwrite them with
flash/NTP/placeholder values. Fall back **only for fields the receipt does not carry** (e.g. 1004 is a
short receipt; all encoded models carry only FAT/SNF/CLR).

**Rule: for each field, take the analyser's value if present; otherwise fall back.**

| Field | 1st choice (if receipt has it) | Fallback (receipt lacks it) |
|---|---|---|
| MCC / VLCC code | **from receipt** | flash setting (role bundle) |
| Farmer code | **from receipt** (`Code:` short part) | `General` |
| Date / Time | **from receipt** | NTP (this power session); else `----` |
| Shift | **from receipt** (`Shift: M/A/E`) | derived from NTP time; else `----` |
| SSCounter | **from receipt** | box's own per-shift counter |
| Milk Type | **from receipt** (`Milk Type:`) | inferred from FAT/SNF (§6) |
| FAT / SNF / CLR | extracted (§4) | — (required; reject if absent) |
| Quantity | **from receipt** if present | from WM (calibrated) |
| **Rate / Amount** | **always box-recomputed** (local rate chart, §7) | — |

Only **Rate** and **Amount** are always recomputed locally (that is the whole point of standalone
pricing). Everything else prefers the analyser's own value so the receipt reads identically to the
server/app path. The precedence applies field-by-field, so a partial receipt (1004) just falls back on
the few fields it omits. NTP (§5) and milk-type inference (§6) are therefore **fallbacks, not defaults**.

## 5. Date / Time / Shift (NTP, session-held) — FALLBACK only

Used **only when the analyser receipt does not already carry date/time/shift** (see §4b). Labeled models
1001–1003 / 5001 supply their own — use those; NTP is for encoded models (and 1004).

- On power-on, if WiFi is available, sync time from **NTP**; the ESP32 system clock then holds it for the
  rest of that power session (even if WiFi later drops). No RTC chip.
- If NTP never succeeded this session → print **`----`** in the Date and Time fields (keep the line,
  don't drop it), so the layout stays consistent.
- Shift from the time, shown as a single-letter alias: **Morning 04:00–11:59 = `M` · Afternoon
  12:00–15:00 = `A` · Evening 15:01–03:59 (next day) = `E`**. No NTP → shift prints `----` (same as Date/Time).
- Reboot clears the clock → re-sync on next WiFi.

## 6. Milk type inference (when MA sends none) — FALLBACK only

| Milk Type | FAT (%) | SNF (%) |
|---|---|---|
| Cow | 3.00 – 5.99 | 8.50 – 9.50 |
| Buffalo | 6.00 – 7.00 | 8.50 – 10.50 |
| Mix | anything else | anything else |

Boundary: FAT < 6.00 = Cow, FAT ≥ 6.00 = Buffalo (5.99 Cow, 6.00 Buffalo).

## 7. Pricing (Layer B) — one rate chart per user

**Command `rate_chart_config`** (from server→app→connector; exact app-team format, 2026-11-30):
```json
{
  "command": "rate_chart_config",
  "milkPriceId": 123,
  "milkPriceGuid": "price-guid-from-server",
  "createdTimeStamp": "2026-11-30T10:15:00",
  "baseRate": 40.0,
  "idealFat": 4.0,
  "idealSNF": 8.5,
  "fatExceedRate": 0.30,  "fatDecreaseRate": 0.40,
  "snfExceedRate": 0.20,  "snfDecreaseRate": 0.25,
  "fatConditionalRate": 0.15, "snfConditionalRate": 0.15
}
```
Stored in NVS. Re-fetch/replace only when `milkPriceId` / `milkPriceGuid` / `createdTimeStamp` change.

**SEPARATE FAT and SNF rates** (updated — earlier spec shared one `exceed`/`decrease`/`conditional`):
```
fatDiff = (fat − idealFat) × 10
snfDiff = (snf − idealSNF) × 10
if fat < idealFat AND snf > idealSNF:                       // conditional case
    fatRate = fatDiff × fatConditionalRate
    snfRate = snfDiff × snfConditionalRate
else:
    fatRate = fatDiff × (fatExceedRate   if fatDiff ≥ 0 else fatDecreaseRate)
    snfRate = snfDiff × (snfExceedRate   if snfDiff ≥ 0 else snfDecreaseRate)
finalRate = | baseRate + fatRate + snfRate |
amount    = finalRate × | quantity |
```
Worked example (reading FAT 5.50, SNF 8.40, qty 10.00 with the JSON above):
fatDiff=15.0, snfDiff=−1.0 → else branch → fatRate=15.0×0.30=4.50, snfRate=−1.0×0.25=−0.25 →
finalRate=|40+4.50−0.25|=**44.25**, amount=**442.50**. (The analyser's own receipt showed 45.00/450.00
because it used a *different* chart — standalone mode uses OUR chart, so a difference is expected.)

One chart for all milk types/shifts. ⚠️ Confirm the exact conditional arithmetic against the app's
pricing code before coding (paisa parity).

**Rejection:** reject only when **fat < threshold.fat AND snf < threshold.snf** (both below). Default
min 3.0 / 6.0; no cow/buffalo split. No threshold set → nothing rejected. **Rejected milk is saved
(flagged) but NOT printed.**

## 8. Receipt format

Match the app's "Milk Collection Receipt" layout (from the provided sample). Fixed-width thermal
printer at **32 chars/line** (DECIDED — start here, print one real receipt, then widen/realign if it
looks cramped). Centered headers, two-column rows for paired fields. NOTE: at 32 chars some two-column
pairs (e.g. `Date … Time`, `Rate … Amount`) may be tight and might need to **stack one-per-line** — to
be tuned after a test print.

```
          —   NITARA DEMO DAIRY LIVE   —        (centered; org/dairy name from settings)

              Milk Collection Receipt           (centered title)
             Anand Madiwalar Bangalore          (centered)
           Anand Madiwalar Bangalore VLC        (centered; name + role)

Date: 04/08/26               Time: 10:59 am     (two-col; "----" / "----" when no NTP)
MCC Code: MCC_004                               (from settings)
VLC Code: 0218                                  (from settings; last-4 display)
Farmer Code: 0024                               (from MA; "General" if none)
Milk Type: Mix                   Qty: 7.00L     (two-col; qty calibrated)
FAT: 3.90%                       SNF: 8.60%      (two-col)
Rate: 49.00Rs               Amount: 343.00Rs    (two-col; box-calculated)
Shift: M                      SS Counter: 4      (two-col; shift from NTP time, "----" if none)

              —   Powered by Nitara   —          (centered footer)

Rate Code:                                       (server-side; empty offline)
Effective From:                                  (server-side; empty offline)
```
(No barcode — the barcode in the sample was a print artifact, not required.)

Bottom number line (e.g. `0*4765*4767*9428*9428*14897`) = the **cycle timing T0–T5** joined by `*`
(T0 analyser first byte … T5 print done). Already implemented: `timing_get_ms(TIMING_T0..T5)` in
`components/base/common/common.c`. The box just formats the six existing values. DECIDED (Option A): keep all 6 slots for format
consistency; stages that don't occur in local mode (e.g. **T3** — no external print command) read `0`.

Role: VLC shows **Farmer Code**; MCC shows **VLC name**.

**SS Counter** = number of samples taken in the current **shift**. Each shift (M/A/E) counts
**independently from 1** — Morning, Afternoon and Evening each have their own count. Box-maintained,
incremented per reading, **reset to 1 the moment the shift changes** (needs NTP for shift). Saved in
flash to survive a reboot mid-shift. No NTP (no shift) → fallback: count per power-on.

**Rate Code** and **Effective From** come from the **server** (not available offline) → left **empty**
on the standalone receipt.

DECIDED:
- Printer width **32 chars/line** (iterate after a test print).
- **Dairy name IS printed** at the top, from the settings JSON `dairy_name` field (default `Nitara` if
  the app doesn't send it — app team to add this field).
- Rate Code / Effective From (server-side) → **keep blank labels** (`Rate Code:` / `Effective From:`
  with empty value); final blank-vs-omit decided later.

## 9. Sync — NO separate priced record (DECIDED 2026-12-01)

The box does **not** store a separate priced record. The **existing store-and-forward already buffers the
reading to flash** and replays it to the server/app on reconnect — and the **server re-prices** from that
(server stays the source of truth). Local pricing exists **only to print the farmer's receipt when
offline**; it does not change what is stored or synced. So **Part 2 has no Step E** — the store/sync path
is untouched. (Supersedes the earlier "store the priced record" idea.)

### (old note, superseded) Store the printed record for sync

Save the final **priced** record (fat/snf/qty + computed rate/amount + codes — what was printed) into
the SF flash buffer, flagged `stored:true` (offline capture already maps to this). On reconnect it
syncs to the server to cross-check + log. Optional `priced_by:"connector"` if the server wants to
distinguish box-computed records.

**Continuous (3xxx) models — ONE record per sample, no settle logic (CONFIRMED on hardware).** Unlike
the WM (a physical weight that rises and settles), the analyser's sensor outputs a *finished* measured
value and **repeats that same value continuously until a new milk sample is taken; the value changes
only when the sample changes.** So the existing byte-identical **de-dup** alone gives exactly one
reading per sample: identical repeats are skipped → one print + one stored record; a new sample changes
the value → a new reading. **No repeat-count / settle window is needed for the MA** (that is a WM-only
concern). No jitter guard needed unless real hardware shows the value flickering within one sample.

## 10. Build order (after approval)

1. `set_wm_calibration` + `set_rate_config` commands + NVS storage + boot-load (model-independent)
2. Pricing function (Layer B) + rejection
3. WM calibration ÷ step (+ default 1.0 / 0→1.0 guard)
4. Milk-type inference + date/time (NTP) + shift
5. Layer A extractors: A + B first, then C + D (need text), E done
6. `pricing_mode` toggle + receipt build + print
7. Store printed record (stored:true)
8. Update `docs/commands-reference.md`; delete the WORKING doc

## 11. Still needed from others (not blocking the spec)

- **App team:** the actual rate-chart values; add **calibration** + **`dairy_name`** to what they send;
  confirm WHEN they push settings (after Sample Test) and the typical calibration range.
- **App team:** the **kg↔litre conversion** value/formula + whether the site wants **litre or kg**
  (sent via `set_wm_calibration` → `unit` + `density`; scaffolded, default 1:1 / litre until then).
- **User:** exact Raw-Data + Parameter-order TEXT for encoded models (families C, D).
- **Confirm:** `priced_by` flag needed, or `stored:true` enough (server team).

### Open question — unit conversion on MA-provided quantity (discuss with server + app teams)

Current behaviour (shipped): quantity order is **1) unit convert → 2) calibration → Qty → Amount**,
but BOTH steps apply **only to a WM-sourced weight**. When the **analyser itself sends the quantity**
(labeled models), it is treated as already-final: **both unit conversion and calibration are skipped**.

TO DECIDE WITH THE TEAMS: should **step 1 (unit conversion)** still apply when the quantity comes from
the **MA** — i.e. if an analyser ever reports its quantity in kg but the site wants litres on the
receipt? For now we keep MA quantity untouched (skip both steps); revisit once the teams confirm the
native unit of each analyser's quantity.

## 12. Decisions locked

Activation (both offline) · 1.0 calibration default (never ÷0) · milk-type boundary 6.00=Buffalo ·
`Code: General` fallback · NTP session time, no RTC · one rate chart per user · reject = both-below,
not printed · receipt = analyser slip minus date/time when no NTP · store printed record (stored:true).
