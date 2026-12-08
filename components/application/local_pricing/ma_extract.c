/*
 * ma_extract.c - Layer-A extraction for standalone local pricing (Part 1).
 * See ma_extract.h and docs/superpowers/specs/standalone-local-pricing.md §4.
 */
#include "ma_extract.h"

#include <string.h>
#include <strings.h>   /* strncasecmp / strcasecmp */
#include <stdlib.h>
#include <ctype.h>
#include <math.h>

/* ------------------------------------------------------------------ helpers */

/* Case-insensitive strstr (newlib has no strcasestr). */
static const char *ci_strstr(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    if (nl == 0) return hay;
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, nl) == 0) return hay;
    }
    return NULL;
}

static float parse_float(const char *s)
{
    if (!s) return 0.0f;
    while (*s == ' ' || *s == ':' || *s == '\t') s++;
    return strtof(s, NULL);
}

/* Pointer just after the first ':' in `line`, spaces skipped; NULL if none. */
static const char *after_colon(const char *line)
{
    const char *c = strchr(line, ':');
    if (!c) return NULL;
    c++;
    while (*c == ' ' || *c == '\t') c++;
    return c;
}

/* Copy the first whitespace/%-delimited token of `s` into out. */
static void copy_token(const char *s, char *out, size_t osz)
{
    size_t i = 0;
    if (!s) { if (osz) out[0] = '\0'; return; }
    while (*s == ' ' || *s == '\t') s++;
    while (*s && *s != ' ' && *s != '\t' && *s != '%' && *s != '\r' &&
           *s != '\n' && i + 1 < osz) {
        out[i++] = *s++;
    }
    out[i] = '\0';
}

/* Copy the whole value after the colon (keeps internal spaces, e.g. a name),
 * stopping at end-of-line and trimming trailing spaces/CR. */
static void copy_rest(const char *s, char *out, size_t osz)
{
    size_t i = 0;
    if (!s) { if (osz) out[0] = '\0'; return; }
    while (*s == ' ' || *s == '\t') s++;
    while (*s && *s != '\r' && *s != '\n' && i + 1 < osz) out[i++] = *s++;
    while (i > 0 && (out[i-1] == ' ' || out[i-1] == '\t')) i--;  /* trim trailing */
    out[i] = '\0';
}

/* Case-insensitive "does line start with prefix" (leading spaces skipped). */
static bool line_is(const char *line, const char *prefix)
{
    while (*line == ' ' || *line == '\t') line++;
    size_t n = strlen(prefix);
    return strncasecmp(line, prefix, n) == 0;
}

/* All runs of 4 digits from the first '(' to the next ')', newest value /100.
 * Returns the number of 4-digit groups found; fills vals[] (÷100). */
static int paren_chunks(const char *raw, float *vals, int maxv)
{
    const char *p = strchr(raw, '(');
    if (!p) p = raw; else p++;
    char digits[64];
    int nd = 0;
    for (; *p && *p != ')' && nd < (int)sizeof(digits) - 1; p++) {
        if (isdigit((unsigned char)*p)) digits[nd++] = *p;
        /* a trailing 'M' etc. is handled by the caller if needed */
    }
    digits[nd] = '\0';

    int groups = nd / 4;
    if (groups > maxv) groups = maxv;
    for (int g = 0; g < groups; g++) {
        int v = (digits[g*4] - '0') * 1000 + (digits[g*4+1] - '0') * 100 +
                (digits[g*4+2] - '0') * 10  + (digits[g*4+3] - '0');
        vals[g] = v / 100.0f;
    }
    return groups;
}

