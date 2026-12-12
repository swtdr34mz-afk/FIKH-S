/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 swtdr34mz (FIKH-S) */
/* FIKH-S: Bedienung, Seiten, Speicher, Bildschirm. Teil des Unity-Builds (device/unity.c, host/plat_host.c), nach
 * der Plattform: gfx.c und announce.c sind sichtbar. Der Klang ist dsp/fikh_core.c.
 *
 * Bedienung: die Bedienelemente des VHIKK X, auf das FM-1 verteilt
 *   Tasten     BASIS: spielen (mono, die letzte Taste gewinnt), mit Anschlag; OCT- / OCT+ die Oktave
 *   K1..K4     die vier Regler der Seite:
 *              HOME  GEN     WARP, SPAN, MORPH, FUSE
 *              FX    PROC    MIX, FEED, FORM, TIME
 *              ENV   FIELD   FIELD, CELL, ATTACK, RELEASE
 *              EDIT  MOTION  GLIDE, DRIFT, WIDTH, LEVEL
 *              LFO   VERB    MIX, DECAY, X, FILTER; nochmal: MODE, DEPTH, RATE, STRETCH (der Hall, für alle gleich)
 *   SELECT     SEED (jede Raste ein neuer Wurf)          ALGORITHM  SCAN (grob, für live)
 *   PRESET     der Algorithmus 1..22 (BANK 1: 1..9, BANK 2: 10..18, BANK 3: 19..22); jeder behält seine eigenen Regler
 *   PLAY       HOLD: der VCA bleibt offen, ein Drone; die Tasten ändern nur noch BASIS
 *   REC        WÜRFELN: SEED und SCAN neu; 1 s halten: dazu MORPH, FUSE, FORM und TIME
 *   ARP        FREEZE: Delay und Hall halten, was sie haben (endlos), Neues klingt trocken darüber
 *   SEQ        1 s halten: der Algorithmus zurück auf seine Werkseinstellung
 *   GLO        VOL: die Fenster von SEED und SCAN zeigen den Ausgang (links, rechts), rot umrandet: übersteuert;
 *              1 s halten: TIME für alle Algorithmen gleich (GLOBAL) oder je Algorithmus (PER ALGO)
 *   SAVE       speichern (sonst automatisch, sobald es still ist)
 *   SNAPSHOTS  SAVE halten + eine der ersten 8 weißen Tasten: der Klang dort abgelegt (Algorithmus, Regler, Hall,
 *              Oktave); SEL halten + die Taste: zurückgeholt. Solange SEL oder SAVE gehalten ist, leuchten die belegten
 *   MIDI       Noten auf allen Kanälen, Pitch Bend ±2, CC 1 = MORPH */
#include "fastmath.h"
#include "fikh_core.h"
#include "ui_serif.h"

#define SR 44100.0f

/* ------------------------------------------------------- der Klang-Speicher --- */
static int16_t mem_dl[2][FK_DL_N] __attribute__((section(".pool")));
static float mem_ch[2][FK_CH_N] __attribute__((section(".pool")));
static float mem_ap[FK_AP_N] __attribute__((section(".pool")));
static float mem_cb[4][FK_CB_N] __attribute__((section(".pool")));
static float mem_wt[FK_WT_SETS * FK_WT_WAVES * FK_WT_LEN] __attribute__((section(".pool")));
static float mem_sn[FK_SIN_N + 1] __attribute__((section(".pool")));
static int16_t mem_rv[FK_RV_N] __attribute__((section(".pool")));
static float mem_rva[FK_RVA_N] __attribute__((section(".pool")));
static int16_t mem_sh[FK_SH_N] __attribute__((section(".pool")));

/* ------------------------------------------------------------- Speicher --- */
#define SET_MAGIC 0x34484B46u            /* "FKH4": BANK 3, TIME global */
#define SET_MAGIC_V3 0x33484B46u         /* "FKH3" (v0.3: 18 Algorithmen, Snapshots) wird übernommen */
#define SET_MAGIC_V2 0x32484B46u         /* "FKH2" (v0.2: neun Algorithmen, der Hall) wird übernommen */
#define NSNAP 8
typedef struct {
    uint8_t used, algo, oct, rsv;
    uint8_t p[FK_NPA];
    uint8_t verb[FK_NPV];
} snap_t;
typedef struct {
    uint32_t magic;
    uint8_t algo, oct, hold, snap;       /* snap: der zuletzt geholte Snapshot (0: keiner, 1..8) */
    uint8_t tglob, time_g, rsv[2];       /* TIME für alle Algorithmen gleich (1) und sein Wert; sonst je Algorithmus */
    uint8_t p[FK_NALGO][FK_NPA];         /* jeder Algorithmus mit seinen Reglern */
    uint8_t verb[FK_NPV];                /* der Hall: für alle Algorithmen gleich */
    snap_t snaps[NSNAP];
} settings_t;
typedef struct {                         /* (v0.3) */
    uint32_t magic;
    uint8_t algo, oct, hold, snap;
    uint8_t p[18][FK_NPA];
    uint8_t verb[FK_NPV];
    snap_t snaps[NSNAP];
} settings_v3_t;
typedef struct {                         /* (v0.2) */
    uint32_t magic;
    uint8_t algo, oct, hold, rsv;
    uint8_t p[9][FK_NPA];
    uint8_t verb[FK_NPV];
} settings_v2_t;
_Static_assert(sizeof(settings_t) <= PLAT_STORE_MAX, "die Einstellungen passen nicht in ein Speicherobjekt");
static settings_t set;
static uint8_t set_dirty;
static uint32_t dirty_at;

static void settings_defaults(void)
{
    int a;
    memset(&set, 0, sizeof set);
    set.magic = SET_MAGIC;
    set.oct = 2;                         /* 0..4 = -2..+2: die Tasten F3..G5 */
    for (a = 0; a < FK_NALGO; a++)
        memcpy(set.p[a], FK_ALGOS[a].init, FK_NPA);
    memcpy(set.verb, FK_VERB_INIT, FK_NPV);
    set.time_g = FK_ALGOS[0].init[P_TIME];
}

static void settings_load(void)
{
    int a, i, got = plat_store_load(OBJ_SETTINGS, &set, sizeof set), ok;
    if (got == (int)sizeof(settings_v3_t) && set.magic == SET_MAGIC_V3) {   /* aus v0.3: alles bleibt, BANK 3 neu */
        static settings_v3_t o;
        memcpy(&o, &set, sizeof o);
        settings_defaults();
        set.algo = o.algo < 18u ? o.algo : 0u;
        set.oct = o.oct;
        set.hold = o.hold;
        set.snap = o.snap;
        memcpy(set.p, o.p, sizeof o.p);
        memcpy(set.verb, o.verb, sizeof o.verb);
        memcpy(set.snaps, o.snaps, sizeof o.snaps);
        got = (int)sizeof set;
    }
    if (got == (int)sizeof(settings_v2_t) && set.magic == SET_MAGIC_V2) {   /* aus v0.2: alles bleibt, BANK 2 neu */
        settings_v2_t o;
        memcpy(&o, &set, sizeof o);
        settings_defaults();
        set.algo = o.algo < 9u ? o.algo : 0u;
        set.oct = o.oct;
        set.hold = o.hold;
        memcpy(set.p, o.p, sizeof o.p);
        memcpy(set.verb, o.verb, sizeof o.verb);
        got = (int)sizeof set;
    }
    ok = got == (int)sizeof set && set.magic == SET_MAGIC && set.algo < FK_NALGO && set.oct <= 4u && set.hold <= 1u
         && set.snap <= NSNAP && set.tglob <= 1u && set.time_g <= 127u;
    for (i = 0; ok && i < NSNAP; i++)
        if (set.snaps[i].used > 1u || set.snaps[i].algo >= FK_NALGO || set.snaps[i].oct > 4u)
            ok = 0;
    for (a = 0; ok && a < FK_NALGO; a++)
        for (i = 0; i < FK_NPA; i++)
            if (set.p[a][i] > 127u)
                ok = 0;
    for (i = 0; ok && i < FK_NPV; i++)
        if (set.verb[i] > 127u)
            ok = 0;
    if (!ok)
        settings_defaults();
}

static void dirty(void)
{
    set_dirty = 1;
    dirty_at = plat_ms();
}

/* ------------------------------------------------- an die Engine (Hauptschleife) --- */
/* ein Parameter: die des Algorithmus, oder die des Halls (für alle gleich) */
static uint8_t *pval(int p)
{
    if (p == P_TIME && set.tglob)        /* TIME global: einer für alle (wie BASIS/TIME GLOBAL am Modul) */
        return &set.time_g;
    return p >= FK_NPA ? &set.verb[p - FK_NPA] : &set.p[set.algo][p];
}
static int pget(int p) { return *pval(p); }
static void all_params(uint8_t *o)
{
    memcpy(o, set.p[set.algo], FK_NPA);
    memcpy(o + FK_NPA, set.verb, FK_NPV);
    if (set.tglob)
        o[P_TIME] = set.time_g;
}
static void push_params(void)
{
    uint8_t o[FK_NP];
    uint32_t f;
    all_params(o);
    f = plat_lock();
    fk_params(o);
    plat_unlock(f);
}
static void e_on(int note, int vel)
{
    uint32_t f = plat_lock();
    fk_note_on(note, vel);
    plat_unlock(f);
}
static void e_off(int note)
{
    uint32_t f = plat_lock();
    fk_note_off(note);
    plat_unlock(f);
}

/* ------------------------------------------------------------------ Seiten --- */
enum { PG_GEN, PG_VERB, PG_FIELD, PG_MOTION, PG_PROC, PG_VERB2, NPAGES };
#define NTABS 5
static const char *const PAGE_NAME[NPAGES] = {"GEN", "VERB", "FIELD", "MOTION", "PROC", "VERB 2"};
static const uint8_t PAGE_BTN[NPAGES] = {B_HOME, B_FX, B_ENV, B_EDIT, B_LFO, B_FX};
static int page_tab(int pg) { return pg == PG_VERB2 ? PG_VERB : pg; }
static const uint8_t PAGE_K[NPAGES][4] = {
    {P_WARP, P_SPAN, P_MORPH, P_FUSE},
    {P_VMIX, P_VDECAY, P_VX, P_VFILT},
    {P_FIELD, P_CELL, P_ATK, P_REL},
    {P_GLIDE, P_DRIFT, P_WIDTH, P_LEVEL},
    {P_MIX, P_FEED, P_FORM, P_TIME},
    {P_VMODE, P_VDEPTH, P_VRATE, P_VSTRETCH},
};

