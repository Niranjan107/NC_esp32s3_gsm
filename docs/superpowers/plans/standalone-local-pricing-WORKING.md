# Standalone Local Pricing + Printing — WORKING DOC

> **Temporary implementation tracker.** Delete this file once the feature is done and
> the content is folded into `docs/commands-reference.md` + `docs/ARCHITECTURE.md`.
> Purpose: so we can resume from exactly here next session instead of starting from scratch.
> Started: 2026-11-24. Status: **DESIGN — waiting on inputs, not yet coding.**

---

## 1. Goal (the product agenda)

Make the ESP32 connector **calculate the milk rate and print the receipt on its own** —
**no phone (BLE), no server (MQTT)** — so the box is a clean, standalone, sellable product.

## 2. Activation rule (WHEN the box does it)

The box prices + prints locally **only when BOTH MQTT and BLE app are disconnected.**

```
reading arrives → is MQTT connected OR BLE connected?
    YES → work as today (server/app prices + prints). Box stays quiet.
    NO  → box does it: identify model → extract → apply config → price → print → store printed data
```
No double-printing. Firmware already tracks both states (seen in `diag`): `if (!mqtt_connected && !ble_connected) → local print`.

## 3. Settings stored in flash (NVS)

Fetched ONCE from app or MQTT, saved in flash, re-fetched only when changed (track by GUID/timestamp).