/* ------------------------------------------------------- family A: labeled  */
/* 1001/1002/1003 full slip, 1004 short slip. Parsed line by line. */
static bool parse_labeled(int model, const char *raw, ma_reading_t *out)
{
    char buf[1100];
    strncpy(buf, raw, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {

        if (line_is(line, "MCC Code")) {
            copy_token(after_colon(line), out->mcc, sizeof(out->mcc));
            out->has_mcc = out->mcc[0] != '\0';
        } else if (line_is(line, "VLCC Code")) {
            copy_token(after_colon(line), out->vlcc, sizeof(out->vlcc));
            out->has_vlcc = out->vlcc[0] != '\0';
        } else if (line_is(line, "Date")) {
            copy_token(after_colon(line), out->date, sizeof(out->date));
            out->has_date = out->date[0] != '\0';
            const char *t = strstr(line, "Time");
            if (t) { copy_token(after_colon(t), out->time, sizeof(out->time));
                     out->has_time = out->time[0] != '\0'; }
        } else if (line_is(line, "Milk Type")) {
            char w[12]; copy_token(after_colon(line), w, sizeof(w));
            if (!strcasecmp(w, "Cow"))      { out->milk = MILK_COW;     out->has_milk = true; }
            else if (!strcasecmp(w, "Buffalo")) { out->milk = MILK_BUFFALO; out->has_milk = true; }
            else if (!strcasecmp(w, "Mix")) { out->milk = MILK_MIX;     out->has_milk = true; }
            const char *q = strstr(line, "Quantity");
            if (q) { out->qty = parse_float(after_colon(q)); out->has_qty = true; }
        } else if (line_is(line, "FAT")) {
            out->fat = parse_float(after_colon(line)); out->has_fat = true;
            const char *s = strstr(line, "SNF");
            if (s) { out->snf = parse_float(after_colon(s)); out->has_snf = true; }
        } else if (line_is(line, "SNF")) {
            out->snf = parse_float(after_colon(line)); out->has_snf = true;
        } else if (line_is(line, "Quantity")) {
            out->qty = parse_float(after_colon(line)); out->has_qty = true;
        } else if (line_is(line, "CLR")) {
            out->clr = parse_float(after_colon(line)); out->has_clr = true;
        } else if (line_is(line, "Rate")) {
            /* analyser's OWN rate: "Rate (Rs.): 47.41" / "Rate(Rs.): 1.00". */
            out->rate = parse_float(after_colon(line)); out->has_rate = out->rate > 0.0f;
        } else if (line_is(line, "Shift")) {
            const char *s = after_colon(line);
            if (s && *s) { out->shift = (char)toupper((unsigned char)*s); out->has_shift = true; }
            const char *c = strstr(line, "SSCounter");
            if (c) { out->sscounter = (int)parse_float(after_colon(c)); out->has_ss = true; }
        } else if (line_is(line, "Name")) {
            copy_rest(after_colon(line), out->name, sizeof(out->name));
            out->has_name = out->name[0] != '\0';
        } else if (line_is(line, "Code")) {   /* after MCC/VLCC, so plain Code */
            copy_token(after_colon(line), out->farmer_code, sizeof(out->farmer_code));
            out->has_code = out->farmer_code[0] != '\0';
        }
    }
    (void)model;
    return out->has_fat;
}

/* 5001 STIPL: FAT/SNF/QTY labels, CODE line carries two codes + milk type. */
static bool parse_stipl(const char *raw, ma_reading_t *out)
{
    char buf[1100];
    strncpy(buf, raw, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';

    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        if (line_is(line, "FAT"))       { out->fat = parse_float(after_colon(line)); out->has_fat = true; }
        else if (line_is(line, "SNF"))  { out->snf = parse_float(after_colon(line)); out->has_snf = true; }
        else if (line_is(line, "QTY"))  { out->qty = parse_float(after_colon(line)); out->has_qty = true; }
        else if (line_is(line, "RATE")) {
            /* "RATE Rs. 57.41" - no colon; take the first number on the line. */
            const char *p = line; while (*p && (*p < '0' || *p > '9')) p++;
            if (*p) { out->rate = strtof(p, NULL); out->has_rate = out->rate > 0.0f; }
        }
        else if (line_is(line, "NAME")) {
            copy_rest(after_colon(line), out->name, sizeof(out->name));
            out->has_name = out->name[0] != '\0';
        }
        else if (strchr(line, '/') && strchr(line, '(')) {
            /* unlabeled date/time/shift line: "01/12/26(E) 11:30 !" */
            const char *op = strchr(line, '(');
            const char *d = line; while (*d == ' ' || *d == '\t') d++;
            size_t dl = (size_t)(op - d);
            if (dl > 0 && dl < sizeof(out->date)) {
                memcpy(out->date, d, dl); out->date[dl] = '\0'; out->has_date = true;
            }
            char sh = *(op + 1);
            if (sh && sh != ')') { out->shift = (char)toupper((unsigned char)sh); out->has_shift = true; }
            const char *cp = strchr(op, ')');
            if (cp) { cp++; while (*cp == ' ') cp++;
                      copy_token(cp, out->time, sizeof(out->time));
                      out->has_time = out->time[0] != '\0'; }
        }
        else if (line_is(line, "CODE")) {
            /* STIPL joins two code parts into the farmer code:
             * "CODE: 10 16 -MIX" -> "1016". Copy up to the first two
             * whitespace-separated NUMERIC tokens, stopping at "-MIX"/"-COW". */
            const char *p = after_colon(line);
            char  *fc = out->farmer_code;
            size_t cap = sizeof(out->farmer_code), j = 0;
            for (int t = 0; t < 2; t++) {
                while (*p == ' ' || *p == '\t') p++;
                if (*p < '0' || *p > '9') break;         /* "-MIX" suffix or end */
                while (*p >= '0' && *p <= '9' && j + 1 < cap) fc[j++] = *p++;
            }
            fc[j] = '\0';
            out->has_code = fc[0] != '\0';
            const char *d = strchr(line, '-');          /* "-MIX" / "-COW" / "-BUF" */
            if (d) { d++;
                if (!strncasecmp(d, "COW", 3)) { out->milk = MILK_COW; out->has_milk = true; }
                else if (!strncasecmp(d, "BUF", 3)) { out->milk = MILK_BUFFALO; out->has_milk = true; }
                else if (!strncasecmp(d, "MIX", 3)) { out->milk = MILK_MIX; out->has_milk = true; }
            }
        }
    }
    return out->has_fat;
}

/* ------------------------------------------------- family B: dot-leader 2001 */
/* Lines like "Fat......6.6%". Find the label, then the first number on the line. */
static float dotleader_val(const char *raw, const char *label)
{
    const char *p = ci_strstr(raw, label);
    if (!p) return NAN;
    p += strlen(label);
    while (*p && !isdigit((unsigned char)*p) && *p != '-' && *p != '\n') p++;
    if (*p == '\n' || !*p) return NAN;
    return strtof(p, NULL);
}

static bool parse_dotleader(const char *raw, ma_reading_t *out)
{
    float f = dotleader_val(raw, "Fat");
    float s = dotleader_val(raw, "SNF");
    if (!isnan(f)) { out->fat = f; out->has_fat = true; }
    if (!isnan(s)) { out->snf = s; out->has_snf = true; }
    return out->has_fat;
}

/* --------------------------------------------- family D: delimited / '#' sep */
/* 2003 FatoCare: |F07.20|S08.40|C26.00|...  letter then number. */
static bool parse_pipe(const char *raw, ma_reading_t *out)
{
    char buf[256];
    strncpy(buf, raw, sizeof(buf) - 1); buf[sizeof(buf) - 1] = '\0';
    char *save = NULL;
    for (char *tok = strtok_r(buf, "|", &save); tok; tok = strtok_r(NULL, "|", &save)) {
        while (*tok == ' ') tok++;
        char c = *tok;
        if (!isalpha((unsigned char)c)) continue;
        float v = strtof(tok + 1, NULL);
        switch (c) {
            case 'F': out->fat = v; out->has_fat = true; break;
            case 'S': out->snf = v; out->has_snf = true; break;
            case 'C': out->clr = v; out->has_clr = true; break;
            default: break;
        }
    }
    return out->has_fat;
}

/* 2004 Essae, 2005 Lactoscan, 4003 Solar: '#' then space-separated numbers.
 * FAT = 1st, SNF = 2nd, CLR = 3rd (2004/4003 only). */
static bool parse_hash(int model, const char *raw, ma_reading_t *out)
{
    const char *p = strchr(raw, '#');
    if (!p) p = raw; else p++;
    float v[4]; int nv = 0;
    while (*p && nv < 4) {
        while (*p && (*p == ' ' || *p == '\r' || *p == '\n')) p++;
        if (!isdigit((unsigned char)*p) && *p != '-') break;
        v[nv++] = strtof(p, NULL);
        while (*p && *p != ' ' && *p != '\r' && *p != '\n') p++;
    }
    if (nv >= 1) { out->fat = v[0]; out->has_fat = true; }
    if (nv >= 2) { out->snf = v[1]; out->has_snf = true; }
    if (nv >= 3 && model != 2005) { out->clr = v[2]; out->has_clr = true; }
    return out->has_fat;
}

/* ---------------------------------------------- family E: paren chunks ÷100 */
/* FAT = group0, SNF = group1 for all 3001-3005. CLR = group2 for 3001/3005. */
static bool parse_paren(int model, const char *raw, ma_reading_t *out)
{
    float v[16];
    int g = paren_chunks(raw, v, 16);
    if (g >= 1) { out->fat = v[0]; out->has_fat = true; }
    if (g >= 2) { out->snf = v[1]; out->has_snf = true; }
    if (g >= 3 && (model == 3001 || model == 3005 || model == 3006)) { out->clr = v[2]; out->has_clr = true; }
    /* FatoCare India LactoSure Eco (3006): 6 four-digit fields, then a 5-digit
     * checksum (sum of the six). NOTE: 3001 Akashganga uses a DIFFERENT order
     * (F,S,CLR,[unknown],Water,Protein,...) - do NOT apply this layout to it.
     *   g0 FAT  g1 SNF  g2 CLR  g3 Water%  g4 Protein  g5 Temp */
    if (model == 3006) {
        if (g >= 4) { out->water   = v[3]; out->has_water   = true; }
        if (g >= 5) { out->protein = v[4]; out->has_protein = true; }
        if (g >= 6) { out->temp    = v[5]; out->has_temp    = true; }
    }
    /* 3005 alternates a standby frame with real readings - flag an idle frame
     * (implausibly low FAT) so the caller can skip it in Part 2. */
    if (model == 3005 && out->has_fat && out->fat < 1.0f) out->standby = true;
    return out->has_fat;
}

/* --------------------------------------------- family F: short / fixed-width */
/* 4001/4002: '%' + 4 digits, /100 = FAT. */
static bool parse_percent(const char *raw, ma_reading_t *out)
{
    const char *p = strchr(raw, '%');
    if (!p) p = raw; else p++;
    while (*p == ' ') p++;
    if (!isdigit((unsigned char)*p)) return false;
    int v = atoi(p);                 /* e.g. "0480" -> 480 */
    out->fat = v / 100.0f; out->has_fat = true;
    return true;
}

/* 4750: 'A' + farmer(4) + qty(5) + FAT(5) + SNF(5) + rate(5) + amount(7). */
static bool parse_4750(const char *raw, ma_reading_t *out)
{
    const char *a = strchr(raw, 'A');
    if (!a) return false;
    a++;
    if (strlen(a) < 4 + 5 + 5 + 5) return false;
    char f[8];
    strncpy(out->farmer_code, a, 4); out->farmer_code[4] = '\0'; out->has_code = true;
    strncpy(f, a + 4, 5);  f[5] = '\0'; out->qty = strtof(f, NULL); out->has_qty = true;
    strncpy(f, a + 9, 5);  f[5] = '\0'; out->fat = strtof(f, NULL); out->has_fat = true;
    strncpy(f, a + 14, 5); f[5] = '\0'; out->snf = strtof(f, NULL); out->has_snf = true;
    return true;
}

/* -------------------------------------------------------------- milk type   */
milk_type_t ma_infer_milk(float fat, float snf)
{
    if (fat >= 3.00f && fat < 6.00f && snf >= 8.50f && snf <= 9.50f)  return MILK_COW;
    if (fat >= 6.00f && fat <= 7.00f && snf >= 8.50f && snf <= 10.50f) return MILK_BUFFALO;
    return MILK_MIX;
}

const char *ma_milk_str(milk_type_t m)
{
    switch (m) {
        case MILK_COW:     return "Cow";
        case MILK_BUFFALO: return "Buffalo";
        case MILK_MIX:     return "Mix";
        default:           return "Unknown";
    }
}

/* -------------------------------------------------------------- dispatcher  */
bool ma_extract(int model, const char *raw, ma_reading_t *out)
{
    if (!raw || !out) return false;
    memset(out, 0, sizeof(*out));
    out->model = model;
    out->shift = '-';

    switch (model) {
        case 1001: case 1002: case 1003: case 1004:
            return parse_labeled(model, raw, out);
        case 5001:
            return parse_stipl(raw, out);
        case 2001: case 2006:            /* 2006 = 2001 with no header/date */
            return parse_dotleader(raw, out);
        case 2002:                       /* direct FAT value */
            out->fat = parse_float(raw); out->has_fat = (out->fat > 0.0f);
            return out->has_fat;
        case 2003:
            return parse_pipe(raw, out);
        case 2004: case 2005: case 4003:
            return parse_hash(model, raw, out);
        case 3001: case 3002: case 3003: case 3004: case 3005: case 3006:
            return parse_paren(model, raw, out);
        case 4001: case 4002:
            return parse_percent(raw, out);
        case 4750:
            return parse_4750(raw, out);
        default:
            return false;                /* 5002 handled upstream; unknown -> no-op */
    }
}