/* was neu gezeichnet werden muss: Bereiche des Bildschirms */
enum { R_KNOB0 = 1, R_KNOB1 = 2, R_KNOB2 = 4, R_KNOB3 = 8, R_HEAD = 16, R_BASIS = 32, R_SCOPE = 64, R_READ = 128,
       R_FOOT = 256, R_METER = 512, R_ALL = 0x7FFF };

static struct {
    uint8_t page, intro, eco_warned;
    uint32_t intro_at, frame;
    uint32_t keys, btn;
    int8_t key_note[NKEYS];
    uint32_t knob_at[4];                 /* wann jeder Regler zuletzt gedreht wurde (er leuchtet) */
    uint8_t rest[4];                     /* Rasten in der Mitte (bipolar) */
    uint8_t snap_used;                   /* SEL / SAVE gehalten: eine Taste wurde benutzt */
    uint8_t vol;                         /* VOL: die Fenster zeigen die Pegel */
    uint32_t glo_t, clip_until;
    float mt[2];
    int read_p;                          /* der Parameter in der Anzeige (-1: der Name der Seite) */
    uint32_t read_until;
    char msg[2][24];
    uint32_t msg_until;
    uint32_t rec_t, seq_t;               /* REC / SEQ gedrückt seit (0: nicht, oder schon gehandelt) */
    uint32_t dice_at;
    uint32_t redraw;
    int note_drawn;
    int batt_drawn;
    uint32_t load_at;
    uint8_t hot;
    uint8_t saving;                      /* 1: leise geblendet, um zu speichern */
    uint32_t save_at;
    uint8_t batt_test;
} ui;

static int iclamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static float fabsf_(float x) { return x < 0.0f ? -x : x; }
static void text_cat(char *d, const char *s)
{
    while (*d)
        d++;
    while (*s)
        *d++ = *s++;
    *d = 0;
}
static void int_text(int32_t v, char *b)
{
    char t[12];
    int n = 0;
    uint32_t u = (uint32_t)(v < 0 ? -v : v);
    while (*b)
        b++;
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < 11);
    if (v < 0)
        *b++ = '-';
    while (n)
        *b++ = t[--n];
    *b = 0;
}

void app_say(const char *a, const char *b)
{
    uint32_t i;
    char t[48];
    for (i = 0; i < 23u && a && a[i]; i++)
        ui.msg[0][i] = a[i];
    ui.msg[0][i] = 0;
    for (i = 0; i < 23u && b && b[i]; i++)
        ui.msg[1][i] = b[i];
    ui.msg[1][i] = 0;
    ui.msg_until = plat_ms() + 1400u;
    ui.read_until = 0;
    ui.redraw |= R_READ;
    if (ann_on()) {
        t[0] = 0;
        text_cat(t, ui.msg[0]);
        if (ui.msg[1][0]) {
            text_cat(t, " ");
            text_cat(t, ui.msg[1]);
        }
        ann_say(t, 0, ANN_NOW);
    }
}

static void say_param(int p)
{
    char t[24] = "";
    ui.read_p = p;
    ui.read_until = plat_ms() + 1500u;
    ui.msg_until = 0;
    ui.redraw |= R_READ;
    if (ann_on()) {
        char s[48] = "";
        text_cat(s, FK_PARAMS[p].name);
        text_cat(s, " ");
        text_cat(s, fk_value_text(p, pget(p), t));
        ann_say(s, 0, ANN_NOW);
    }
}