| # | Setting | Fields |
|---|---|---|
| 1 | Rate chart | baseRate, idealFat, idealSNF, exceedRate, decreaseRate, conditionalRate (maybe **per milk type**) |
| 2 | Rejection threshold | fatThreshold, snfThreshold |
| 3 | Kg → Ltr | one factor |
| 4 | WM calibration factor | weight ÷ factor |
| 5 | MCC & VLCC codes | center identity for receipt header |
| + | pricing_mode | `"analyser"` (use analyser's own rate) or `"local"` (box calculates) |

Command to receive + save: `set_settings` (JSON) → NVS. Load on boot.

## 4. The pricing formula (Layer B — model-independent)

```
fatDiff = (fat - idealFat) * 10
snfDiff = (snf - idealSNF) * 10
if fat < idealFat AND snf > idealSNF:
    fatRate = fatDiff * conditionalRate ; snfRate = snfDiff * conditionalRate
else:
    fatRate = fatDiff * (exceedRate if fatDiff>=0 else decreaseRate)
    snfRate = snfDiff * (exceedRate if snfDiff>=0 else decreaseRate)
finalRate = | baseRate + fatRate + snfRate |
amount    = finalRate * | quantity |
reject    = (fat < fatThreshold AND snf < snfThreshold)   // both must fail
```
⚠️ Confirm the exact conditional-rate math against the Flutter app's pricing code before coding (paisa-for-paisa parity).

## 5. Extraction (Layer A — model-dependent) — 18 models → ~4 families

| Family | Models (codes) | Format | Status |
|---|---|---|---|
| A. Labeled receipt | 1001–1004, Kurien 2001 | `FAT: 6.36% SNF: 8.4% ...` | readable from FigJam → buildable |
| B. Direct value | REIL 2002, 2005 | the number itself (`6.35`) | buildable |
| C. Delimited encoded | FatoCare 2003, Essae 2004 | `F87.20\|S00.40` / space-sep | NEED exact text |
| D. Digit-chunk encoded | 3001–3004, 4001–4003 | `(0630044...)` 4-digit chunks ÷100 | NEED exact text |
| E. Binary | 5001, 5002 | binary frame | **already done in firmware** |

Firmware already does per-model **framing** (TIMEOUT/PARENTHESES/NEWLINE) + binary parse. Layer A text extraction is the new work.

## 6. WM calibration note

Continuous WM capture + stabilize (repeat-number selection) is ALREADY implemented. Only the
final `÷ calibration factor` is new (1 line in `wm_capture.c`). Confirm ÷ vs ×.

## 7. Print format (receipt)

Reuse the existing analyser "Provisional Acknowledgement Slip" layout, **minus date/time**:
```
Provisional Acknowledgement Slip
<org name>  <- flash
MCC Code / VLCC Code  <- flash
Code / Name           <- analyser(labeled) / flash / blank(encoded)
Milk Type / Quantity / FAT / SNF / CLR  <- extracted + calibrated
Rate / Amount         <- BOX-CALCULATED (Layer B)
(no Date/Time/Shift   <- dropped, no RTC)
```

## 8. Store PRINTED data (not raw) for later sync

When printed offline, save the final **priced record** (fat/snf/qty + computed rate/amount + codes)
into the store-and-forward flash buffer instead of raw. On reconnect (WiFi/MQTT or BLE), send to
server to cross-check + log in DB.
Reuse existing **`stored:true/false`** flag (offline capture = `stored:true`, already matches).
Add optional `"priced_by":"connector"` only if the server must know the box computed the rate.

## 9. No date/time → no RTC

Decision: receipt prints without date/time → no RTC chip needed. Shift also dropped (unless a switch is added later).

## 9b. Extra rules found on full PDF re-read (2026-11-25)

Must-implement business rules (from the Flutter app doc — match them for parity):

1. **Rejected milk is NOT printed.** reject = (fat < fatTh AND snf < snfTh). A rejected sample is
   still saved/logged (flagged rejected) but **no payment receipt is printed** (§8, §19). Decide:
   print nothing, or print a "REJECTED" slip.
2. **VLC vs MCC role** (§9, §18.1, §19) — the box is deployed as one of two roles, and it changes the
   receipt + identity:
   - **VLC** (farmer-facing): identity = **farmer code**, receipt shows farmer code, label `Quantity:`
   - **MCC** (chilling centre, VLC-facing): identity = **VLC code**, receipt shows **VLC name**, label `Qty:`
   → NEW open item: does the box need to support both roles, or just VLC? Affects receipt layout.
3. **Code display = LAST 4 digits** (§19 rule 9). Receipt/display shows the **last 4 digits** of the
   farmer/VLC code; the backend payload uses the **first 4 chars**. For codes >4 chars these diverge.
   Match this so the box's receipt reads the same as the app's. (We already handle short=last-4 in the simulator.)
4. **WM validation** (§7 WmWeightParser) — reject non-numeric/binary noise, reject a leading `-`
   (negative/tare), reject the sentinel `0000.00`, require range ~0.001..10000.0; treat a bad reading
   as **no weight** (not zero). Confirm wm_capture matches.
5. **Code `0000` or blank = "Sample Testing" pseudo-farmer** (§8). The box should treat these as a
   test, not a real priced collection — decide whether to print/skip.
6. **No double-print** — rely on the existing capture-time byte-identical dedup so the box never prints
   the same reading twice (§8 Layer 1/2).
7. **Shift summary** (§18.1) — end-of-shift aggregated receipt (per milk type, weighted-avg fat/snf,
   totals). OPTIONAL / future — the box could also produce this offline. Out of scope for v1.

Note: the box's sync of the stored printed record goes over its **existing store-and-forward → MQTT**
path (not the app's bulk-zip upload, which is app-only).

---

## PART 1 TRACKER — Extraction + log (offline), no printing yet

**Implementation (all built, offline-gated, logging only):**
- [x] `local_pricing` component (`ma_extract.c` + `local_pricing.c`)
- [x] 21-model extractor dispatcher + family parsers
- [x] Offline hook in `mqtt_svc_publish_data` (fires only when no broker AND no app)
- [x] §4b precedence + §6 milk inference as fallbacks
- [x] `RAW[]` + `LOCAL-EXTRACT` one-line log (input next to output)
- [x] Name field added
- [x] `{"command":"local_test"}` self-test vs known-good samples

**Per-model LIVE test (simulator → extract) — ALL CONFIRMED (2026-12-01):**
- [x] 1002 / 1003 labeled — all 13 fields + Name ✅
- [x] 1004 labeled short (fallbacks correct) ✅
- [x] 5001 labeled STIPL ✅ — FAT/SNF/QTY/code/name/milk confirmed; date/time/shift parse of the
      unlabeled `DD/MM/YY(X) HH:MM` line ADDED + built → re-flash to verify date/time/shift show.
- [x] 2001 / 2006 dot-leader ✅
- [x] 2002 direct ✅  ·  2003 pipe ✅  ·  2004 / 2005 / 4003 #-sep ✅
- [x] 3001 / 3002 / 3003 / 3004 / 3005 paren-chunks ✅ (3 samples each; 3005 standby-frame flag works)
- [x] 4001 / 4002 % prefix ✅
- [x] 4750 fixed-width + own code + own qty ✅
- [x] 5002 binary ✅ (3 samples; code/fat/snf/qty from decoded fields)
- [ ] 1001 labeled — not separately run (identical parser to 1002), low priority

**ALL 9 parser TYPES PROVEN:** labeled · dot-leader · direct · pipe · #-sep · paren-chunks · % prefix ·
fixed-width · binary. Milk inference proven across Cow / Buffalo / Mix.

**WM-quantity (all confirmed on hardware 2026-12-01, WM 9001 streaming @9600):**
- [x] QTY fills from WM for ALL 14 encoded models (2001-2006, 3001-3005, 4001-4003) ✅
- [x] Precedence: own-qty models keep their OWN qty, WM IGNORED — proven via 4750 (WM 46.50/99.08/99.28
      streaming, QTY stayed 55.55/60.00/50.50). Same model-independent code path as 1002. ✅

**PART 1 = 100% COMPLETE & HARDWARE-CONFIRMED** (extraction + WM quantity + precedence + offline gate +
dedup + milk inference + standby). Ready to commit.

---

## 10. STEP CHECKLIST (implementation order)

- [ ] **Spec** — formal spec in `docs/superpowers/specs/` (after inputs arrive)
- [ ] **Step 1** — settings struct + `set_settings` command + NVS save/load (model-independent) — CAN START NOW
- [ ] **Step 2** — Layer A extractors: A + B first, then C + D (need text), E done
- [ ] **Step 3** — WM calibration `÷` in wm_capture.c — CAN START NOW
- [ ] **Step 4** — pricing function (Layer B) — CAN START NOW
- [ ] **Step 5** — `pricing_mode` toggle (analyser vs local)
- [ ] **Step 6** — build receipt + print (reuse layout)
- [ ] **Step 7** — store printed record (stored:true) for sync
- [ ] Update `docs/commands-reference.md` (new command + fields) and delete this working doc

---

## 10b. TEAM DECISIONS FINALIZED (2026-11-30, Latish sir) — resolves most open items

- **Date/Time/Shift:** from **NTP** at power-on (needs WiFi; no RTC chip). If NTP unavailable → omit date/time.
  Board should NTP-sync when WiFi is up and keep the internal system clock running so it can still
  stamp during a later offline period (same power cycle). Shift from time: Morning 04:00–11:59,
  Afternoon 12:00–15:00, Evening 15:01–03:59. (Updates the earlier "drop date/time" decision.)
- **Milk type:** use what the MA sends; if absent, infer from FAT/SNF — Cow FAT **3.00–5.99** & SNF 8.50–9.50;
  Buffalo FAT **6.00–7.00** & SNF 8.50–10.50; else Mix. Tie-break DECIDED: FAT < 6.00 = Cow, FAT >= 6.00 = Buffalo
  (5.99 Cow, 6.00 Buffalo).
- **Farmer code:** comes from the MA. DECIDED: if the MA provides no code (e.g. encoded models), print
  `Code: General` as the placeholder (not blank).
- **MCC/VLCC + role:** VLC uses farmer code; MCC uses VLC code + Milk Chiller ID/Can ID/Sample Number.
  Receipt shows farmer code (VLC) or VLC name (MCC). Org name not printed. Role (VLC/MCC) + codes come
  from the settings the app sends.
- **WM calibration:** final weight = WM reading **÷ calibration factor** (÷ confirmed). Set in app Sample Test,
  often 0.0 until calibrated. DECIDED: connector **default = 1.0** (raw weight); factor 0.0 → treated as **1.0**
  (never divide by 0). App sets the REAL factor during the Sample Test (WM calibration) step and must then
  push it to the connector in the settings bundle (today it only goes to the server — the missing piece).
  TO CONFIRM with app team: (a) they send calibration to the connector + WHEN (after Sample Test); (b) the
  typical calibration range for sanity-checking.
- **FAT/SNF threshold:** org-level, minimum-only (no max), reject only when BOTH below. No cow/buffalo split.
  None set → reject nothing. Default minimums FAT=3, SNF=6. Rejected milk saved (flagged) but not printed.
- **Rate chart:** ONE chart per user (NOT per milk type or shift) — so no per-type charts needed. Formula
  confirmed (matches §4). priceGUID + timestamp for change detection.

## 11. PENDING / OPEN (resume here)

| Item | Owner | Status |
|---|---|---|
| Rate chart format | **app team** | ✅ RECEIVED 2026-11-30 — cmd `rate_chart_config`, SEPARATE fat/snf exceed/decrease/conditional rates (see spec §7) |
| Receipt identity (mcc/vlcc/role/dairy_name) + threshold + pricing_mode | app team | ⏳ not in rate_chart_config — confirm where they ride (spec §2c) |
| Encoded-model exact formats (C, D) as text | **user** | ⏳ waiting |
| Cow & buffalo: same rate or different? | app team | ⏳ (design supports both) |
| Farmer code on encoded: use code / default name / blank | user | 📝 to confirm (suggest: blank) |
| Calibration ÷ or × ? | user | 📝 to confirm |
| Print format: exact analyser layout or a different template? | user | 📝 to confirm (default: reuse existing) |
| `priced_by` flag needed, or `stored:true` enough? | server team | 📝 to confirm |
| **Rejected milk: print nothing or a "REJECTED" slip?** | user | 📝 to confirm (default: print nothing) |
| **Box role: VLC only, or VLC + MCC?** (affects receipt layout + identity) | user | 📝 to confirm |
| **Code `0000`/blank (sample test): print or skip?** | user | 📝 to confirm (default: skip) |

## 12. Confirmed facts

- Space is fine: WiFi ~1.48 MB free, GSM ~1.27 MB free; feature ~43 KB. Not a constraint.
- Firmware version stays frozen during dev (bump only at release).
- Separate, already-tested-but-uncommitted work (not this feature): diag trim + battery + MA newline-escape, fallback-DNS fix. Keep demo `.mp4` out of git (gitignored).