static const char *const NOTE_NAME[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
static void note_text(int n, char *t)
{
    t[0] = 0;
    text_cat(t, NOTE_NAME[n % 12]);
    int_text(n / 12 - 1, t);
}

static int key_base(void) { return 53 + 12 * ((int)set.oct - 2); }

/* Beschleunigung: schnell gedreht, größere Schritte */
static int32_t accel(int enc, int32_t e, int32_t slow, int32_t fast)
{
    static uint32_t last[NE];
    uint32_t now = plat_ms(), dt = now - last[enc];
    last[enc] = now;
    return e * (dt < 45u ? fast : slow);
}

/* SCAN auf ALGORITHM: grob, 2,5 pro Raste (abwechselnd 2 und 3), schnell gedreht bis 7,5 */
static int coarse(int k, int32_t e)
{
    static int rem[NE];
    int n = (int)accel(k, e, 2, 3) * 5 + rem[k], q = n / 2;
    rem[k] = n - q * 2;
    return q;
}

static void param_set(int p, int v)
{
    v = iclamp(v, 0, 127);
    if (v == pget(p))
        return;
    *pval(p) = (uint8_t)v;
    push_params();
    dirty();
    say_param(p);
}

/* MIDI CC, dasselbe Schema in jeder swtdr34mz-FM-1-Firmware: die vier Regler jeder Seite, in der Reihenfolge der Seiten,
 * ab CC 20 - GENs auf 20-23, VERBs auf 24-27 usw.; 0..127 über den ganzen Weg. PROGRAM CHANGE wählt den Algorithmus.
 * Sie kommen im Audio-Interrupt an und werden in app_frame erledigt. */
#define CC_FIRST 20
#define CQ 32
static volatile uint32_t cq[CQ], cq_w, cq_r;
static void algo_set(int a);
static void cc_queue(void)
{
    while (cq_r != cq_w) {
        uint32_t q = cq[cq_r % CQ], n = q >> 16 & 0x7Fu, i;
        cq_r++;
        if ((q >> 8 & 0xF0u) == 0xC0u) {
            if (n < FK_NALGO && n != set.algo)
                algo_set((int)n);
            continue;
        }
        i = n - CC_FIRST;
        param_set(PAGE_K[i / 4][i % 4], (int)(q >> 24 & 0x7Fu));
        if (i / 4 == ui.page)
            ui.knob_at[i % 4] = plat_ms();
        ui.redraw |= R_ALL;
    }
}

static void knob_turn(int k, int32_t e)
{
    int p = PAGE_K[ui.page][k], v = pget(p), step;
    ui.knob_at[k] = plat_ms();
    ui.redraw |= (uint32_t)R_KNOB0 << k;
    step = (int)accel(EN_K1 + k, e, 1, 4);
    if (p == P_VMODE) {                  /* MODE: eine Raste, ein Modus */
        int m = iclamp(fk_vmode_of(v) + (e > 0 ? 1 : -1), 0, 4);
        param_set(p, m * 128 / 5 + 12);
        return;
    }
    if (FK_PARAMS[p].bip && v == 64 && ++ui.rest[k] < 3) {   /* die Mitte rastet ein: drei Rasten, bis es weitergeht */
        say_param(p);
        return;
    }
    if (FK_PARAMS[p].bip && ((v < 64 && v + step >= 64) || (v > 64 && v + step <= 64))) {
        v = 64;                          /* neutral ist leicht zu finden */
        ui.rest[k] = 0;
    } else {
        v += step;
    }
    param_set(p, v);
}

static void page_set(int pg)
{
    int i;
    for (i = 0; i < 4; i++) {
        ui.knob_at[i] = 0;
        ui.rest[i] = 0;
    }
    ui.page = (uint8_t)pg;
    ui.read_until = 0;
    ui.redraw |= R_ALL;
    app_say("PAGE", PAGE_NAME[pg]);
}

static void algo_set(int a)
{
    uint32_t f;
    uint8_t o[FK_NP];
    char t[8] = "";
    set.algo = (uint8_t)iclamp(a, 0, FK_NALGO - 1);
    all_params(o);
    f = plat_lock();
    fk_algo(set.algo);
    fk_params(o);
    plat_unlock(f);
    dirty();
    ui.redraw |= R_ALL;
    if (set.algo + 1 < 10)
        text_cat(t, "0");
    int_text(set.algo + 1, t);
    app_say("ALGORITHM", t);
}

/* WÜRFELN: SEED und SCAN neu (deep: dazu MORPH, FUSE, FORM, TIME); der Zufall aus der Zeit */
/* ---- die Snapshots: ein ganzer Klang auf einer Taste ---- */
static void snap_store(int s)
{
    snap_t *n = &set.snaps[s];
    char t[8] = "SNAP ";
    n->used = 1;
    n->algo = set.algo;
    n->oct = set.oct;
    memcpy(n->p, set.p[set.algo], FK_NPA);
    if (set.tglob)
        n->p[P_TIME] = set.time_g;
    memcpy(n->verb, set.verb, FK_NPV);
    set.snap = (uint8_t)(s + 1);
    dirty();
    t[5] = (char)('1' + s);
    t[6] = 0;
    app_say(t, "STORED");
}

static void snap_load(int s)
{
    snap_t *n = &set.snaps[s];
    uint8_t o[FK_NP];
    uint32_t f;
    char t[8] = "SNAP ";
    t[5] = (char)('1' + s);
    t[6] = 0;
    if (!n->used) {
        app_say(t, "EMPTY");
        return;
    }
    set.algo = n->algo;
    set.oct = n->oct;
    memcpy(set.p[set.algo], n->p, FK_NPA);
    if (set.tglob)
        set.time_g = n->p[P_TIME];
    memcpy(set.verb, n->verb, FK_NPV);
    set.snap = (uint8_t)(s + 1);
    all_params(o);
    f = plat_lock();
    fk_algo(set.algo);                   /* (derselbe Algorithmus: die Regler gleiten hinüber) */
    fk_params(o);
    plat_unlock(f);
    dirty();
    ui.redraw |= R_ALL;
    app_say(t, FK_ALGOS[set.algo].name);
}

static void dice(int deep)
{
    static uint32_t r = 0x6A09E667u;
    uint8_t *p = set.p[set.algo];
    r ^= plat_ms() * 2654435761u;
    r ^= r << 13;
    r ^= r >> 17;
    r ^= r << 5;
    p[P_SEED] = (uint8_t)(r % 128u);
    p[P_SCAN] = (uint8_t)((r >> 8) % 128u);
    if (deep) {
        p[P_MORPH] = (uint8_t)((r >> 15) % 128u);
        p[P_FUSE] = (uint8_t)(24u + (r >> 7) % 80u);
        p[P_FORM] = (uint8_t)(30u + (r >> 19) % 98u);
        p[P_TIME] = (uint8_t)(30u + (r >> 23) % 90u);
    }
    push_params();
    dirty();
    ui.dice_at = plat_ms();
    ui.redraw |= R_ALL;
    app_say(deep ? "DEEP DICE" : "DICE", "");
}

static void factory(void)
{
    memcpy(set.p[set.algo], FK_ALGOS[set.algo].init, FK_NPA);
    push_params();
    dirty();
    ui.redraw |= R_ALL;
    app_say("INIT", FK_ALGOS[set.algo].name);
}

static void hold_set(int on)
{
    uint32_t f = plat_lock();
    set.hold = (uint8_t)on;
    fk_hold(on);
    plat_unlock(f);
    dirty();
    ui.redraw |= R_FOOT | R_BASIS;
    app_say("HOLD", on ? "ON" : "OFF");
}

static void save_now(void)               /* leise blenden, dann schreiben (app_frame), dann wieder auf */
{
    if (ui.saving)
        return;
    ui.saving = 1;
    ui.save_at = plat_ms();
    fk_duck(1);
}

static void snap_store(int s);
static void snap_load(int s);
static const uint8_t SNAP_KEY[NSNAP] = {0, 2, 4, 6, 7, 9, 11, 12};   /* die ersten acht weißen Tasten */
static int snap_of_key(uint32_t k)
{
    int i;
    for (i = 0; i < NSNAP; i++)
        if (SNAP_KEY[i] == k)
            return i;
    return -1;
}
static int snap_mode(void)               /* 1: SEL gehalten (laden), 2: SAVE gehalten (ablegen), 0: spielen */
{
    uint32_t b = plat_buttons();
    return (b >> B_SAVE & 1u) ? 2 : (b >> B_SEL & 1u) ? 1 : 0;
}

static void keys_input(uint32_t keys)
{
    uint32_t k;
    int sm = snap_mode();
    for (k = 0; k < NKEYS; k++) {
        uint32_t bit = 1u << k;
        if (sm && (keys & bit) && !(ui.keys & bit)) {   /* SEL / SAVE gehalten: die Taste ist ein Snapshot */
            int s = snap_of_key(k);
            ui.snap_used = 1;
            if (s >= 0) {
                if (sm == 2)
                    snap_store(s);
                else
                    snap_load(s);
            }
            ui.key_note[k] = -1;
            continue;
        }
        if ((keys & bit) && !(ui.keys & bit)) {
            int note = iclamp(key_base() + (int)k, 0, 127);
            ui.key_note[k] = (int8_t)note;
            e_on(note, (int)touch_vel(k));
            ui.redraw |= R_BASIS;
        } else if (!(keys & bit) && (ui.keys & bit)) {
            if (ui.key_note[k] >= 0)
                e_off(ui.key_note[k]);
            ui.key_note[k] = -1;
            ui.redraw |= R_BASIS;
        }
    }
}

static void button(uint32_t i)
{
    int pg;
    if (i == B_FX) {                     /* VERB, nochmal: VERB 2 */
        page_set(ui.page == PG_VERB ? PG_VERB2 : PG_VERB);
        return;
    }
    for (pg = 0; pg < NPAGES; pg++)
        if (PAGE_BTN[pg] == i) {
            page_set(pg);
            return;
        }
    switch (i) {
    case B_PLAY: hold_set(!set.hold); break;
    case B_REC: ui.rec_t = plat_ms(); break;
    case B_SEQ: ui.seq_t = plat_ms(); break;
    case B_ARP: {
        uint32_t f = plat_lock();
        int on = !fk_frozen();
        fk_freeze(on);
        plat_unlock(f);
        ui.redraw |= R_FOOT;
        app_say("FREEZE", on ? "ON" : "OFF");   /* (Delay und Hall) */
        break;
    }
    case B_SAVE:                         /* SAVE: losgelassen ohne Taste: speichern; mit Taste: ein Snapshot */
    case B_SEL:
        ui.snap_used = 0;
        ui.redraw |= R_READ;
        break;
    case B_OCTDN:
    case B_OCTUP: {
        char t[8] = "";
        set.oct = (uint8_t)iclamp((int)set.oct + (i == B_OCTUP ? 1 : -1), 0, 4);
        dirty();
        if (set.oct > 2)
            text_cat(t, "+");
        int_text((int)set.oct - 2, t);
        app_say("OCTAVE", t);
        ui.redraw |= R_FOOT;
        break;
    }
    case B_GLO:                          /* GLO: VOL (die Pegel in den Fenstern); 1 s gehalten: TIME global / je Algorithmus */
        ui.glo_t = plat_ms();
        break;
    default: break;
    }
}

static void held_buttons(uint32_t btn)
{
    uint32_t now = plat_ms();
    if (!(btn >> B_SAVE & 1u) && (ui.btn >> B_SAVE & 1u)) {   /* SAVE losgelassen */
        if (!ui.snap_used)
            save_now();
        ui.redraw |= R_READ;
    }
    if (!(btn >> B_SEL & 1u) && (ui.btn >> B_SEL & 1u)) {
        if (!ui.snap_used)
            app_say("SNAPSHOTS", "SEL/SAVE + KEY");
        ui.redraw |= R_READ;
    }
    if (ui.rec_t) {
        if (!(btn >> B_REC & 1u)) {
            dice(0);
            ui.rec_t = 0;
        } else if (now - ui.rec_t >= 1000u) {
            dice(1);
            ui.rec_t = 0;
        }
    }
    if (ui.glo_t) {
        if (!(btn >> B_GLO & 1u)) {
            ui.vol = (uint8_t)!ui.vol;
            ui.redraw |= R_HEAD;
            app_say("VOL", ui.vol ? "OUT L / R" : "OFF");
            ui.glo_t = 0;
        } else if (now - ui.glo_t >= 1000u) {
            set.tglob = (uint8_t)!set.tglob;
            if (set.tglob)
                set.time_g = set.p[set.algo][P_TIME];   /* global: der TIME, der gerade klingt, gilt nun für alle */
            push_params();
            dirty();
            app_say("TIME", set.tglob ? "GLOBAL" : "PER ALGO");
            ui.glo_t = 0;
        }
    }
    if (ui.seq_t) {
        if (!(btn >> B_SEQ & 1u)) {
            app_say("SEQ", "HOLD 1 S: INIT");
            ui.seq_t = 0;
        } else if (now - ui.seq_t >= 1000u) {
            factory();
            ui.seq_t = 0;
        }
    }
}

static void input(void)
{
    uint32_t keys, btn = plat_buttons(), i;
    int32_t e;
    touch_poll();
    keys = touch_keys();
    keys_input(keys);
    for (i = 0; i < NB; i++)
        if ((btn >> i & 1u) && !(ui.btn >> i & 1u))
            button(i);
    held_buttons(btn);
    for (i = 0; i < 4u; i++)
        if ((e = plat_enc(EN_K1 + (int)i)) != 0)
            knob_turn((int)i, e);
    if ((e = plat_enc(EN_SELECT)) != 0) {      /* SEED: jede Raste ein neuer Wurf, ringsum */
        int v = (pget(P_SEED) + (int)accel(EN_SELECT, e, 1, 3) + 128 * 4) % 128;
        param_set(P_SEED, v);
        ui.redraw |= R_HEAD;
    }
    if ((e = plat_enc(EN_ALGO)) != 0) {        /* SCAN */
        param_set(P_SCAN, pget(P_SCAN) + coarse(EN_ALGO, e));
        ui.redraw |= R_HEAD;
    }
    if ((e = plat_enc(EN_PRESET)) != 0)        /* der Algorithmus */
        algo_set((set.algo + FK_NALGO + (e > 0 ? 1 : -1)) % FK_NALGO);
    if (btn != ui.btn)
        ui.redraw |= R_FOOT;
    ui.keys = keys;
    ui.btn = btn;
}

void app_input_only(void) { input(); }

static void lights(void)
{
    uint32_t now = plat_ms(), btn = 1u << PAGE_BTN[ui.page], dimb = (1u << NB) - 1u, lit = 0, k;
    if (set.hold)
        btn |= LED_PLAY_GREEN;
    if (fk_frozen())
        btn |= 1u << B_ARP;
    if (set_dirty)
        btn |= 1u << B_SAVE;
    if (ui.vol)
        btn |= 1u << B_GLO;
    if (now - ui.dice_at < 160u)
        btn |= 1u << B_REC;
    if (set.oct != 2)
        btn |= 1u << (set.oct > 2 ? B_OCTUP : B_OCTDN);
    if (snap_mode()) {                   /* SEL / SAVE gehalten: die belegten Snapshot-Tasten, der letzte blinkt */
        uint32_t on = 0, i;
        for (i = 0; i < NSNAP; i++)
            if (set.snaps[i].used && !(set.snap == i + 1u && ((now / 200u) & 1u)))
                on |= 1u << SNAP_KEY[i];
        for (i = 0; i < NSNAP; i++)
            lit |= 1u << SNAP_KEY[i];
        plat_lights(btn | ui.btn, on, dimb & ~(1u << B_PLAY), lit, 1);
        return;
    }
    for (k = 0; k < NKEYS; k++)
        if ((key_base() + (int)k) % 12 == 0)
            lit |= 1u << k;
    plat_lights(btn | (ui.btn & ~(1u << B_PLAY)), ui.keys, dimb & ~(1u << B_PLAY), lit, 1);
}

/* ============================================================== Zeichnen ===
 * Das Panel des VHIKK X, so hochwertig wie es geht: schwarz eloxiertes Aluminium mit feinem Korn, darauf haarfeine
 * goldene Linien (Leiterbahnen, Rahmen, Ornamente), gravierte Serifen-Beschriftung in Gold, rote LED-Fenster; die
 * Regler schwarz und fein gerändelt mit einem weißen Strich, ein goldener Ring darum, der Wert als rotes Licht
 * im Ring. Alles kantengeglättet (ui_gfx.h). Gezeichnet wird immer die ganze Szene, aber nur in den Bereich, der
 * neu muss (ein kleiner Ausschnitt: schnell). */
#undef C_WHITE
#define C_WHITE RGB(238, 236, 228)
#include "ui_gfx.h"

#define GOLD rgb3(212, 176, 104)
#define GOLD_HI rgb3(246, 216, 150)
#define GOLD_DIM rgb3(118, 96, 58)
#define RED rgb3(246, 38, 46)
#define RED_DIM rgb3(64, 10, 14)
#define C_GOLD RGB(212, 176, 104)
#define C_GOLD_HI RGB(246, 216, 150)
#define C_GOLD_DIM RGB(126, 104, 64)
#define C_RED RGB(246, 38, 46)
#define C_INK RGB(18, 17, 15)

#define SCOPE_N 1024u
static float scope_ring[SCOPE_N];
static volatile uint32_t scope_w;

static int32_t g_ox;                     /* der Ausschnitt: links (Bildschirm-x) */
static int32_t g_x0, g_y0, g_x1, g_y1;   /* und seine Grenzen (Bildschirm) */

static int vis(float x0, float y0, float x1, float y1)
{
    return x1 >= (float)g_x0 && x0 < (float)g_x1 && y1 >= (float)g_y0 && y0 < (float)g_y1;
}
#define SX(x) ((x) - (float)g_ox)

static void s_line(float x0, float y0, float x1, float y1, col3 c, float a)
{
    if (vis(x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, (x0 > x1 ? x0 : x1) + 1.0f, (y0 > y1 ? y0 : y1) + 1.0f))
        aa_line(SX(x0), y0, SX(x1), y1, c, a);
}
static void s_disc(float x, float y, float r, col3 c, float a)
{
    if (vis(x - r - 1, y - r - 1, x + r + 1, y + r + 1))
        aa_disc(SX(x), y, r, c, a);
}
static void s_bloom(float x, float y, float r, col3 c, float a)
{
    if (vis(x - r, y - r, x + r, y + r))
        bloom(SX(x), y, r, c, a);
}
static void s_arc(float x, float y, float rm, float w, float a0, float a1, col3 c, float a, float glow)
{
    float R = rm + w + glow + 2.0f;
    if (vis(x - R, y - R, x + R, y + R))
        ring_arc(SX(x), y, rm, w, a0, a1, c, a, glow);
}
static void s_rect(float x, float y, float w, float h, col3 c, float a)   /* ein gefülltes Rechteck (ganze Pixel) */
{
    int32_t i, j;
    if (!vis(x, y, x + w, y + h))
        return;
    for (j = (int32_t)y; j < (int32_t)(y + h); j++)
        for (i = (int32_t)x; i < (int32_t)(x + w); i++)
            px_blend(i - g_ox, j, c, a);
}
/* ein Rahmen mit runden Ecken (1 px, kantengeglättet) */
static void s_frame(float x0, float y0, float x1, float y1, float r, col3 c, float a)
{
    if (!vis(x0 - 1, y0 - 1, x1 + 2, y1 + 2))
        return;
    s_line(x0 + r, y0, x1 - r, y0, c, a);
    s_line(x0 + r, y1, x1 - r, y1, c, a);
    s_line(x0, y0 + r, x0, y1 - r, c, a);
    s_line(x1, y0 + r, x1, y1 - r, c, a);
    if (r > 0.5f) {
        s_arc(x0 + r, y0 + r, r, 1.0f, -90.0f, 0.0f, c, a, 0.0f);
        s_arc(x1 - r, y0 + r, r, 1.0f, 0.0f, 90.0f, c, a, 0.0f);
        s_arc(x1 - r, y1 - r, r, 1.0f, 90.0f, 180.0f, c, a, 0.0f);
        s_arc(x0 + r, y1 - r, r, 1.0f, 180.0f, 270.0f, c, a, 0.0f);
    }
}
/* Text (Bildschirm-x), mit Gravur: ein dunkler Schatten darunter */
static int32_t s_text_w(const felucca_font_t *f, const char *s) { return text_w(f, s); }
static void s_text(float x, float y, const felucca_font_t *f, const char *s, uint16_t c, int engrave)
{
    int32_t w = text_w(f, s);
    if (!vis(x - 2, y - 2, x + (float)w + 2, y + (float)f->h + 2))
        return;
    if (engrave)
        cv_text((int32_t)SX(x) + 1, (int32_t)y + 1, f, s, RGB(0, 0, 0));
    cv_text((int32_t)SX(x), (int32_t)y, f, s, c);
}
static void s_ctext(float cx, float y, const felucca_font_t *f, const char *s, uint16_t c, int engrave)
{
    s_text(cx - (float)(text_w(f, s) / 2), y, f, s, c, engrave);
}

static uint32_t fk_hash_ui(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    return x;
}

/* der Grund: schwarz eloxiertes Aluminium, warm, feines Korn, ein leichter Bürststrich, Licht von oben */
static void bg_fill(int32_t ry0, int32_t h)
{
    int32_t x, y;
    for (y = 0; y < h; y++) {
        int32_t sy = ry0 + y;
        float vy = ((float)sy - 110.0f) / 140.0f;
        uint32_t streak = fk_hash_ui((uint32_t)sy * 2246822519u);
        float st = (float)(streak >> 28) * 0.10f;
        for (x = 0; x < (int32_t)cv_w; x++) {
            int32_t sx = x + g_ox;
            uint32_t n = fk_hash_ui((uint32_t)sx * 73856093u ^ (uint32_t)sy * 19349663u);
            float vx = ((float)sx - 120.0f) / 150.0f, g;
            g = 15.2f * (1.0f - 0.30f * (vx * vx + vy * vy)) - 1.2f * vy + (float)(n >> 29) * 0.42f + st;
            cv_px[(uint32_t)y * cv_w + (uint32_t)x] = swap16(RGB((int)(g + 1.6f), (int)(g + 0.6f), (int)g));
        }
    }
}

/* ---- die Teile ---- */

/* eine gravierte Beschriftung im Rahmen (wie WARP, SPAN ... auf dem Panel) */
static void label_box(float cx, float y, const char *s, uint16_t tc, col3 frame, float a)
{
    float w = (float)s_text_w(&FONT_SERIF_S, s) + 10.0f;
    s_frame(cx - w * 0.5f, y, cx + w * 0.5f, y + 14.0f, 1.0f, frame, a);
    s_ctext(cx, y + 2.0f, &FONT_SERIF_S, s, tc, 1);
}

/* ein Kästchen mit hellem Grund und dunkler Schrift (SEED, SCAN auf dem Panel: grau-oliv) */
static void label_pale(float cx, float y, const char *s)
{
    float w = (float)s_text_w(&FONT_SERIF_S, s) + 10.0f;
    int32_t x0 = (int32_t)(cx - w * 0.5f);
    if (!vis((float)x0, y, (float)x0 + w, y + 14.0f))
        return;
    s_rect((float)x0, y, w, 14.0f, rgb3(122, 128, 108), 1.0f);
    s_frame((float)x0, y, (float)x0 + w, y + 14.0f, 1.0f, GOLD_DIM, 0.9f);
    s_ctext(cx, y + 2.0f, &FONT_SERIF_S, s, RGB(22, 24, 20), 0);
}

/* ein rotes LED-Fenster wie am Modul: Querstreifen hinter Rauchglas; v 0..1 wie viele leuchten, oder ein Text */
static void led_window(float x, float y, float w, float h, float v, const char *txt)
{
    int i, n = (int)((h - 3.0f) / 3.0f);
    if (!vis(x - 4, y - 4, x + w + 4, y + h + 4))
        return;
    s_rect(x, y, w, h, rgb3(26, 6, 8), 1.0f);
    s_frame(x - 0.5f, y - 0.5f, x + w + 0.5f, y + h + 0.5f, 1.0f, GOLD_DIM, 0.8f);
    for (i = 0; i < n; i++) {
        float yy = y + 2.0f + (float)i * 3.0f, lit = txt ? 0.25f : sat01(v * (float)n - (float)(n - 1 - i));
        col3 c = mix3(rgb3(40, 8, 10), RED, lit);
        s_rect(x + 2.0f, yy, w - 4.0f, 2.0f, c, 1.0f);
        if (lit > 0.5f)
            s_bloom(x + w * 0.5f, yy + 1.0f, w * 0.45f, RED, 0.04f * lit);
    }
    if (txt) {
        float tw = (float)s_text_w(&FONT_SERIF_S, txt);
        s_text(x + (w - tw) * 0.5f + 1.0f, y + (h - 12.0f) * 0.5f, &FONT_SERIF_S, txt, RGB(255, 170, 160), 0);
        s_bloom(x + w * 0.5f, y + h * 0.5f, w * 0.5f, RED, 0.10f);
    }
}

/* ein Kippschalter von oben: die Mutter in Gold/Chrom, der Hebel zeigt nach oben, in die Mitte oder nach unten */
static void toggle(float cx, float cy, int pos)
{
    float dy = pos == 0 ? -6.0f : pos == 2 ? 6.0f : 0.0f;
    if (!vis(cx - 12, cy - 14, cx + 12, cy + 14))
        return;
    s_disc(cx, cy, 8.0f, rgb3(58, 56, 52), 1.0f);
    s_disc(cx, cy, 7.0f, rgb3(150, 146, 136), 1.0f);
    s_disc(cx - 1.5f, cy - 1.5f, 4.5f, rgb3(214, 210, 198), 0.5f);
    s_disc(cx, cy, 4.2f, rgb3(40, 40, 38), 1.0f);
    s_line(cx, cy, cx, cy + dy, rgb3(190, 188, 180), 1.0f);
    s_disc(cx, cy + dy, 3.4f, rgb3(176, 174, 166), 1.0f);
    s_disc(cx - 0.8f, cy + dy - 0.8f, 1.6f, rgb3(250, 250, 244), 0.8f);
}

/* der Regler: schwarz, fein gerändelt, eine Fase mit Licht oben links, die Kappe seidenmatt, ein weißer Strich;
 * darum ein goldener Ring und Skalenstriche, der Wert als rotes Licht im Ring (bipolar: von der Mitte aus) */
static void knob(float cx, float cy, float r, float v, int bip, int hot)
{
    float va = -135.0f + 270.0f * sat01(v), a0 = bip ? 0.0f : -135.0f, lo = va < a0 ? va : a0, hi = va < a0 ? a0 : va;
    float ux = fm_sinf(va * 0.0174533f), uy = -fm_cosf(va * 0.0174533f), rt = r * 0.62f;
    int32_t x, y, R = (int32_t)(r + 10.0f), i;
    if (!vis(cx - (float)R, cy - (float)R, cx + (float)R, cy + (float)R))
        return;
    for (i = 0; i <= 10; i++) {           /* die Skala: elf feine goldene Striche */
        float an = (-135.0f + 27.0f * (float)i) * 0.0174533f, sx = fm_sinf(an), sy = -fm_cosf(an);
        float r0 = r + 5.6f, r1 = r + ((i == 0 || i == 5 || i == 10) ? 8.4f : 7.2f);
        s_line(cx + sx * r0, cy + sy * r0, cx + sx * r1, cy + sy * r1, GOLD, (i == 0 || i == 5 || i == 10) ? 0.9f : 0.5f);
    }
    s_arc(cx, cy, r + 3.4f, 1.0f, -180.0f, 180.0f, GOLD, 0.75f, 0.0f);   /* der Goldring */
    s_arc(cx, cy, r + 3.4f, 2.2f, -135.0f, 135.0f, RED_DIM, 0.55f, 0.0f);
    if (hi - lo > 0.8f)                   /* der Wert: rotes Licht im Ring */
        s_arc(cx, cy, r + 3.4f, 2.0f, lo, hi, RED, hot ? 1.0f : 0.8f, hot ? 3.0f : 1.5f);
    for (y = (int32_t)(cy - r - 4.0f); y <= (int32_t)(cy + r + 4.0f); y++)
        for (x = (int32_t)(cx - r - 4.0f); x <= (int32_t)(cx + r + 4.0f); x++) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy, d = fm_sqrtf(dx * dx + dy * dy);
            float sdx = dx - 1.0f, sdy = dy - 2.0f, sd = fm_sqrtf(sdx * sdx + sdy * sdy), cov, an, lam, proj, perp;
            col3 c;
            int32_t px = x - g_ox;
            if (!px_ok(px, y))
                continue;
            if (sd < r + 2.0f && d > r - 0.5f)      /* der Schatten nach unten rechts */
                px_blend(px, y, rgb3(0, 0, 0), sat01((r + 2.0f - sd) / 3.0f) * 0.7f);
            if (d > r + 0.5f)
                continue;
            cov = sat01(r - d + 0.5f);
            an = ang_deg(dx, dy);
            lam = d > 0.5f ? -(dx * 0.6f + dy * 0.8f) / d : 0.0f;   /* das Licht kommt von oben, etwas links */
            if (d > rt + 1.6f) {              /* der Rock: fein gerändelt */
                float kn = fm_cosf(an * 0.0174533f * 48.0f), rim = sat01((d - (r - 1.0f)) / 1.0f);
                float g = 13.0f + 7.0f * lam + 4.5f * kn * (0.5f + 0.5f * sat01(lam + 0.6f)) - 5.0f * rim;
                c = rgb3(g + 0.5f, g, g - 0.5f);
            } else if (d > rt) {              /* die Fase: ein Lichtkranz */
                float g = 22.0f + 40.0f * sat01(lam) * sat01(lam) + 5.0f * lam;
                c = rgb3(g + 1.0f, g, g - 1.0f);
            } else {                          /* die Kappe: matt, leicht gekörnt, ein weicher Glanz */
                float ox = dx + rt * 0.30f, oy = dy + rt * 0.45f, gl = sat01(1.0f - fm_sqrtf(ox * ox + oy * oy) / rt);
                uint32_t n = fk_hash_ui((uint32_t)x * 9781u ^ (uint32_t)y * 6271u);
                float g = 16.0f + 20.0f * gl * gl + (float)(n >> 30) * 0.8f;
                c = rgb3(g + 0.5f, g, g - 0.5f);
            }
            proj = dx * ux + dy * uy;         /* der Strich: weiß, mit runden Enden */
            perp = fabsf_(dx * uy - dy * ux);
            if (proj > r * 0.10f && proj < r - 1.2f) {
                float pc = sat01(1.3f - perp);
                if (pc > 0.0f)
                    c = mix3(c, rgb3(236, 234, 226), pc);
            }
            px_blend(px, y, c, cov);
        }
}

/* ein Ornament: konzentrische Kreise (wie die kleinen Marken auf dem Panel) */
static void ornament(float x, float y)
{
    s_arc(x, y, 4.0f, 0.9f, -180.0f, 180.0f, GOLD_DIM, 0.8f, 0.0f);
    s_arc(x, y, 1.8f, 0.9f, -180.0f, 180.0f, GOLD_DIM, 0.8f, 0.0f);
}
/* ein Zickzack-Band (die Schraffur auf dem Panel) */
static void zigzag(float x0, float x1, float y)
{
    float x;
    for (x = x0; x + 4.0f <= x1; x += 4.0f) {
        s_line(x, y + 3.0f, x + 2.0f, y, GOLD_DIM, 0.7f);
        s_line(x + 2.0f, y, x + 4.0f, y + 3.0f, GOLD_DIM, 0.7f);
    }
}
static void dotted(float x0, float y0, float x1, float y1)
{
    float dx = x1 - x0, dy = y1 - y0, len = fm_sqrtf(dx * dx + dy * dy), t;
    for (t = 0.0f; t <= len; t += 3.0f)
        s_disc(x0 + dx * t / len, y0 + dy * t / len, 0.45f, GOLD_DIM, 0.9f);
}
/* ein Langloch (die Befestigung am Rack) */
static void slot(float cx, float cy)
{
    if (!vis(cx - 12, cy - 6, cx + 12, cy + 6))
        return;
    s_frame(cx - 9.0f, cy - 3.5f, cx + 9.0f, cy + 3.5f, 3.5f, GOLD, 0.85f);
    s_frame(cx - 7.5f, cy - 2.0f, cx + 7.5f, cy + 2.0f, 2.0f, rgb3(10, 10, 10), 0.8f);
}

/* ---- die Lage auf dem Bildschirm ---- */
#define KX0 52.0f
#define KX1 188.0f
#define KY0 98.0f
#define KY1 158.0f
#define KR 15.5f
static float knob_x(int k) { return (k & 1) ? KX1 : KX0; }
static float knob_y(int k) { return (k & 2) ? KY1 : KY0; }

/* der Akku: ein goldener Umriss, darin rotes Licht, stufenlos; leer blinkt er; an USB ein kleiner Blitz */
static int batt_level(void)
{
#ifdef PLAT_HOST
    if (ui.batt_test)
        return ui.batt_test - 2;
#endif
    return plat_battery();
}
static int batt_pct(int lvl)
{
    int32_t raw = plat_battery_raw();
    if (lvl >= 4)
        return 100;
#ifdef PLAT_HOST
    if (ui.batt_test)
        return lvl * 33;
#endif
    if (raw <= 0)
        return lvl * 33;
    raw = raw - 515;
    return raw < 0 ? 0 : raw > 100 ? 100 : (int)raw;
}
/* der Akku, fein gezeichnet, auf ganze Pixel gelegt: ein goldener Rahmen (1 px) mit runden Ecken, innen eine dunkle
 * Fase (1 px), darin die Füllung, auf allen vier Seiten mit genau demselben Abstand; drei LED-Segmente mit Verlauf
 * (oben heller) und einem Glanzlicht, stufenlos bis aufs Pixel; rechts mittig der Pol. Leer (unter 8 %) blinkt er; an
 * USB ein goldener Blitz links daneben. x, y: die linke obere Ecke (ganze Pixel) */
#define BT_W 22                          /* der Körper, außen, in Pixeln */
#define BT_H 12
static void battery(int32_t x, int32_t y, uint32_t now)
{
    int lvl = batt_level(), pct, usb, i, j;
    const int iw = BT_W - 4, ih = BT_H - 4, sw = iw / 3;   /* die Füllung: 18 x 8, drei Segmente zu 6 */
    float w, fx = (float)x, fy = (float)y;
    if (lvl < 0 || !vis(fx - 12.0f, fy - 2.0f, fx + (float)BT_W + 4.0f, fy + (float)BT_H + 2.0f))
        return;
    usb = lvl >= 4;
    pct = batt_pct(lvl);
    w = (float)iw * (float)pct / 100.0f;
    if (!usb && pct < 8 && ((now / 500u) & 1u))
        w = 0.0f;
    /* der Schatten, der Rahmen, die Fase: Linien auf den Pixelmitten */
    s_frame(fx + 1.5f, fy + 1.5f, fx + (float)BT_W + 0.5f, fy + (float)BT_H + 0.5f, 2.5f, rgb3(0, 0, 0), 0.5f);
    s_frame(fx + 0.5f, fy + 0.5f, fx + (float)BT_W - 0.5f, fy + (float)BT_H - 0.5f, 2.5f, GOLD, 0.95f);
    s_frame(fx + 1.5f, fy + 1.5f, fx + (float)BT_W - 1.5f, fy + (float)BT_H - 1.5f, 1.5f, rgb3(64, 50, 26), 0.75f);
    /* der Pol: 2 px breit, mittig (die Zeilen 3 .. BT_H - 4), oben heller */
    for (j = 3; j <= BT_H - 4; j++)
        s_rect(fx + (float)BT_W, fy + (float)j, 2.0f, 1.0f,
               mix3(GOLD_HI, GOLD_DIM, (float)(j - 3) / (float)(BT_H - 7)), j == 3 || j == BT_H - 4 ? 0.6f : 0.95f);
    /* das Glas und die Füllung: Pixel für Pixel, 2 px vom Rand auf allen Seiten */
    for (j = 0; j < ih; j++)
        for (i = 0; i < iw; i++) {
            int32_t px = x + 2 + i, py = y + 2 + j;
            float t = (float)j / (float)(ih - 1), cov;
            col3 glass = mix3(rgb3(44, 10, 12), rgb3(22, 5, 7), t), fill;
            if (!vis((float)px, (float)py, (float)px + 1.0f, (float)py + 1.0f))
                continue;
            px_blend(px - g_ox, py, glass, 1.0f);
            cov = sat01(w - (float)i);
            if (i == sw - 1 || i == 2 * sw - 1)          /* die zwei Fugen zwischen den drei Segmenten */
                cov *= 0.3f;
            if (cov <= 0.0f)
                continue;
            fill = mix3(rgb3(255, 125, 115), mix3(RED, rgb3(150, 12, 20), 0.35f), t);
            px_blend(px - g_ox, py, fill, cov);
        }
    if (w > 0.5f) {
        for (i = 0; i < (int)(w + 0.5f) && i < iw; i++)          /* das Glanzlicht in der obersten Zeile */
            px_glow(x + 2 + i - g_ox, y + 2, rgb3(255, 255, 255), 0.16f);
        s_bloom(fx + 2.0f + w * 0.5f, fy + (float)BT_H * 0.5f, 3.5f + w * 0.6f, RED, 0.12f);
    }
    if (usb) {                                                    /* an USB: ein Blitz links daneben */
        float bx = fx - 8.0f, by = fy + 1.0f;
        s_line(bx + 3.0f, by, bx + 0.5f, by + 5.0f, GOLD_HI, 0.95f);
        s_line(bx + 0.5f, by + 5.0f, bx + 4.0f, by + 5.0f, GOLD_HI, 0.95f);
        s_line(bx + 4.0f, by + 5.0f, bx + 1.5f, by + 10.0f, GOLD_HI, 0.95f);
    }
}

/* der Scope: das echte Ausgangssignal, auf einen Nulldurchgang getriggert, rot hinter Rauchglas */
#define SC_X 90.0f
#define SC_Y 122.0f
#define SC_W 60.0f
#define SC_H 30.0f
static void scope(void)
{
    float pts[60], pk = 0.02f;
    uint32_t w = scope_w, start = w - 600u, i, trig = 0;
    int j;
    if (!vis(SC_X - 3, SC_Y - 3, SC_X + SC_W + 3, SC_Y + SC_H + 3))
        return;
    s_rect(SC_X, SC_Y, SC_W, SC_H, rgb3(20, 5, 7), 1.0f);
    s_frame(SC_X - 0.5f, SC_Y - 0.5f, SC_X + SC_W + 0.5f, SC_Y + SC_H + 0.5f, 1.5f, GOLD, 0.85f);
    for (j = 1; j < 6; j++)               /* das Raster: feine Punkte */
        dotted(SC_X + (float)j * 10.0f, SC_Y + 2.0f, SC_X + (float)j * 10.0f, SC_Y + SC_H - 2.0f);
    s_line(SC_X + 2.0f, SC_Y + SC_H * 0.5f, SC_X + SC_W - 2.0f, SC_Y + SC_H * 0.5f, RED_DIM, 0.9f);
    for (i = 0; i < 300u; i++) {          /* der Auslöser: ein Nulldurchgang nach oben */
        float a = scope_ring[(start + i) % SCOPE_N], b = scope_ring[(start + i + 1u) % SCOPE_N];
        if (a <= 0.0f && b > 0.0f) {
            trig = i;
            break;
        }
    }
    for (j = 0; j < 60; j++) {
        float v = scope_ring[(start + trig + (uint32_t)j * 4u) % SCOPE_N];
        pts[j] = v;
        pk = fabsf_(v) > pk ? fabsf_(v) : pk;
    }
    for (j = 0; j < 59; j++) {
        float g = 0.42f / pk * SC_H, y0 = SC_Y + SC_H * 0.5f - pts[j] * g, y1 = SC_Y + SC_H * 0.5f - pts[j + 1] * g;
        y0 = y0 < SC_Y + 1.0f ? SC_Y + 1.0f : y0 > SC_Y + SC_H - 1.0f ? SC_Y + SC_H - 1.0f : y0;
        y1 = y1 < SC_Y + 1.0f ? SC_Y + 1.0f : y1 > SC_Y + SC_H - 1.0f ? SC_Y + SC_H - 1.0f : y1;
        s_line(SC_X + (float)j, y0 - 0.6f, SC_X + (float)j + 1.0f, y1 - 0.6f, RED, 0.25f);
        s_line(SC_X + (float)j, y0 + 0.6f, SC_X + (float)j + 1.0f, y1 + 0.6f, RED, 0.25f);
        s_line(SC_X + (float)j, y0, SC_X + (float)j + 1.0f, y1, rgb3(255, 120, 110), 1.0f);
    }
    s_bloom(SC_X + SC_W * 0.5f, SC_Y + SC_H * 0.5f, SC_W * 0.55f, RED, 0.05f);
}

/* ein Text, der in w Pixel passt (sonst gekürzt) */
static const char *fit(const char *s, const felucca_font_t *f, int32_t w, char *buf)
{
    uint32_t n = 0;
    while (s[n] && n < 23u) {
        buf[n] = s[n];
        n++;
    }
    buf[n] = 0;
    while (n > 0u && text_w(f, buf) > w)
        buf[--n] = 0;
    return buf;
}

/* ---- die ganze Szene ---- */
static void scene(uint32_t now)
{
    uint8_t p[FK_NP];
    int k, a = set.algo;
    char t[32];
    col3 gl = GOLD;
    all_params(p);
    /* der Rahmen, die Langlöcher, der Titel */
    s_frame(3.5f, 9.5f, 236.5f, 230.5f, 6.0f, gl, 0.85f);
    slot(22.0f, 17.0f);
    slot(218.0f, 17.0f);
    if (vis(80, 0, 160, 22)) {
        float w = (float)s_text_w(&FONT_SERIF_M, "FIKH-S") + 20.0f;
        s_rect(120.0f - w * 0.5f, 2.0f, w, 18.0f, rgb3(16, 15, 14), 1.0f);
        s_frame(120.0f - w * 0.5f, 2.0f, 120.0f + w * 0.5f, 20.0f, 1.0f, gl, 0.95f);
        s_frame(120.0f - w * 0.5f + 2.0f, 4.0f, 120.0f + w * 0.5f - 2.0f, 18.0f, 1.0f, GOLD_DIM, 0.6f);
        s_ctext(120.0f, 4.0f, &FONT_SERIF_M, "FIKH-S", C_GOLD_HI, 1);
    }
    /* die Leiterbahnen: von den Fenstern zu den Reglern, gepunktete Wege, Ornamente */
    s_line(14.0f, 30.0f, 14.0f, 78.0f, GOLD_DIM, 0.7f);
    s_line(14.0f, 78.0f, 28.0f, 78.0f, GOLD_DIM, 0.7f);
    s_line(226.0f, 30.0f, 226.0f, 78.0f, GOLD_DIM, 0.7f);
    s_line(212.0f, 78.0f, 226.0f, 78.0f, GOLD_DIM, 0.7f);
    dotted(KX0 + 26.0f, KY0, 86.0f, KY0);
    dotted(154.0f, KY0, KX1 - 26.0f, KY0);
    dotted(KX0 + 26.0f, KY1, 86.0f, KY1);
    dotted(154.0f, KY1, KX1 - 26.0f, KY1);
    s_line(86.0f, KY0, 86.0f, KY1, GOLD_DIM, 0.55f);
    s_line(154.0f, KY0, 154.0f, KY1, GOLD_DIM, 0.55f);
    ornament(14.0f, 128.0f);
    ornament(226.0f, 128.0f);
    zigzag(44.0f, 92.0f, 233.0f);
    zigzag(148.0f, 196.0f, 233.0f);
    /* SEED und SCAN: die roten Fenster, darunter die hellen Kästchen; dazwischen BANK und die Kippschalter */
    {
        char s[8] = "";
        fk_value_text(P_SEED, p[P_SEED], s);
        if (ui.vol) {                     /* VOL: die Fenster zeigen den Ausgang links und rechts; rot umrandet: übersteuert */
            int clip = now < ui.clip_until;
            led_window(26.0f, 30.0f, 50.0f, 16.0f, ui.mt[0], 0);
            led_window(164.0f, 30.0f, 50.0f, 16.0f, ui.mt[1], 0);
            if (clip) {
                s_frame(25.0f, 29.0f, 77.0f, 47.0f, 1.0f, RED, 1.0f);
                s_frame(163.0f, 29.0f, 215.0f, 47.0f, 1.0f, RED, 1.0f);
            }
            label_pale(51.0f, 50.0f, "OUT L");
            label_pale(189.0f, 50.0f, "OUT R");
        } else {
            led_window(26.0f, 30.0f, 50.0f, 16.0f, 0.0f, s);
            label_pale(51.0f, 50.0f, "SEED");
            led_window(164.0f, 30.0f, 50.0f, 16.0f, (float)p[P_SCAN] / 127.0f, 0);
            label_pale(189.0f, 50.0f, "SCAN");
        }
    }
    {                                     /* die Kippschalter: der Platz in der Bank (BANK 3 wie am Modul: 5, 6, 8, 9) */
        static const uint8_t B3[4] = {4, 5, 7, 8};
        int slot = a < 2 * FK_BANK ? a % FK_BANK : B3[(a - 2 * FK_BANK) & 3];
        toggle(103.0f, 40.0f, slot / 3);
        toggle(137.0f, 40.0f, slot % 3);
    }
    for (k = 0; k < 3; k++) {             /* die Bank-LEDs: die Bank leuchtet */
        float yy = 31.0f + (float)k * 6.0f;
        int on = k == a / FK_BANK;
        s_rect(116.0f, yy, 8.0f, 3.0f, on ? RED : RED_DIM, 1.0f);
        if (on)
            s_bloom(120.0f, yy + 1.5f, 6.0f, RED, 0.35f);
    }
    if (vis(60, 54, 180, 82)) {
        t[0] = 0;
        if (a + 1 < 10)
            text_cat(t, "0");
        int_text(a + 1, t);
        s_ctext(120.0f, 56.0f, &FONT_SERIF_XS, a < FK_BANK ? "BANK 1" : a < 2 * FK_BANK ? "BANK 2" : "BANK 3", C_GOLD_DIM, 1);
        s_text(66.0f, 66.0f, &FONT_SERIF_S, t, C_RED, 0);
        if (text_w(&FONT_SERIF_S, FK_ALGOS[a].name) <= 86)
            s_ctext(124.0f, 66.0f, &FONT_SERIF_S, FK_ALGOS[a].name, C_GOLD_HI, 1);
        else                              /* lange Namen (DIFFUSE CLUSTER): kleiner, damit die Nummer frei bleibt */
            s_ctext(127.0f, 67.0f, &FONT_SERIF_XS, FK_ALGOS[a].name, C_GOLD_HI, 1);
    }
    /* die vier Regler der Seite */
    for (k = 0; k < 4; k++) {
        int pp = PAGE_K[ui.page][k], hot = ui.knob_at[k] && now - ui.knob_at[k] < 800u;
        float cx = knob_x(k), cy = knob_y(k);
        knob(cx, cy, KR, (float)p[pp] / 127.0f, FK_PARAMS[pp].bip, hot);
        label_box(cx, cy + 22.0f, FK_PARAMS[pp].name, hot ? C_RED : C_GOLD, hot ? RED : GOLD, 0.85f);
    }
    /* BASIS: die Note im roten Fenster */
    if (vis(88, 80, 152, 118)) {
        int n = fk_note();
        label_box(120.0f, 80.0f, "BASIS", C_RED, GOLD, 0.85f);
        t[0] = 0;
        if (n >= 0)
            note_text(n, t);
        else
            text_cat(t, "- -");
        s_rect(96.0f, 97.0f, 48.0f, 18.0f, rgb3(26, 6, 8), 1.0f);
        s_frame(95.5f, 96.5f, 144.5f, 115.5f, 1.5f, GOLD_DIM, 0.9f);
        s_ctext(120.0f, 100.0f, &FONT_SERIF_S, t, n >= 0 ? RGB(255, 150, 140) : RGB(110, 30, 34), 0);
        if (n >= 0)
            s_bloom(120.0f, 106.0f, 22.0f, RED, 0.12f * (0.4f + 0.6f * fk_env()));
    }
    scope();
    /* die Anzeige: der Wert, der gerade gedreht wird, sonst eine Meldung, sonst die Seite */
    if (vis(84, 156, 156, 192)) {
        const char *l1, *l2;
        char v[24] = "", v1[24], v2[24];
        int sm = snap_mode();
        if (sm) {                         /* SEL / SAVE gehalten: die acht Plätze */
            l1 = sm == 2 ? "STORE SNAP" : "LOAD SNAP";
            l2 = "";
        } else if (now < ui.read_until && ui.read_p >= 0) {
            l1 = FK_PARAMS[ui.read_p].name;
            l2 = fk_value_text(ui.read_p, p[ui.read_p], v);
        } else if (now < ui.msg_until) {
            l1 = ui.msg[0];
            l2 = ui.msg[1];
        } else {
            l1 = "PAGE";
            l2 = PAGE_NAME[ui.page];
        }
        s_frame(88.5f, 158.5f, 151.5f, 188.5f, 2.0f, GOLD, 0.8f);
        s_ctext(120.0f, 161.0f, &FONT_SERIF_XS, fit(l1, &FONT_SERIF_XS, 60, v1), C_GOLD, 1);
        if (sm) {
            int i;
            for (i = 0; i < NSNAP; i++) {        /* acht LEDs: belegt gold, der letzte rot */
                float x = 96.0f + (float)i * 6.9f;
                int cur = set.snap == (uint8_t)(i + 1), used = set.snaps[i].used;
                s_disc(x, 178.0f, 2.2f, cur && used ? RED : used ? GOLD : rgb3(40, 34, 24), 1.0f);
                if (cur && used)
                    s_bloom(x, 178.0f, 6.0f, RED, 0.45f);
            }
        } else if (text_w(&FONT_SERIF_S, l2) <= 60)
            s_ctext(120.0f, 173.0f, &FONT_SERIF_S, l2, C_RED, 0);
        else
            s_ctext(120.0f, 175.0f, &FONT_SERIF_XS, fit(l2, &FONT_SERIF_XS, 60, v2), C_RED, 0);
    }
    /* die Seiten: vier Kästchen, die aktive rot */
    for (k = 0; k < NTABS; k++) {
        float cx = 30.0f + (float)k * 45.0f;
        int on = k == page_tab(ui.page);
        if (!vis(cx - 23, 194, cx + 23, 212))
            continue;
        s_frame(cx - 21.0f, 196.5f, cx + 21.0f, 209.5f, 1.0f, on ? RED : GOLD_DIM, on ? 0.95f : 0.7f);
        s_ctext(cx, 198.0f, &FONT_SERIF_XS, PAGE_NAME[k], on ? C_RED : C_GOLD_DIM, 1);
        if (on)
            s_bloom(cx, 203.0f, 16.0f, RED, 0.10f);
    }
    /* unten: HOLD und FREEZE als LEDs, der Name, der Akku, die Oktave */
    {
        int hold = set.hold, frz = fk_frozen();
        s_disc(16.0f, 221.0f, 2.3f, hold ? RED : RED_DIM, 1.0f);
        if (hold)
            s_bloom(16.0f, 221.0f, 7.0f, RED, 0.5f);
        s_text(22.0f, 216.0f, &FONT_SERIF_XS, "HOLD", hold ? C_RED : C_GOLD_DIM, 1);
        if (frz || fk_eco_on()) {
            s_disc(54.0f, 221.0f, 2.3f, RED, 1.0f);
            s_bloom(54.0f, 221.0f, 7.0f, RED, 0.5f);
            s_text(60.0f, 216.0f, &FONT_SERIF_XS, frz ? "FREEZE" : "ECO", C_RED, 1);
        } else if (set.verb[P_VMIX - FK_NPA] > 0) {   /* der Hall: sein Modus, klein */
            s_text(54.0f, 216.0f, &FONT_SERIF_XS, FK_VMODE_NAME[fk_vmode_of(set.verb[P_VMODE - FK_NPA])], C_GOLD_DIM, 1);
        }
        if (vis(150, 212, 200, 230)) {           /* die Oktave: rechtsbündig vor dem Akku */
            t[0] = 0;
            text_cat(t, "OCT ");
            if (set.oct > 2)
                text_cat(t, "+");
            int_text((int)set.oct - 2, t);
            s_text(188.0f - (float)text_w(&FONT_SERIF_XS, t), 216.0f, &FONT_SERIF_XS, t, set.oct != 2 ? C_RED : C_GOLD_DIM, 1);
        }
        battery(201, 215, now);                /* rechts, gespiegelt zu HOLD links */
    }
    if (vis(80, 224, 160, 240)) {         /* der Name unten, im Rahmen über der Linie (wie FORGE TME am Modul) */
        float w = (float)s_text_w(&FONT_SERIF_XS, "SWTDR34MZ") + 16.0f;
        s_rect(120.0f - w * 0.5f, 225.0f, w, 12.0f, rgb3(15, 14, 13), 1.0f);
        s_frame(120.0f - w * 0.5f, 225.0f, 120.0f + w * 0.5f, 237.0f, 1.0f, gl, 0.9f);
        s_ctext(120.0f, 226.0f, &FONT_SERIF_XS, "SWTDR34MZ", C_GOLD, 1);
    }
}

/* einen Ausschnitt des Bildschirms neu zeichnen */
static void region(int32_t x0, int32_t y0, int32_t x1, int32_t y1)
{
    int32_t h = y1 - y0, w = x1 - x0;
    if (w <= 0 || h <= 0)
        return;
    if ((uint32_t)(w * h) > APP_CANVAS_PX) {      /* zu groß: in Streifen */
        int32_t step = (int32_t)(APP_CANVAS_PX / (uint32_t)w), y;
        for (y = y0; y < y1; y += step)
            region(x0, y, x1, y + step < y1 ? y + step : y1);
        return;
    }
    cv_begin((uint32_t)w, (uint32_t)h, C_BLACK);
    g_ox = x0;
    g_x0 = x0;
    g_x1 = x1;
    g_y0 = y0;
    g_y1 = y1;
    cv_oy = -y0;
    bg_fill(y0, h);
    scene(plat_ms());
    cv_oy = 0;
    cv_blit((uint32_t)x0, (uint32_t)y0);
}

static void draw(uint32_t m)
{
    int k;
    if (m == R_ALL) {
        region(0, 0, 240, 120);
        region(0, 120, 240, 240);
        return;
    }
    for (k = 0; k < 4; k++)
        if (m & ((uint32_t)R_KNOB0 << k)) {
            int32_t cx = (int32_t)knob_x(k), cy = (int32_t)knob_y(k);
            region(cx - 30, cy - 28, cx + 30, cy + 40);
        }
    if (m & R_HEAD)
        region(10, 24, 230, 79);
    else if (m & R_METER) {
        region(22, 27, 80, 49);
        region(160, 27, 218, 49);
    }
    if (m & R_BASIS)
        region(88, 79, 152, 119);
    if (m & R_SCOPE)
        region((int32_t)SC_X - 2, (int32_t)SC_Y - 2, (int32_t)(SC_X + SC_W) + 3, (int32_t)(SC_Y + SC_H) + 3);
    if (m & R_READ)
        region(86, 156, 154, 191);
    if (m & R_FOOT)
        region(8, 194, 232, 226);
}

/* ---- die Eröffnung: die goldenen Linien zeichnen sich, die Schalter springen, die LEDs gehen an, der Name ---- */
#define INTRO_MS 2600u
static void intro_scene(float t, int32_t y0, int32_t h)
{
    float lines = sat01(t / 1.1f), name = sat01((t - 1.0f) / 0.6f), sub = sat01((t - 1.5f) / 0.5f);
    float cx = 120.0f, cy = 104.0f, r;
    int i;
    g_ox = 0;
    g_x0 = 0;
    g_x1 = 240;
    g_y0 = y0;
    g_y1 = y0 + h;
    cv_oy = -y0;
    bg_fill(y0, h);
    /* der Rahmen wächst von der Mitte oben in beide Richtungen */
    {
        float L = lines * 450.0f, x;
        for (x = 0.0f; x < L && x < 116.0f; x += 1.0f) {
            s_disc(120.0f + x, 9.5f, 0.55f, GOLD, 0.9f);
            s_disc(120.0f - x, 9.5f, 0.55f, GOLD, 0.9f);
        }
        if (L > 116.0f)
            for (x = 0.0f; x < L - 116.0f && x < 221.0f; x += 1.0f) {
                s_disc(236.5f, 9.5f + x, 0.55f, GOLD, 0.9f);
                s_disc(3.5f, 9.5f + x, 0.55f, GOLD, 0.9f);
            }
        if (L > 337.0f)
            for (x = 0.0f; x < L - 337.0f && x < 116.0f; x += 1.0f) {
                s_disc(236.5f - x, 230.5f, 0.55f, GOLD, 0.9f);
                s_disc(3.5f + x, 230.5f, 0.55f, GOLD, 0.9f);
            }
    }
    /* Kreise um die Mitte, die sich öffnen */
    for (i = 0; i < 4; i++) {
        r = 18.0f + (float)i * 14.0f;
        s_arc(cx, cy, r, 1.0f, -180.0f, -180.0f + 360.0f * sat01(lines * 1.4f - (float)i * 0.15f), GOLD_DIM, 0.7f, 0.0f);
    }
    for (i = 0; i < 3; i++) {             /* drei LEDs zählen hoch */
        int on = t > 0.5f + (float)i * 0.18f;
        s_rect(116.0f, 92.0f + (float)i * 8.0f, 8.0f, 3.0f, on ? RED : RED_DIM, 1.0f);
        if (on)
            s_bloom(120.0f, 93.5f + (float)i * 8.0f, 7.0f, RED, 0.4f);
    }
    if (name > 0.0f) {
        uint16_t c = c565(mix3(rgb3(14, 13, 12), GOLD_HI, name));
        float w = (float)s_text_w(&FONT_SERIF_XL, "FIKH-S") + 24.0f;
        s_frame(cx - w * 0.5f, 152.0f, cx + w * 0.5f, 188.0f, 1.5f, mix3(rgb3(14, 13, 12), GOLD, name), 0.95f);
        s_ctext(cx, 156.0f, &FONT_SERIF_XL, "FIKH-S", c, 1);
        s_bloom(cx, 170.0f, 70.0f * name, GOLD, 0.05f * name);
    }
    if (sub > 0.0f) {
        s_ctext(cx, 196.0f, &FONT_SERIF_XS, "EXPERIMENTAL SYNTHESIS", c565(mix3(rgb3(14, 13, 12), GOLD, sub)), 1);
        s_ctext(cx, 214.0f, &FONT_SERIF_XS, "BY SWTDR34MZ", c565(mix3(rgb3(14, 13, 12), GOLD_DIM, sub)), 1);
    }
    cv_oy = 0;
}

static void intro_draw(float t)
{
    cv_begin(240, 120, C_BLACK);
    intro_scene(t, 0, 120);
    cv_blit(0, 0);
    cv_begin(240, 120, C_BLACK);
    intro_scene(t, 120, 120);
    cv_blit(0, 120);
}

/* ------------------------------------------------------------ der Vertrag --- */
void app_init(void)
{
    fk_mem m;
    int i;
    m.dl[0] = mem_dl[0];
    m.dl[1] = mem_dl[1];
    m.ch[0] = mem_ch[0];
    m.ch[1] = mem_ch[1];
    m.ap = mem_ap;
    for (i = 0; i < 4; i++)
        m.comb[i] = mem_cb[i];
    m.wt = mem_wt;
    m.sn = mem_sn;
    m.rv = mem_rv;
    m.rva = mem_rva;
    m.sh = mem_sh;
    settings_load();
    fk_init(&m);
    fk_algo(set.algo);
    {
        uint8_t o[FK_NP];
        all_params(o);
        fk_params(o);
    }
    fk_hold(set.hold);
    for (i = 0; i < NKEYS; i++)
        ui.key_note[i] = -1;
    ui.read_p = -1;
}

static void midi_in(void)                /* im Audio-Interrupt: Noten, Pitch Bend, CC 1 */
{
    uint32_t pkt;
    int port;
    while (plat_midi_in(&pkt, &port)) {
        uint32_t st = (pkt >> 8) & 0xFFu, d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu, ty = st & 0xF0u;
        if (st >= 0xF0u)
            continue;
        if (ty == 0x90u && d2)
            fk_note_on((int)d1, (int)d2);
        else if (ty == 0x80u || ty == 0x90u)
            fk_note_off((int)d1);
        else if (ty == 0xE0u)
            fk_bend(((float)(int)(d2 << 7 | d1) - 8192.0f) * (2.0f / 8192.0f));
        else if (ty == 0xB0u && (d1 == 123u || d1 == 120u))
            fk_all_off();
        else if ((ty == 0xB0u && d1 >= CC_FIRST && d1 < CC_FIRST + 4u * NPAGES) || ty == 0xC0u) {
            if (cq_w - cq_r < CQ)        /* die Regler (CC 20 ...), PROGRAM CHANGE: für app_frame */
                cq[cq_w++ % CQ] = pkt;
        } else if (ty == 0xB0u && d1 == 1u) {
            uint8_t o[FK_NP];
            set.p[set.algo][P_MORPH] = (uint8_t)d2;
            all_params(o);
            fk_params(o);
        }
    }
}

void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    static float bl[FK_BLOCK_MAX], br[FK_BLOCK_MAX];
    float gain = (float)master_q12 * (1.0f / 4096.0f) * 8300000.0f;
    uint32_t i, w;
    if (n > FK_BLOCK_MAX)
        n = FK_BLOCK_MAX;
    midi_in();
    fk_render(bl, br, (int)n);
    w = scope_w;
    for (i = 0; i < n; i++) {
        lr[2 * i] = (int32_t)(bl[i] * gain);
        lr[2 * i + 1] = (int32_t)(br[i] * gain);
        scope_ring[(w + i) % SCOPE_N] = (bl[i] + br[i]) * 0.5f;
    }
    scope_w = w + n;
}

void app_panic(void) { fk_panic(); }

void app_splash(void)                   /* das erste Bild der Eröffnung: sie läuft danach nahtlos weiter */
{
    lcd_fill(0, 0, 240, 240, RGB(14, 13, 12));
    intro_draw(0.0f);
}

void app_ui_init(void)
{
    lcd_fill(0, 0, 240, 240, RGB(14, 13, 12));
    touch_on(1);
    ui.intro = 1;
    ui.intro_at = plat_ms();
    ui.redraw = R_ALL;
    ui.note_drawn = -2;
    ui.batt_drawn = -9;
}

void app_frame(void)
{
    uint32_t now = plat_ms();
    int k;
    if (ui.intro) {
        uint32_t t = now - ui.intro_at;
        if (t < INTRO_MS && !plat_keys() && !plat_buttons()) {
            intro_draw((float)t * 0.001f);
            plat_lights(0, 0, 0, 0, 0);
            return;
        }
        ui.intro = 0;
        ui.keys = plat_keys();
        ui.btn = plat_buttons();
        ui.redraw = R_ALL;
    }
    input();
    cc_queue();                          /* MIDI CC / PROGRAM CHANGE */
    lights();
    ui.frame++;
    if (ann_on() && ann_where()) {
        char t[64] = "FIKH-S. ";
        text_cat(t, FK_ALGOS[set.algo].name);
        text_cat(t, ". ");
        text_cat(t, PAGE_NAME[ui.page]);
        ann_say(t, 0, ANN_NOW);
    }
    ann_tick(now);
    if (ui.vol && !(ui.frame % 3u)) {    /* VOL: die Pegel, in dB (-48 .. 0), ~20 Bilder pro Sekunde */
        int c;
        for (c = 0; c < 2; c++) {
            float pk = fk_meter(c), db = pk > 1e-5f ? 6.0206f * fm_log2f(pk) : -96.0f;
            ui.mt[c] = (db + 48.0f) / 48.0f;
            ui.mt[c] = ui.mt[c] < 0.0f ? 0.0f : ui.mt[c] > 1.0f ? 1.0f : ui.mt[c];
        }
        if (fk_clipped())
            ui.clip_until = now + 600u;
        ui.redraw |= R_METER;
    }
    if (!(ui.frame % 3u))                /* der Scope: ~20 Bilder pro Sekunde */
        ui.redraw |= R_SCOPE;
    {
        int nd = fk_note() * 4 + (int)(fk_env() * 3.0f);
        if (nd != ui.note_drawn) {
            ui.note_drawn = nd;
            ui.redraw |= R_BASIS;
        }
    }
    {   /* der Akku */
        int lvl = batt_level(), key = lvl < 0 ? -1 : lvl * 1000 + batt_pct(lvl) + (int)((now / 500u) & 1u) * 300;
        if (key != ui.batt_drawn) {
            ui.batt_drawn = key;
            ui.redraw |= R_FOOT;
        }
    }
    for (k = 0; k < 4; k++)
        if (ui.knob_at[k] && now - ui.knob_at[k] >= 800u) {
            ui.knob_at[k] = 0;
            ui.redraw |= (uint32_t)R_KNOB0 << k;
        }
    if (ui.read_until && now >= ui.read_until) {
        ui.read_until = 0;
        ui.redraw |= R_READ;
    }
    if (ui.msg_until && now >= ui.msg_until) {
        ui.msg_until = 0;
        ui.redraw |= R_READ;
    }
    /* die Last: bleibt sie eine Sekunde über 88 %, rechnet die Engine mit weniger Oszillatoren (ECO) */
    if (now - ui.load_at >= 500u) {
        ui.load_at = now;
        if (plat_cpu_pct() > 88u && !fk_eco_on()) {
            if (++ui.hot >= 2) {
                fk_eco(1);
                app_say("ECO MODE", "CPU HIGH");
                ui.redraw |= R_FOOT;
            }
        } else {
            ui.hot = 0;
        }
    }
    /* speichern: auf SAVE (leise geblendet), sonst von selbst, wenn es still ist */
    if (ui.saving) {
        if (fk_ducked() || now - ui.save_at > 200u) {
            set.magic = SET_MAGIC;
            if (plat_store_save(OBJ_SETTINGS, &set, sizeof set) == 0) {
                set_dirty = 0;
                app_say("SAVED", "");
            } else {
                app_say("SAVE", "FAILED");
            }
            fk_duck(0);
            ui.saving = 0;
        }
    } else if (set_dirty && now - dirty_at > 2000u && fk_level() < 0.0015f && fk_env() < 0.001f) {
        set.magic = SET_MAGIC;
        if (plat_store_save(OBJ_SETTINGS, &set, sizeof set) == 0)
            set_dirty = 0;
    }
    if (ui.redraw) {
        uint32_t r = ui.redraw;
        ui.redraw = 0;
        draw(r);
    }
}

#ifdef PLAT_HOST
int app_expect(const char *what, int *got)
{
    if (!strncmp(what, "kv", 2) && what[2] >= '0' && what[2] <= '5' && what[3] >= '0' && what[3] <= '3') {   /* kvPK: Seite P, Regler K */
        *got = pget(PAGE_K[what[2] - '0'][what[3] - '0']);
        return 1;
    }
    if (!strncmp(what, "batt", 4) && what[4] >= '0' && what[4] <= '9') {   /* battN: den Akku vorgeben (Tests) */
        ui.batt_test = (uint8_t)(what[4] - '0');
        ui.redraw |= R_FOOT;
        *got = 0;
        return 1;
    }
    if (!strcmp(what, "page"))
        *got = ui.page;
    else if (!strcmp(what, "algo"))
        *got = set.algo;
    else if (!strcmp(what, "engine_algo"))
        *got = fk_cur_algo();
    else if (!strcmp(what, "note"))
        *got = fk_note();
    else if (!strcmp(what, "hold"))
        *got = set.hold;
    else if (!strcmp(what, "freeze"))
        *got = fk_frozen();
    else if (!strcmp(what, "oct"))
        *got = set.oct;
    else if (!strcmp(what, "dirty"))
        *got = set_dirty;
    else if (!strcmp(what, "snap"))
        *got = set.snap;
    else if (!strncmp(what, "snapused", 8))  /* snapusedN: Platz N (1..8) belegt */
        *got = set.snaps[(atoi(what + 8) - 1) & 7].used;
    else if (!strcmp(what, "eco"))
        *got = fk_eco_on();
    else if (!strncmp(what, "level_x1000_ge", 14))   /* level_x1000_geN: der Ausgang mindestens N/1000 (1) */
        *got = (int)(fk_level() * 1000.0f) >= atoi(what + 14);
    else if (!strcmp(what, "level_x1000"))
        *got = (int)(fk_level() * 1000.0f);
    else if (what[0] == 'p' && what[1] >= '0' && what[1] <= '9')
        *got = pget(atoi(what + 1) % FK_NP);
    else
        return 0;
    return 1;
}
#endif
