/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 RemoteFM1 contributors */
/* (2026-11-29, the owner's) Schwung instruments on the firmware slots (RFM_MOVE_CAP_INST; instr.c, fw.c): the
 * capability off, the browser's second list and its memory, a slot's own layout (the firmware's kept), the knob pages,
 * the knobs' SETs, values past 127, the step locks (when they sound, when they are let go, never the knob's own value,
 * never the kit's), copies across the kit's border, a project of a build before, what an older build sees, a refused
 * one, the words. Writes inst_*.pbm / .leds (the screens, the LEDs) into the working directory. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "move_int.h"
#include "v2.h"
#include "moveremote/client.h"
#include "rfm1cs/move.h"

#define CAPS (RFM_MOVE_CAPS_ALL | RFM_MOVE_CAP_PROJFW | RFM_MOVE_CAP_KIT | RFM_MOVE_CAP_INST)

/* ---- the actions, logged */
static rfm_move_act_t A[8192];
static char AID[8192][RFM_MOVE_FW_ID_MAX];
static int nact;
static char said[16384];
static void on_act(void *ctx, const rfm_move_act_t *a)
{
    (void)ctx;
    if (a->kind == RFM_MOVE_ACT_SAY) {
        if (strlen(said) < sizeof said - 300)
            snprintf(said + strlen(said), sizeof said - strlen(said), "%s|", (const char *)a->data);
        return;
    }
    if (nact < (int)(sizeof A / sizeof A[0])) {
        snprintf(AID[nact], sizeof AID[0], "%.*s", a->data && a->len < 32 ? (int)a->len : 0, a->data ? (const char *)a->data : "");
        A[nact] = *a, A[nact].data = NULL, nact++;
    }
}
static void clear(void) { nact = 0, said[0] = 0; }
static int count(int kind)
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        n += A[i].kind == kind;
    return n;
}
static int count_op(int op, int param)
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        n += A[i].kind == RFM_MOVE_ACT_INST && A[i].op == op && (param < 0 || A[i].param == param);
    return n;
}
static int find(int kind)
{
    int i;
    for (i = 0; i < nact && A[i].kind != kind; i++) {}
    return i < nact ? i : -1;
}
static const rfm_move_act_t *last_op(int op)
{
    int i;
    for (i = nact - 1; i >= 0; i--)
        if (A[i].kind == RFM_MOVE_ACT_INST && A[i].op == op)
            return &A[i];
    return NULL;
}

/* ---- the fake Move */
static rfm_move_t M;
static uint32_t now_ms;
static void raw(uint8_t st, uint8_t d1, uint8_t d2)
{
    const uint8_t pkt[4] = { (uint8_t)(st >> 4), st, d1, d2 };
    mr_event_t ev;
    mr_decode(pkt, 0, &ev);
    rfm_move_input(&M, &ev, now_ms += 5);
}
static void adv_ms(uint32_t ms)
{
    while (ms) {
        const uint32_t k = ms < 10 ? ms : 10;
        rfm_move_seq_advance(&M, k * 48, 48000);
        now_ms += k, ms -= k;
    }
}
static void pad(int p, int vel) { raw(vel ? 0x90 : 0x80, (uint8_t)(MR_NOTE_PAD0 + p), (uint8_t)vel); }
static void hit(int p) { pad(p, 100), pad(p, 0); }
static void step(int s, int down) { raw(down ? 0x90 : 0x80, (uint8_t)(MR_NOTE_STEP0 + s), down ? 127 : 0); }
static void button(int cc, int down) { raw(0xB0, (uint8_t)cc, down ? 127 : 0); }
static void press(int cc) { button(cc, 1), button(cc, 0); }
static void knob(int k, int d) { raw(0xB0, (uint8_t)(MR_CC_KNOB1 + k), (uint8_t)(d & 127)); }
static void touch(int k, int on) { raw(on ? 0x90 : 0x80, (uint8_t)k, on ? 127 : 0); }
static void jog(int d) { raw(0xB0, MR_CC_JOG, (uint8_t)(d & 127)); }
static void jog_click(void) { raw(0xB0, MR_CC_JOG_CLICK, 127), raw(0xB0, MR_CC_JOG_CLICK, 0); }
static void track(int t, int down) { button(MR_CC_TRACK1 - t, down); }
static void tap_track(int t) { track(t, 1), track(t, 0); }
static void hold_track(int t) { track(t, 1), adv_ms(RFM_MOVE_TAP_MS + 20); }
static void rest(void) { adv_ms(RFM_MOVE_POPUP_MS + 50), now_ms += RFM_MOVE_DOUBLE_MS; }
static int cell_pad(int cell) { return (3 - cell / 8) * 8 + cell % 8; }
static void browser(int t) { rest(), tap_track(t), tap_track(t), rest(), clear(); }

/* ---- the lists: three firmwares (one a favourite), 40 instruments (a second bank), Plaits among them */
#define NF 3
#define NI 40
static rfm_move_fw_t E[NF + NI];
static char IID[NI][32], INM[NI][32];
#define PLAITS (NF + 20)
static void list_make(void)
{
    static const char *const FI[NF] = { "choralroot", "felucca", "ripple" }, *const FN[NF] = { "ChoralRoot", "Felucca", "Ripple" };
    int i;
    memset(E, 0, sizeof E);
    for (i = 0; i < NF; i++)
        E[i].id = FI[i], E[i].name = FN[i], E[i].version = E[i].installed = "1.0", E[i].cats = 1, E[i].desc = "A firmware.";
    for (i = 0; i < NI; i++) {
        snprintf(IID[i], sizeof IID[i], "sw-inst%02d", i), snprintf(INM[i], sizeof INM[i], "Inst %02d", i);
        E[NF + i].id = IID[i], E[NF + i].name = INM[i], E[NF + i].version = E[NF + i].installed = "1.2", E[NF + i].inst = 1;
        E[NF + i].cat = 255, E[NF + i].abbrev = i & 1 ? NULL : "XY", E[NF + i].desc = "A test instrument.";
    }
    snprintf(IID[20], sizeof IID[20], "sw-plaits"), snprintf(INM[20], sizeof INM[20], "Plaits");
    E[PLAITS].version = E[PLAITS].installed = "0.5.1", E[PLAITS].abbrev = "PL";
    E[PLAITS].desc = "Macro oscillator with 24 synthesis engines, based on Mutable Instruments Plaits";
}

/* ---- Plaits' parameters (the mock-up's values), then one of each kind: a preset number past 127, one past a lock's
 * byte, one without locks, a small whole number, a long word */
static const char *const ENG[] = { "VA VCF", "Phase Dist", "Strng", "A very long engine word" };
enum { P_ENG, P_HARM, P_TIMB, P_MORPH, P_DECAY, P_COLOR, P_FM, P_AUX, P_PRESET, P_BIG, P_NOLK, P_OCT, P_LAST, NPAR = P_LAST + 1 };
static const rfm_move_fx_param_t PAR[NPAR] = {
    { .name = "Engine", .nwords = 4, .words = ENG, .short_name = "Engin" },
    { .name = "Harmonics", .short_name = "Harm", .lo = 0, .hi = 100, .imax = 100, .def = 50 },
    { .name = "Timbre", .short_name = "Timbr", .lo = 0, .hi = 100, .imax = 100 },
    { .name = "Morph", .short_name = "Morph", .lo = 0, .hi = 100, .imax = 100 },
    { .name = "Decay", .short_name = "Decay", .lo = 0, .hi = 100, .imax = 100 },
    { .name = "LPG Color", .short_name = "Color", .lo = 0, .hi = 100, .imax = 100 },
    { .name = "FM", .short_name = "FM", .lo = 0, .hi = 100, .imax = 100 },
    { .name = "Aux mix", .short_name = "Aux", .lo = 0, .hi = 100, .imax = 100 },
    { .name = "Preset", .lo = 0, .hi = 200, .imax = 200 },
    { .name = "Big", .lo = 0, .hi = 5000, .imax = 5000, .unit = "ms" },
    { .name = "Wide", .nolock = 1 },
    { .name = "Octave", .lo = -3, .hi = 3, .imax = 6, .def = 3 },
    { .name = "Cutoff", .lo = 0, .hi = 1, .decimals = 2 },
};
static const rfm_move_fx_page_t PG[2] = { { "Plaits", { 0, 1, 2, 3, 4, 5, 6, 7 } },
                                          { "More", { P_PRESET, P_BIG, P_NOLK, P_OCT, P_LAST, -1, -1, -1 } } };
static const rfm_move_fx_module_t MD = { "Plaits", NPAR, PAR, 2, PG };
static const uint16_t VAL[NPAR] = { 2, 50, 32, 71, 40, 64, 0, 25, 10, 100, 5, 3, 64 };

static void slots(const char *a, const char *b, const char *c)
{
    const char *ids[RFM_MOVE_FW_SLOTS];
    ids[0] = a, ids[1] = b, ids[2] = c;
    rfm_move_fw_slots(&M, ids);
}
static void fresh_caps(int caps)
{
    list_make();
    now_ms = 1000;
    rfm_move_init(&M, NULL, on_act, NULL);
    rfm_move_fw_caps(&M, caps);
    rfm_move_fw_list(&M, E, NF + NI);
    slots("choralroot", "", "");
    rest(), clear();
}
static void fresh(void) { fresh_caps(CAPS); }
static void plaits(int slot)                            /* the host loads it (FW_LOAD answered) */
{
    char id[3][32];
    int s;
    for (s = 0; s < 3; s++)
        snprintf(id[s], sizeof id[s], "%s", s == slot ? "sw-plaits" : M.fw.slot_id[s]);
    slots(id[0], id[1], id[2]);
    rfm_move_inst_module(&M, slot, &MD, VAL, NPAR);
}
/* Plaits on slot 1, its track view, the sequencer's track 1 (routed to slot 1 only), its first page */
static void page1(void)
{
    static const int F[3] = { 0x000F, 0x00F0, 0x0F00 };
    fresh();
    rfm_move_route_set(&M, F, NULL);
    plaits(0);
    rest(), jog(1), rest();
    CHECK(rfmv_inst_page(&M) == 0);
    clear();
}

/* ---- the screen and the LEDs */
static uint8_t SCR[MR_SCREEN_BYTES];
static void screen(void) { rfm_move_screen(&M, NULL, SCR); }
static int px(int x, int y) { return SCR[(y >> 3) * 128 + x] >> (y & 7) & 1; }
static void leds(uint8_t w[RFM_MOVE_NLEDS][3])
{
    rfm_move_led_t o[RFM_MOVE_NLEDS];
    int i, n;
    memset(w, 0, RFM_MOVE_NLEDS * 3);
    rfm_move_leds_invalidate(&M);
    n = rfm_move_leds(&M, o, RFM_MOVE_NLEDS);
    for (i = 0; i < n && n == RFM_MOVE_NLEDS; i++)
        w[i][0] = o[i].r, w[i][1] = o[i].g, w[i][2] = o[i].b;
}
static int lit(uint8_t w[RFM_MOVE_NLEDS][3], int i) { return w[i][0] || w[i][1] || w[i][2]; }
static void shot(const char *name)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    char p[80];
    FILE *f;
    int x, y, i;
    screen();
    snprintf(p, sizeof p, "inst_%s.pbm", name);
    if ((f = fopen(p, "w"))) {
        fprintf(f, "P1\n128 64\n");
        for (y = 0; y < 64; y++)
            for (x = 0; x < 128; x++)
                fprintf(f, "%d%c", px(x, y), x == 127 ? '\n' : ' ');
        fclose(f);
    }
    leds(w);
    snprintf(p, sizeof p, "inst_%s.leds", name);
    if ((f = fopen(p, "w"))) {
        for (i = 0; i < RFM_MOVE_NLEDS; i++)
            fprintf(f, "%d %d %d %d\n", i, w[i][0], w[i][1], w[i][2]);
        fclose(f);
    }
}
/* text drawn at x, y (1x, font5x7, v 1 white on black) is on the screen: the mock-ups' exact places */
static int text_is(int x, int y, const char *s, int k, int v)
{
    static mr_canvas_t a;
    int i, j;
    if (!v)
        v2_R(&a, 0, 0, 128, 64, 1);
    else
        mr_gfx_clear(&a, 0);
    v2_T(&a, x, y, s, k, v);
    for (j = y; j < y + 7 * k; j++)
        for (i = x; i < x + (int)strlen(s) * 6 * k - k; i++)
            if (a.px[j][i] != px(i, j))
                return 0;
    return 1;
}
static int big_at(int y, const char *s)                 /* 3x, centred (either rounding of an odd width) */
{
    const int w = (int)strlen(s) * 18 - 3;
    return text_is(64 - w / 2, y, s, 3, 1) || text_is(64 - w / 2 - 1, y, s, 3, 1);
}
static int tw(const char *s) { return (int)strlen(s) * 6 - 1; }

/* ================================================================ the capability off === */
static void t_off(void)
{
    static rfm_move_t B;
    uint8_t a[RFM_MOVE_SETTINGS_BYTES], b[RFM_MOVE_SETTINGS_BYTES];
    uint8_t *p1 = malloc(RFM_MOVE_PROJECT_MAX), *p2 = malloc(RFM_MOVE_PROJECT_MAX);
    int n1, n2, i;
    rfm_move_settings_t s;
    fresh_caps(CAPS & ~RFM_MOVE_CAP_INST);
    CHECK(!(rfm_move_fw_caps_get(&M) & RFM_MOVE_CAP_INST) && !rfmv_inst_cap(&M));
    /* the click with nothing selected does nothing, an instrument is in no list */
    browser(0);
    CHECK(M.seq.projects && M.fw.sel < 0);
    for (i = 0; i < NF + NI; i++)
        CHECK(rfmv_fw_list_len(&M) == NF);
    screen();
    memcpy(b, SCR, sizeof b);
    jog_click();
    screen();
    CHECK(!memcmp(b, SCR, sizeof b) && !M.s.fw_inst && M.fw.lst == 0 && !nact);
    /* an id that starts as an instrument's is an id */
    slots("sw-plaits", "", "");
    CHECK(!rfm_move_inst_slot(&M, 0) && !rfmv_inst(&M, 0));
    rfm_move_inst_module(&M, 0, &MD, VAL, NPAR);
    CHECK(rfm_move_inst_value(&M, 0, 1) < 0 && rfmv_inst_target(&M, 0) < 0);
    CHECK(rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_CHROMA) == 0 && rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_FM1) == 0);
    CHECK(M.s.slot[0].lay == RFM_MOVE_LAY_FM1 && M.s.mode == RFM_MOVE_MODE_FM1);
    /* the settings' bytes: bit 3 only when set; the size as before */
    rfm_move_settings_default(&s);
    rfm_move_save(&s, a);
    s.fw_inst = 1;
    CHECK(rfm_move_save(&s, b) == 138);
    for (i = 0, n1 = 0; i < RFM_MOVE_SETTINGS_BYTES; i++)
        n1 += a[i] != b[i];
    CHECK(n1 == 1 && RFM_MOVE_SETTINGS_BYTES == 138);
    CHECK(rfm_move_load(&s, b, sizeof b) == 0 && s.fw_inst == 1 && !s.low_top && !s.fw_play && !s.pop_half);
    CHECK(rfm_move_load(&s, a, sizeof a) == 0 && s.fw_inst == 0);
    /* a project's flags byte: 1, as before; with the capability 3, and nothing else differs */
    rfm_move_init(&B, NULL, NULL, NULL), rfm_move_fw_caps(&B, CAPS & ~RFM_MOVE_CAP_INST);
    n1 = rfm_move_project_save(&B, p1, RFM_MOVE_PROJECT_MAX);
    rfm_move_init(&B, NULL, NULL, NULL), rfm_move_fw_caps(&B, CAPS);
    n2 = rfm_move_project_save(&B, p2, RFM_MOVE_PROJECT_MAX);
    CHECK(n1 == n2 && p1[5] == 1 && p2[5] == 3 && p1[4] == p2[4] && p1[4] == 20);
    for (i = 0; i < n1 - 4; i++)
        if (i != 5)
            CHECK(p1[i] == p2[i]);
    /* caps is a byte: 128 neither cut nor made negative */
    CHECK(rfm_move_fw_caps_get(&B) == CAPS && CAPS > 127);
    free(p1), free(p2);
}

/* ================================================================ the browser === */
static void t_browser(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3], st[RFM_MOVE_SETTINGS_BYTES];
    int i, n;
    fresh();
    browser(0);
    CHECK(M.seq.projects && M.fw.lst == 0 && rfmv_fw_list_len(&M) == NF);
    shot("1_firmwares");
    leds(w);
    CHECK(lit(w, RFM_MOVE_L_PAD0 + cell_pad(0)) && !lit(w, RFM_MOVE_L_PAD0 + cell_pad(NF)));
    CHECK(lit(w, RFM_MOVE_L_STEP0 + 2) && lit(w, RFM_MOVE_L_WHITE0 + W_MUTE));
    /* the click: the pads at once, the name a second, the settings told */
    rfm_move_set_speech_default(&M, RFM_MOVE_SPEECH_ON), rfm_move_set_speech(&M, 1), clear();
    jog_click();
    CHECK(M.fw.lst == 1 && M.s.fw_inst == 1 && count(RFM_MOVE_ACT_SETTINGS) == 1 && !count(RFM_MOVE_ACT_FW_LOAD));
    CHECK(strstr(said, "Instruments") != NULL);
    leds(w);
    for (i = 0; i < 32; i++)
        CHECK(lit(w, RFM_MOVE_L_PAD0 + i));
    shot("2_switch");
    CHECK(text_is(11, 22, "nstrument", 2, 1));   /* (130 wide, centred) */
    CHECK(px(66, 57) && px(93, 61) && !px(34, 57) && px(34, 59) && px(61, 60) && !px(34, 61));   /* (the two marks) */
    CHECK(rfmv_fw_list_len(&M) == NI);
    adv_ms(RFM_MOVE_POPUP_MS + 20);
    shot("3_instruments");
    CHECK(text_is(3, 5, "XY", 1, 1) && text_is(19, 5, "I0", 1, 1));   /* (its abbrev; none: from its name) */
    /* the steps: Favourites, All and Random; the rest dark and dead, the catalog too */
    leds(w);
    for (i = 1; i <= 16; i++)
        CHECKF(lit(w, RFM_MOVE_L_STEP0 + i - 1) == (i == 1 || i == 2 || i == 13), "step %d", i);
    CHECK(!lit(w, RFM_MOVE_L_WHITE0 + W_MUTE) && !lit(w, RFM_MOVE_L_WHITE0 + W_CAPTURE));
    clear();
    step(2, 1), step(2, 0), step(15, 1), step(15, 0), press(MR_CC_MUTE);
    CHECK(!M.s.fw_filter && !M.fw.catalog && rfmv_fw_list_len(&M) == NI && !M.fw.steps_down);
    rest();
    /* the second bank; kept as the lists switch */
    press(MR_CC_RIGHT), rest();
    CHECK(M.fw.bank[1] == 1);
    jog_click(), rest();
    CHECK(M.fw.lst == 0 && M.fw.bank[1] == 0 && rfmv_fw_list_len(&M) == NF);
    jog_click(), rest();
    CHECK(M.fw.lst == 1 && M.fw.bank[1] == 1);
    press(MR_CC_LEFT), rest();
    /* Random: an instrument, every time */
    for (i = 0; i < 40; i++) {
        step(12, 1), step(12, 0), adv_ms(300);
        CHECK(M.fw.sel >= NF);
    }
    press(MR_CC_BACK), rest();
    CHECK(M.seq.projects && M.fw.sel < 0);              /* (Back: nothing selected; not out of the view) */
    /* one selected: the click loads it (no switch), and so does a double tap */
    hit(cell_pad(20)), rest();
    CHECK(M.fw.sel == PLAITS);
    shot("4_name");
    CHECK(text_is(0, 0, "Plaits", 2, 1) && text_is(0, 22, "Macro oscillator with", 1, 1) &&
          text_is(0, 32, "24 synthesis engines,", 1, 1) && text_is(0, 42, "based on Mutable", 1, 1) &&
          text_is(0, 56, "Instrument 0.5.1", 1, 1));
    CHECK(px(112, 0) && px(127, 12) && px(119, 4) && px(121, 8) && !px(114, 3));
    /* a favourite, its colour */
    press(MR_CC_SAMPLE), rest();
    CHECK(M.fw.nfav == 1);
    touch(0, 1), knob(0, RFM_MOVE_LIST_TICKS), touch(0, 0), rest();
    CHECK(M.fw.rec[M.fw.fav[0]].color > 0);
    clear(), jog_click();
    CHECK(count(RFM_MOVE_ACT_FW_LOAD) == 1 && M.fw.lst == 1);
    i = find(RFM_MOVE_ACT_FW_LOAD);
    CHECK(i >= 0 && !strcmp(AID[i], "sw-plaits") && A[i].slot == 0);
    plaits(0);
    rfm_move_fw_progress(&M, "sw-plaits", 100);
    rest(), clear();
    hit(cell_pad(21)), hit(cell_pad(21));
    CHECK(count(RFM_MOVE_ACT_FW_LOAD) == 1 && !strcmp(AID[find(RFM_MOVE_ACT_FW_LOAD)], "sw-inst21"));
    rfm_move_fw_progress(&M, "sw-inst21", RFM_MOVE_FW_FAILED), rest();
    press(MR_CC_BACK), rest();
    /* Favourites is per list: the instrument's favourite never among the firmwares */
    step(0, 1), step(0, 0), rest();
    CHECK(rfmv_fw_list_len(&M) == 1);
    jog_click(), rest();
    CHECK(M.fw.lst == 0 && M.fw.all_auto && rfmv_fw_list_len(&M) == NF);   /* (no favourite firmware: All) */
    hit(cell_pad(1)), press(MR_CC_SAMPLE), rest();
    press(MR_CC_BACK), rest();
    jog_click(), rest();
    CHECK(M.fw.lst == 1 && !M.fw.all_auto && rfmv_fw_list_len(&M) == 1);
    jog_click(), rest();
    CHECK(M.fw.lst == 0 && rfmv_fw_list_len(&M) == 1 && M.fw.nfav == 2);
    /* the catalog has no instruments, the click there keeps its job */
    press(MR_CC_MUTE), rest();
    CHECK(M.fw.catalog && rfmv_fw_list_len(&M) == NF);
    jog_click();
    CHECK(M.fw.lst == 0 && M.fw.catalog);
    press(MR_CC_MUTE), rest();
    jog_click(), rest();
    /* remembered: out and in, and over a restart */
    press(MR_CC_BACK), rest();
    CHECK(!M.seq.projects && M.s.fw_inst == 1);
    browser(0);
    CHECK(M.fw.lst == 1);
    rfm_move_save(&M.s, st);
    {
        static rfm_move_settings_t s;
        CHECK(rfm_move_load(&s, st, sizeof st) == 0);
        rfm_move_init(&M, &s, on_act, NULL);
        rfm_move_fw_caps(&M, CAPS), rfm_move_fw_list(&M, E, NF + NI), slots("choralroot", "", "");
        browser(0);
        CHECK(M.seq.projects && M.fw.lst == 1 && rfmv_fw_list_len(&M) == NI);
        /* no instruments installed: always Firmwares, the click nothing new; the setting kept for when there are */
        rfm_move_fw_list(&M, E, NF);
        CHECK(M.fw.lst == 0 && M.s.fw_inst == 1 && rfmv_fw_list_len(&M) == NF);
        rest(), clear(), jog_click();
        CHECK(M.fw.lst == 0 && !nact && M.s.fw_inst == 1);
    }
    /* the random project takes firmwares only */
    {
        char ids[RFM_MOVE_FW_SLOTS][RFM_MOVE_FW_ID_MAX];
        rfm_move_fw_list(&M, E, NF + NI);
        for (i = 0; i < 30; i++) {
            n = rfmv_fw_pick_installed(&M, ids);
            CHECK(n == 3 && !rfmv_inst_id(&M, ids[0]) && !rfmv_inst_id(&M, ids[1]) && !rfmv_inst_id(&M, ids[2]));
        }
    }
}

/* ================================================================ the layout === */
/* the held Track's screen is today's (the coordinator's decision 3): the title names the instrument, its layout, the
 * key, and all 16 tracks: a 6 x 5 block for one that reaches the slot, a 2 x 2 dot for one that does not, the line
 * under the one selected for it. Read off the screen's own pixels, for each track */
static void menu_as_now(int slot, const char *name, const char *lay)
{
    char key[40], sn[24];
    int i, x, y;
    screen();
    rfmv_tcase(rfm_move_scale_name(M.s.scale), sn, sizeof sn);
    snprintf(key, sizeof key, "%s %s", rfmv_note_names[M.s.root % 12], sn);
    CHECK(text_is(0, 0, name, 2, 1) && text_is(0, 17, lay, 2, 1) && text_is(0, 34, key, 2, 1));
    for (i = 0; i < RFM_MOVE_SEQ_TRACKS; i++) {
        const int reach = M.seq.fx.ffilt[slot] >> i & 1, sel = M.s.lock[slot] == i;
        for (y = 53; y < 62; y++)
            for (x = 0; x < 8; x++) {
                const int blk = x >= 1 && x <= 6 && y < 58, dot = (x == 3 || x == 4) && (y == 55 || y == 56);
                const int line = sel && y >= 60 && x >= 1 && x <= 6;
                CHECKF(px(i * 8 + x, y) == ((reach ? blk : dot) || line), "track %d, x %d y %d", i + 1, x, y);
            }
    }
}
static void t_layout(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    uint8_t *b = malloc(RFM_MOVE_PROJECT_MAX);
    int n, i;
    fresh();
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1 && M.s.slot[0].lay == RFM_MOVE_LAY_FM1);
    plaits(0);
    CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_SCALE);
    CHECK(M.s.slot[0].lay == RFM_MOVE_LAY_FM1);         /* (the firmware's: kept) */
    rest(), clear();
    /* nothing reaches the FM-1 layout or a takeover: the menu, a host's calls */
    CHECK(rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_FM1) == -1 && rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_TK) == -1);
    rfm_move_set_mode(&M, RFM_MOVE_MODE_FM1);
    CHECK(M.s.mode == RFM_MOVE_MODE_SEQ);
    rfm_move_set_mode(&M, RFM_MOVE_MODE_TAKEOVER);
    CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_tk_shown(&M) < 0);
    rfm_move_set_takeover(&M, 0, RFM_MOVE_TK_ALL, "X");   /* (a claim that should not be there) */
    rfm_move_set_mode(&M, RFM_MOVE_MODE_TAKEOVER);
    CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_tk_shown(&M) < 0);
    rfm_move_set_takeover(&M, 0, 0, NULL);
    rest(), hold_track(0);
    shot("6_menu");
    menu_as_now(0, "Plaits", "Scale");
    leds(w);
    CHECK(!lit(w, RFM_MOVE_L_PAD0 + 24) && !lit(w, RFM_MOVE_L_PAD0 + 25));
    for (i = 26; i < 32; i++)
        CHECKF(lit(w, RFM_MOVE_L_PAD0 + i), "pad %d", i);   /* (Scale .. Octave, States, Latch) */
    for (i = 0; i < 24; i++)
        CHECKF(lit(w, RFM_MOVE_L_PAD0 + i), "scale pad %d", i);
    for (i = 0; i < RFM_MOVE_NSTEPS; i++)
        CHECKF(lit(w, RFM_MOVE_L_STEP0 + i), "track step %d", i);
    hit(24), hit(25);
    CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_SCALE);
    {   /* its steps and scales work as they do for a firmware: both screens, some tracks off it, another selected */
        static const int F[3] = { 0x8005, 0x0F00, 0xFFFF };
        const int was = M.s.scale, r = M.s.lock[0];
        int sp = 0;
        rfm_move_route_set(&M, F, NULL);
        step(2, 1), step(2, 0), rest();
        CHECK(M.s.lock[0] == 2 && r != 2);
        menu_as_now(0, "Plaits", "Scale");
        while (rfmv_scale_of_pad(sp) == was || strlen(rfm_move_scale_name(rfmv_scale_of_pad(sp))) > 7)
            sp++;
        hit(sp);
        CHECK(M.s.scale == rfmv_scale_of_pad(sp) && M.s.scale != was);
        rest();
        menu_as_now(0, "Plaits", "Scale");
    }
    hit(28);                                            /* Drum */
    track(0, 0), rest();
    CHECK(rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_DRUM && M.s.layout == RFM_MOVE_LAYOUT_DRUM && M.s.slot[0].lay == RFM_MOVE_LAY_FM1);
    /* saved: the firmware's layout, and the track's the instrument's; a project's load brings both back, with no FM-1
     * layout meanwhile */
    n = rfm_move_project_save(&M, b, RFM_MOVE_PROJECT_MAX);
    CHECK(n > 0);
    {
        rfm_move_init(&M, NULL, on_act, NULL);
        rfm_move_fw_caps(&M, CAPS), rfm_move_fw_list(&M, E, NF + NI), slots("", "", "");
        CHECK(M.s.mode == RFM_MOVE_MODE_FM1);
        clear();
        CHECK(rfm_move_project_load(&M, 0, b, (uint32_t)n) == 0);
        i = find(RFM_MOVE_ACT_PROJECT_FW);
        CHECK(i >= 0 && !strcmp(AID[i], "sw-plaits"));
        CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_proj_fw_loading(&M));   /* (on its way: already its layout) */
        rfm_move_proj_fw(&M, 0, 10), adv_ms(50);
        CHECK(M.s.mode == RFM_MOVE_MODE_SEQ);
        plaits(0), rfm_move_proj_fw(&M, 0, RFM_MOVE_PFW_READY), adv_ms(50);
        CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_DRUM &&
              M.s.layout == RFM_MOVE_LAYOUT_DRUM && M.s.slot[0].lay == RFM_MOVE_LAY_FM1);
        /* missing: the slot empty, its id kept by the next save */
        clear();
        CHECK(rfm_move_project_load(&M, 0, b, (uint32_t)n) == 0);
        slots("", "", ""), rfm_move_proj_fw(&M, 0, RFM_MOVE_PFW_MISSING), adv_ms(50);
        {
            char ids[RFM_MOVE_FW_SLOTS][RFM_MOVE_FW_ID_MAX];
            rfmv_pfw_saved_ids(&M, ids);
            CHECK(!strcmp(ids[0], "sw-plaits") && !M.fw.slot_id[0][0]);
        }
    }
    /* a firmware loaded there again gets its own layout back; with a note layout of its own the instrument starts on it */
    fresh();
    plaits(0), hold_track(0), hit(27), track(0, 0), rest();
    CHECK(rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_CHROMA);
    slots("felucca", "", ""), rest();
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1 && rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_FM1);
    hold_track(0), hit(29), track(0, 0), rest();        /* (Octave: the firmware's) */
    plaits(0);
    CHECK(rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_OCTAVE);
    hold_track(0), hit(28), track(0, 0), rest();
    CHECK(rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_DRUM && M.s.slot[0].lay == RFM_MOVE_LAY_OCTAVE);
    slots("felucca", "", ""), rest();
    CHECK(rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_OCTAVE && M.s.layout == RFM_MOVE_LAYOUT_OCTAVE);
    /* .. its takeover too (the host takes the claims away just before the instrument comes) */
    fresh();
    rfm_move_set_takeover(&M, 0, RFM_MOVE_TK_ALL, "Chords");
    CHECK(rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_TK) == 0);
    rfm_move_set_takeover(&M, 0, 0, NULL);
    plaits(0), rest();
    CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_tk_shown(&M) < 0);
    slots("choralroot", "", "");
    rfm_move_set_takeover(&M, 0, RFM_MOVE_TK_ALL, "Chords"), rest();
    CHECK(rfm_move_slot_layout(&M, 0) == RFM_MOVE_LAY_TK && rfm_move_tk_shown(&M) == 0);
    /* a slot switched to; the library at a start, before the list */
    fresh();
    slots("choralroot", "sw-plaits", "");
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1);
    tap_track(1), rest();
    CHECK(M.fw.active == 1 && M.s.mode == RFM_MOVE_MODE_SEQ && M.s.slot[1].lay == RFM_MOVE_LAY_FM1);
    tap_track(0), rest();
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1);
    {
        static uint8_t lib[RFM_MOVE_FW_LIB_BYTES];
        uint32_t k;
        slots("sw-gone", "", "");
        k = rfm_move_fw_library_save(&M, lib, sizeof lib);
        rfm_move_init(&M, NULL, on_act, NULL);
        CHECK(rfm_move_fw_library(&M, lib, k) == 0);
        rfm_move_fw_caps(&M, CAPS);
        CHECK(M.s.mode == RFM_MOVE_MODE_SEQ && rfm_move_inst_slot(&M, 0));   /* (not listed: still an instrument's) */
    }
    free(b);
}

/* ================================================================ the knob pages === */
static void t_pages(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    int n, cur, i;
    page1();
    shot("5_page");
    {   /* the mock-up's 5, to the pixel */
        static const char *const N[8] = { "Engin", "Harm", "Timbr", "Morph", "Decay", "Color", "FM", "Aux" };
        static const char *const V[8] = { "Strng", "50", "32", "71", "40", "64", "0", "25" };
        CHECK(text_is(1, 1, "Plaits", 1, 0) && text_is(127 - tw("1/2"), 1, "1/2", 1, 0));
        for (i = 0; i < 8; i++) {
            const int x = (i % 4) * 32, y = 12 + (i / 4) * 24;
            CHECKF(text_is(x + 16 - tw(N[i]) / 2, y, N[i], 1, 1) && text_is(x + 16 - tw(V[i]) / 2, y + 10, V[i], 1, 1), "cell %d", i);
        }
        CHECK(px(0, 60) && px(61, 63) && !px(62, 63) && !px(63, 62) && px(64, 62) && px(125, 63) && !px(64, 61));
    }
    leds(w);
    for (i = 0; i < 8; i++)
        CHECK(lit(w, RFM_MOVE_L_RING0 + i) && w[RFM_MOVE_L_RING0 + i][0] > w[RFM_MOVE_L_RING0 + i][2]);   /* (orange) */
    /* TRIG, its two pages, the four banks: no FM-1, no ENGINE; the strip has those cells */
    rfmv_kpage_cells(&M, &n, &cur);
    CHECK(n == 7 && cur == 1);
    jog(1), rest();
    CHECK(rfmv_inst_page(&M) == 1);
    shot("5_page2");
    CHECK(text_is(127 - tw("2/2"), 1, "2/2", 1, 0));
    leds(w);
    CHECK(lit(w, RFM_MOVE_L_RING0 + 4) && !lit(w, RFM_MOVE_L_RING0 + 5) && !lit(w, RFM_MOVE_L_RING0 + 7));
    jog(1), rest();
    CHECK(rfmv_seq_kpage(&M) == 3 && rfmv_inst_page(&M) < 0);
    jog(10), rest();
    CHECK(rfmv_seq_kpage(&M) == 6);
    jog(-20), rest();
    CHECK(rfmv_seq_kpage(&M) == 0);
    jog(1), rest();
    CHECK(rfmv_inst_page(&M) == 0);
    /* the jog's click: nothing (no page list, no FM-1 takeover) */
    clear(), jog_click();
    CHECK(rfmv_inst_page(&M) == 0 && !nact && !M.seq.fwp_full && !M.seq.ep_list);
    /* the words */
    rfm_move_set_speech_default(&M, RFM_MOVE_SPEECH_ON), rfm_move_set_speech(&M, 1), clear();
    jog(1);
    CHECKF(strstr(said, "Plaits, More, page 2 of 2"), "%s", said);
    rest(), clear(), touch(0, 1);
    CHECKF(strstr(said, "Preset: 10"), "%s", said);
    touch(0, 0), rest(), clear();
    /* each track's page is remembered, and back when its instrument is */
    jog(1), rest();
    jog(-1), rest();
    CHECK(rfmv_inst_page(&M) == 1);
    slots("felucca", "", ""), rest();
    CHECK(rfmv_inst_page(&M) < 0 && M.s.mode == RFM_MOVE_MODE_FM1);
    plaits(0), rest();
    CHECK(rfmv_inst_page(&M) == 1);
    /* a track left on the FM-1 page comes to the instrument's first (never the FM-1 one) */
    fresh();
    rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_SCALE), rest(), jog(1), rest();
    CHECK(M.seq.fwp == 1);
    plaits(0), rest();
    CHECK(!M.seq.fwp && rfmv_inst_page(&M) == 0 && !rfmv_fwp_live(&M));
    clear(), knob(0, 3), adv_ms(20);
    CHECK(!count(RFM_MOVE_ACT_TURN));
    /* no parameters: TRIG and the banks */
    rfm_move_inst_module(&M, 0, &(rfm_move_fx_module_t){ .name = "Plaits" }, NULL, 0), rest();
    rfmv_kpage_cells(&M, &n, &cur);
    CHECK(n == 5 && rfmv_inst_page(&M) < 0 && !M.seq.fwp);
    rfm_move_inst_module(&M, 0, NULL, NULL, 0), rest();
    rfmv_kpage_cells(&M, &n, &cur);
    CHECK(n == 5);
    /* a firmware's track: as ever (TRIG, FM-1, four banks) */
    slots("felucca", "", "");
    rfm_move_set_slot_layout(&M, 0, RFM_MOVE_LAY_SCALE), rest();
    rfmv_kpage_cells(&M, &n, &cur);
    CHECK(n == 6);
    /* the target: the slot played when the track reaches it, else the lowest it reaches; the kit's track none */
    {
        static const int F[3] = { 0xFFFF, 0xFFFF, 0 };
        fresh();
        rfm_move_route_set(&M, F, NULL);
        slots("felucca", "sw-plaits", "");
        CHECK(M.fw.active == 0 && rfmv_inst_target(&M, 2) < 0);
        tap_track(1), rest();
        CHECK(rfmv_inst_target(&M, 2) == 1);
        M.kit.route = 0xF000;
        CHECK(rfmv_inst_target(&M, 12) < 0 && rfmv_inst_target(&M, 11) == 1);
    }
}

/* ================================================================ the values === */
static void t_values(void)
{
    const rfm_move_act_t *a;
    uint16_t v[NPAR];
    int i, n = 0;
    page1();
    /* a touch: an FX parameter's popup, the value as big however it reads */
    touch(1, 1);
    shot("7_touch");
    CHECK(text_is(1, 1, "Plaits", 1, 0) && big_at(17, "50") && text_is(64 - tw("Harmonics") / 2, 49, "Harmonics", 1, 1));
    /* turns: merged to the latest, sent at the next advance's frame 0 */
    for (i = 0; i < 5; i++)
        knob(1, 2);
    CHECK(!count(RFM_MOVE_ACT_INST) && rfm_move_inst_value(&M, 0, P_HARM) == 60);
    rfm_move_seq_advance(&M, 128, 48000);
    CHECK(count(RFM_MOVE_ACT_INST) == 1 && (a = last_op(RFM_MOVE_INST_SET)) && a->param == P_HARM && a->value == 60 &&
          a->slot == 0 && a->frame == 0);
    rfm_move_seq_advance(&M, 128, 48000);
    CHECK(count(RFM_MOVE_ACT_INST) == 1);
    for (i = 0; i < 100; i++)
        knob(1, 1);
    screen();
    CHECK(big_at(17, "100"));       /* (3x at 100 as at 50) */
    touch(1, 0), rest();
    CHECK(rfm_move_inst_value(&M, 0, P_HARM) == 100);
    /* a list: a word every few ticks, round; a long word: all its values at 2x, cut on the page, never into the next */
    touch(0, 1), clear();
    knob(0, RFM_MOVE_LIST_TICKS - 1);
    CHECK(rfm_move_inst_value(&M, 0, P_ENG) == 2);
    knob(0, 1);
    CHECK(rfm_move_inst_value(&M, 0, P_ENG) == 3);
    shot("7_longword");
    touch(0, 0), rest();
    screen();
    CHECK(text_is(16 - tw("A ver") / 2, 22, "A ver", 1, 1));
    for (i = 12; i < 60; i++)
        CHECK(!px(i < 36 ? 31 : 0, i));                 /* (the first row: a column apart from the next cell) */
    touch(0, 1), knob(0, RFM_MOVE_LIST_TICKS), touch(0, 0);
    CHECK(rfm_move_inst_value(&M, 0, P_ENG) == 0);
    /* every value of a whole number past 127 is reachable, both ends */
    jog(1), rest(), clear();
    {
        uint8_t seen[201] = { 0 };
        for (i = 0; i < 20; i++)
            knob(0, -20);
        for (i = 0; i < 400; i++)
            seen[rfm_move_inst_value(&M, 0, P_PRESET)] = 1, knob(0, 1);
        for (i = 0; i <= 200; i++)
            n += seen[i];
        CHECKF(n == 201, "%d", n);
        rfm_move_seq_advance(&M, 128, 48000);
        CHECK((a = last_op(RFM_MOVE_INST_SET)) && a->value == 200);
    }
    for (i = 0; i < 400; i++)
        knob(1, 1);
    CHECK(rfm_move_inst_value(&M, 0, P_BIG) == 5000);
    button(MR_CC_SHIFT, 1), knob(1, -1), button(MR_CC_SHIFT, 0);
    CHECK(rfm_move_inst_value(&M, 0, P_BIG) == 4999 && !M.seq.shift_lock);
    rest(), screen();
    /* the host's values: one turned here just now keeps its own, the others follow */
    memcpy(v, VAL, sizeof v);
    v[P_BIG] = 7, v[P_HARM] = 9;
    knob(1, -1);
    n = rfm_move_inst_value(&M, 0, P_BIG);
    rfm_move_inst_values(&M, 0, v, NPAR);
    CHECK(rfm_move_inst_value(&M, 0, P_BIG) == n && rfm_move_inst_value(&M, 0, P_HARM) == 9);
    adv_ms(RFM_MOVE_INST_OWN_MS + 50);
    rfm_move_inst_values(&M, 0, v, NPAR);
    CHECK(rfm_move_inst_value(&M, 0, P_BIG) == 7);
    v[P_PRESET] = 60000;                                /* (a host's mistake: clamped) */
    rfm_move_inst_values(&M, 0, v, NPAR);
    CHECK(rfm_move_inst_value(&M, 0, P_PRESET) == 200);
    /* a gap does nothing; nothing of it is the project's */
    clear(), rest(), touch(7, 1), knob(7, 5), touch(7, 0), adv_ms(20);
    CHECK(!count(RFM_MOVE_ACT_INST) && !rfmv_pop_up(&M, POP_IPK));
}

/* ================================================================ the step locks === */
#define LK(p) (RFM_MOVE_INST_LOCK0 + (p))
static int cl(void) { return SEQ_CLIP(M.seq.sel_track, M.seq.tr[M.seq.sel_track].sel); }
static void note_at(int tr, int s, int micro)
{
    CHECK(rfmv_seq_note_put(&M, SEQ_CLIP(tr, 0), s, 60 + s % 8, 100, 12, micro) == 0);
    M.seq.tr[tr].active = 0;
}
static int F_AT;                                        /* frames since the log began */
static void run_ticks(int ticks)                        /* 120 BPM at 48000: 250 frames a tick; a call a tick */
{
    while (ticks--) {
        int k = nact;
        rfm_move_seq_advance(&M, 250, 48000);
        for (; k < nact; k++)
            A[k].frame += (uint32_t)F_AT;
        F_AT += 250;
    }
}
static void play(void) { clear(), F_AT = 0, rfmv_seq_start(&M); }
/* the value of parameter p a synth would have at the i-th note-on of the log: -1 the knob's own */
static int at_note(int i, int p)
{
    int k, v = -1, n = 0;
    for (k = 0; k < nact; k++) {
        if (A[k].kind == RFM_MOVE_ACT_INST && A[k].param == p)
            v = A[k].op == RFM_MOVE_INST_LOCK ? A[k].value : A[k].op == RFM_MOVE_INST_FREE ? -1 : v;
        if (A[k].kind == RFM_MOVE_ACT_MIDI && (A[k].bytes[0] & 0xF0) == 0x90 && A[k].bytes[2] && n++ == i)
            return v;
    }
    return -99;
}
static int at_end(int p)
{
    int k, v = -1;
    for (k = 0; k < nact; k++)
        if (A[k].kind == RFM_MOVE_ACT_INST && A[k].param == p)
            v = A[k].op == RFM_MOVE_INST_LOCK ? A[k].value : A[k].op == RFM_MOVE_INST_FREE ? -1 : v;
    return v;
}
static void bpm120(void) { M.seq.bpm10 = 1200, M.seq.clock_mode = RFM_MOVE_CLOCK_INTERNAL; }

static void t_lock_edit(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    int c, i;
    page1();
    c = cl();
    note_at(0, 4, 0);
    rest(), clear();
    step(4, 1), adv_ms(RFM_MOVE_SEQ_HOLD_MS + 20);
    knob(1, 10), knob(1, 10);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_HARM)) == 70 && rfm_move_inst_value(&M, 0, P_HARM) == 50);
    rfm_move_seq_advance(&M, 128, 48000);
    CHECK(!count(RFM_MOVE_ACT_INST));                   /* (a lock is no SET: the knob's own value untouched) */
    shot("8_lockpopup");
    rest();
    shot("8_lock");                                     /* the step's values: the locked one's padlock, the rest dim */
    CHECK(text_is(1, 1, "Step 5", 1, 0) && text_is(48 - 19 / 2 + 8, 22, "70", 1, 1));
    CHECK(text_is(80 - tw("32") / 2, 22, "32", 1, 1) && text_is(80 - tw("Timbr") / 2, 12, "Timbr", 1, 1));
    leds(w);
    CHECK(w[RFM_MOVE_L_RING0 + 1][0] > 4 * w[RFM_MOVE_L_RING0 + 2][0] && lit(w, RFM_MOVE_L_RING0 + 2));
    /* Delete, the held knob's: as a CC lock's */
    touch(1, 1), button(MR_CC_DELETE, 1);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_HARM)) == -1);
    button(MR_CC_DELETE, 0), touch(1, 0);
    knob(1, 3);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_HARM)) == 53);
    button(MR_CC_DELETE, 1), knob(1, 1), button(MR_CC_DELETE, 0);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_HARM)) == -1);
    knob(1, 3), knob(0, RFM_MOVE_LIST_TICKS);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_ENG)) == 3);
    step(4, 0), rest();
    CHECK(rfmv_seq_find(&M, c, 4, 64) >= 0);            /* (the hold never toggles the step) */
    /* Delete held + the knob's touch: every lock of it in the clip */
    rfmv_seq_lock_set(&M, c, 9, LK(P_HARM), 5), rfmv_seq_group(&M);
    button(MR_CC_DELETE, 1), touch(1, 1), touch(1, 0), button(MR_CC_DELETE, 0);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_HARM)) == -1 && rfmv_seq_lock_get(&M, c, 9, LK(P_HARM)) == -1 &&
          rfmv_seq_lock_get(&M, c, 4, LK(P_ENG)) == 3);
    press(MR_CC_UNDO);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_HARM)) == 53 && rfmv_seq_lock_get(&M, c, 9, LK(P_HARM)) == 5);
    rest();
    /* a list's ticks, both ways; a later step pressed meanwhile is the note's length, as ever (one step is held) */
    step(4, 1), adv_ms(RFM_MOVE_SEQ_HOLD_MS + 20);
    knob(0, -2), knob(0, -RFM_MOVE_LIST_TICKS + 2);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_ENG)) == 2);
    knob(0, RFM_MOVE_LIST_TICKS), step(6, 1);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_ENG)) == 3 && M.seq.step_held == 1u << 4);
    step(6, 0), step(4, 0), rest();
    /* no locks on one past a byte, one the host says has none, one too slow: nothing changes, shown dim */
    jog(1), rest(), clear();
    step(4, 1), adv_ms(RFM_MOVE_SEQ_HOLD_MS + 20);
    knob(1, 5), knob(2, 5);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_BIG)) == -1 && rfmv_seq_lock_get(&M, c, 4, LK(P_NOLK)) == -1);
    rfm_move_inst_nolock(&M, 0, P_OCT), knob(3, RFM_MOVE_LIST_TICKS);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_OCT)) == -1 && rfm_move_inst_value(&M, 0, P_OCT) == 3);
    knob(0, 50), knob(0, 50), knob(0, 30);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_PRESET)) == 140);   /* (past 127: fits a lock's byte) */
    knob(0, 60), knob(0, 60);
    CHECK(rfmv_seq_lock_get(&M, c, 4, LK(P_PRESET)) == 200);
    rest();
    shot("8_nolock");
    leds(w);
    CHECK(w[RFM_MOVE_L_RING0 + 1][0] < 16 && w[RFM_MOVE_L_RING0 + 1][0] < w[RFM_MOVE_L_RING0 + 4][0]);
    rfm_move_seq_advance(&M, 128, 48000);
    CHECK(!count(RFM_MOVE_ACT_INST) && rfm_move_inst_value(&M, 0, P_BIG) == 100);
    step(4, 0), rest();
    /* copied, cut and pasted, duplicated, doubled, undone: as a CC lock */
    rfmv_seq_group(&M);
    rfmv_seq_copy_step(&M, c, 4), M.seq.clip_step = 4, rfmv_seq_paste_step(&M, c, 11);
    CHECK(rfmv_seq_lock_get(&M, c, 11, LK(P_PRESET)) == 200);
    rfmv_seq_clip_dup(&M, c, SEQ_CLIP(5, 3));
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(5, 3), 11, LK(P_PRESET)) == 200);
    rfmv_seq_copy_clip(&M, c), rfmv_seq_paste_clip(&M, SEQ_CLIP(2, 2));
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(2, 2), 11, LK(P_PRESET)) == 200);
    CHECK(rfmv_seq_clip_double(&M, c) == 0 && rfmv_seq_lock_get(&M, c, 27, LK(P_PRESET)) == 200);
    press(MR_CC_UNDO);
    CHECK(rfmv_seq_lock_get(&M, c, 11, LK(P_PRESET)) == -1 && rfmv_seq_lock_get(&M, c, 4, LK(P_PRESET)) == 200);
    for (i = 0; i < M.seq.nlocks; i++)
        CHECK(M.seq.locks[i].clip == c);
}

static void t_lock_play(void)
{
    int i, n;
    page1(), bpm120();
    /* a lock on step 3 of 1, 3, 5: before its note, in the same frame, gone at step 5's, the knob's own value sent back */
    note_at(0, 0, 0), note_at(0, 2, 0), note_at(0, 4, 0);
    rfmv_seq_lock_set(&M, 0, 2, LK(P_HARM), 90);
    play(), run_ticks(16 * 24 + 2);
    CHECK(at_note(0, P_HARM) == -1 && at_note(1, P_HARM) == 90 && at_note(2, P_HARM) == -1 && at_note(3, P_HARM) == -1);
    for (i = 0; i < nact && !(A[i].kind == RFM_MOVE_ACT_INST && A[i].op == RFM_MOVE_INST_LOCK); i++) {}
    CHECK(i + 1 < nact && A[i + 1].kind == RFM_MOVE_ACT_MIDI && A[i + 1].frame == A[i].frame && A[i].slot == 0);
    CHECK(count_op(RFM_MOVE_INST_LOCK, -1) == 1 && count_op(RFM_MOVE_INST_FREE, -1) == 1);
    CHECK(last_op(RFM_MOVE_INST_FREE)->value == 50 && rfm_move_inst_value(&M, 0, P_HARM) == 50);
    /* gone on the very next step (step 4, which has no note) */
    CHECK(last_op(RFM_MOVE_INST_FREE)->frame - last_op(RFM_MOVE_INST_LOCK)->frame == 24 * 250);
    rfmv_seq_stop(&M);
    /* a Stop in the middle of it: the knob's own value at once; a second Stop sends nothing more */
    play(), run_ticks(2 * 24 + 6);
    CHECK(at_end(P_HARM) == 90);
    rfmv_seq_stop(&M);
    CHECK(at_end(P_HARM) == -1);
    n = nact, rfmv_seq_stop(&M);
    CHECK(nact == n);
    /* a loop of one step: it stays (one LOCK), and goes with the Stop */
    rfmv_seq_loop_set(&M, 0, 2, 1);
    play(), run_ticks(10 * 24);
    CHECK(count_op(RFM_MOVE_INST_LOCK, -1) == 1 && !count_op(RFM_MOVE_INST_FREE, -1) && at_note(5, P_HARM) == 90);
    rfmv_seq_stop(&M);
    CHECK(at_end(P_HARM) == -1);
    rfmv_seq_loop_set(&M, 0, 0, 16);
    /* micro-timing, swing and ratchets: each hit hears its own step's value, nothing is left */
    for (i = -12; i <= 11; i++) {
        int g, r;
        for (g = 0; g <= 150; g += 75)
            for (r = 1; r <= 8; r += 3) {
                int h, k, hits = 0;
                M.seq.groove = (uint8_t)g;
                rfmv_seq_clip_clear(&M, 0);
                note_at(0, 2, 0), note_at(0, 3, i), note_at(0, 4, -i - 1);
                rfmv_seq_lock_set(&M, 0, 2, LK(P_TIMB), 20);
                rfmv_seq_lock_set(&M, 0, 3, LK(P_TIMB), 30);
                if (r > 1) {
                    rfmv_seq_lock_set(&M, 0, 2, RFM_MOVE_TRIG_RATCHET, r);
                    rfmv_seq_lock_set(&M, 0, 3, RFM_MOVE_TRIG_RATCHET, r);
                }
                play(), run_ticks(15 * 24);
                for (k = h = 0; k < nact; k++)
                    if (A[k].kind == RFM_MOVE_ACT_MIDI && (A[k].bytes[0] & 0xF0) == 0x90 && A[k].bytes[2]) {
                        const int want = A[k].bytes[1] == 62 ? 20 : A[k].bytes[1] == 63 ? 30 : -1;
                        CHECKF(at_note(h, P_TIMB) == want, "micro %d groove %d ratchet %d hit %d: %d not %d", i, g, r, h,
                               at_note(h, P_TIMB), want);
                        h++, hits++;
                    }
                CHECK(hits >= 3 && at_end(P_TIMB) == -1);
                rfmv_seq_stop(&M);
            }
    }
    M.seq.groove = 0;
    /* a locked step that does not play (its chance, a mute, a solo elsewhere): nothing, and what was there let go */
    rfmv_seq_clip_clear(&M, 0);
    note_at(0, 0, 0), note_at(0, 1, 0);
    rfmv_seq_lock_set(&M, 0, 0, LK(P_FM), 11), rfmv_seq_lock_set(&M, 0, 1, LK(P_FM), 22);
    rfmv_seq_lock_set(&M, 0, 1, RFM_MOVE_TRIG_COND, RFM_MOVE_COND_FILL);
    play(), run_ticks(40);
    CHECK(count_op(RFM_MOVE_INST_LOCK, -1) == 1 && at_end(P_FM) == -1);
    rfmv_seq_stop(&M);
    play(), run_ticks(6);
    CHECK(at_end(P_FM) == 11);
    M.seq.tr[0].mute = 1, run_ticks(1);
    CHECK(at_end(P_FM) == -1);
    M.seq.tr[0].mute = 0, rfmv_seq_stop(&M);
    /* a clip change, a track stopped, the routing away (kept, and back when routed back), another slot played */
    play(), run_ticks(6);
    M.seq.tr[0].queued = -1, M.seq.launch_q = RFM_MOVE_LQ_INSTANT, run_ticks(1);
    CHECK(at_end(P_FM) == -1 && M.seq.tr[0].active < 0);
    rfmv_seq_stop(&M);
    /* clip to clip: gone as the new one starts, not only at its first note (late here, and its own lock with it) */
    CHECK(rfmv_seq_note_put(&M, SEQ_CLIP(0, 1), 0, 72, 100, 12, 11) == 0);
    rfmv_seq_lock_set(&M, SEQ_CLIP(0, 1), 0, LK(P_FM), 33);
    M.seq.tr[0].active = 0;
    play(), run_ticks(6);
    CHECK(at_end(P_FM) == 11);
    M.seq.tr[0].queued = 1, run_ticks(1);
    CHECKF(M.seq.tr[0].active == 1 && at_end(P_FM) == -1, "%d", at_end(P_FM));
    run_ticks(14);
    CHECK(at_end(P_FM) == 33 && last_op(RFM_MOVE_INST_LOCK)->value == 33);
    rfmv_seq_stop(&M);
    CHECK(at_end(P_FM) == -1);
    M.seq.tr[0].active = 0, M.seq.launch_q = 0;
    {
        static const int AWAY[3] = { 0, 0x00F0, 0x0F00 }, BACK[3] = { 0x000F, 0x00F0, 0x0F00 };
        play(), run_ticks(6);
        rfm_move_route_set(&M, AWAY, NULL), run_ticks(1);
        CHECK(at_end(P_FM) == -1);
        clear(), run_ticks(16 * 24);
        CHECK(!count(RFM_MOVE_ACT_INST) && rfmv_seq_lock_get(&M, 0, 0, LK(P_FM)) == 11);
        rfm_move_route_set(&M, BACK, NULL), clear(), run_ticks(16 * 24);
        CHECK(count_op(RFM_MOVE_INST_LOCK, P_FM) >= 1);
        rfmv_seq_stop(&M);
    }
    {
        static const int BOTH[3] = { 0xFFFF, 0xFFFF, 0 };
        rfm_move_route_set(&M, BOTH, NULL);
        slots("sw-plaits", "sw-plaits", "");
        rfm_move_inst_module(&M, 1, &MD, VAL, NPAR);
        play(), run_ticks(6);
        CHECK(at_end(P_FM) == 11 && last_op(RFM_MOVE_INST_LOCK)->slot == 0);
        rfm_move_fw_set_active(&M, 1), run_ticks(1);
        CHECK(last_op(RFM_MOVE_INST_FREE) && last_op(RFM_MOVE_INST_FREE)->slot == 0);
        run_ticks(16 * 24);
        CHECK(last_op(RFM_MOVE_INST_LOCK)->slot == 1);
        rfmv_seq_stop(&M);
        CHECK(last_op(RFM_MOVE_INST_FREE)->slot == 1);
        rfm_move_fw_set_active(&M, 0);
    }
    /* a new instance (a state loaded), an unload: what it held is forgotten, nothing sent to what is there now */
    play(), run_ticks(6);
    n = nact, rfm_move_inst_module(&M, 0, &MD, VAL, NPAR);
    CHECK(nact == n && M.inst.lk_slot[0] < 0);
    rfmv_seq_stop(&M);
    play(), run_ticks(6), n = count(RFM_MOVE_ACT_INST);
    slots("felucca", "", "");
    run_ticks(30), rfmv_seq_stop(&M);
    CHECK(count(RFM_MOVE_ACT_INST) == n);
    plaits(0);
    /* the knob turned while its lock sounds: a SET, the lock stays, the FREE is the new value */
    play(), run_ticks(6);
    M.seq.ipg = 1, M.seq.trig = M.seq.fwp = M.seq.eng = 0;
    knob(6, 33), run_ticks(1);
    CHECK(last_op(RFM_MOVE_INST_SET)->value == 33 && at_end(P_FM) == 11 && M.inst.lk_val[0][P_FM] == 11);
    rfmv_seq_stop(&M);
    CHECK(last_op(RFM_MOVE_INST_FREE)->value == 33 && rfm_move_inst_value(&M, 0, P_FM) == 33);
    /* two tracks on one parameter: the one let go gives way to the other's */
    rfmv_seq_clip_clear(&M, 0);
    note_at(0, 0, 0), note_at(1, 0, 0);
    rfmv_seq_lock_set(&M, 0, 0, LK(P_AUX), 44);
    for (i = 0; i < 16; i++)
        rfmv_seq_lock_set(&M, SEQ_CLIP(1, 0), i, LK(P_AUX), 77);
    play(), run_ticks(26);
    CHECK(at_end(P_AUX) == 77 && !count_op(RFM_MOVE_INST_FREE, P_AUX));
    rfmv_seq_stop(&M);
    CHECK(at_end(P_AUX) == -1);
    rfmv_seq_clip_clear(&M, SEQ_CLIP(1, 0)), M.seq.tr[1].active = -1;
    /* a lock past the parameters, one without locks: kept, never sent; a value past the range: to its end */
    rfmv_seq_lock_set(&M, 0, 0, LK(NPAR + 2), 9), rfmv_seq_lock_set(&M, 0, 0, LK(P_NOLK), 9);
    rfmv_seq_lock_set(&M, 0, 0, LK(P_HARM), 250);
    play(), run_ticks(6);
    CHECK(!count_op(RFM_MOVE_INST_LOCK, NPAR + 2) && !count_op(RFM_MOVE_INST_LOCK, P_NOLK) && at_end(P_HARM) == 100);
    CHECK(rfmv_seq_lock_get(&M, 0, 0, LK(NPAR + 2)) == 9);
    /* too slow while it sounds: let go, and no more */
    rfm_move_inst_nolock(&M, 0, P_HARM);
    CHECK(at_end(P_HARM) == -1);
    clear(), run_ticks(16 * 24);
    CHECK(!count_op(RFM_MOVE_INST_LOCK, P_HARM));
    rfmv_seq_stop(&M);
    /* a firmware's track never sends them */
    slots("felucca", "", "");
    play(), run_ticks(16 * 24), rfmv_seq_stop(&M);
    CHECK(!count(RFM_MOVE_ACT_INST));
    /* live recording over locked steps: nothing stuck */
    plaits(0), rest();
    M.seq.rec = 1;
    play(), run_ticks(3), pad(5, 100), run_ticks(30), pad(5, 0), run_ticks(100);
    rfmv_seq_stop(&M);
    CHECK(at_end(P_AUX) == -1);
}

/* ================================================================ the kit and an instrument never mix === */
static void t_kit(void)
{
    static const int ALL[3] = { 0xFFFF, 0, 0 };
    const int kc = SEQ_CLIP(13, 0);                     /* track 14 */
    uint8_t *b = malloc(RFM_MOVE_PROJECT_MAX);
    int i, n;
    uint32_t h, k;
    page1(), bpm120();
    /* a kit pad's lock on track 14; the track taken from the kit and given to the instrument: never its parameter */
    rfmv_kit_route_set(&M, 13, 1);
    note_at(13, 0, 0);
    rfmv_seq_lock_set(&M, kc, 0, LK(P_HARM), 99), rfmv_seq_lock_set(&M, kc, 0, LK(45), 7);
    play(), run_ticks(30), rfmv_seq_stop(&M);
    CHECK(!count(RFM_MOVE_ACT_INST));
    rfmv_kit_route_set(&M, 13, 0);
    rfm_move_route_set(&M, ALL, NULL);
    CHECK(rfmv_inst_target(&M, 13) == 0);               /* (it plays the instrument, its knobs too) */
    play(), run_ticks(30);
    for (i = n = 0; i < nact; i++)
        n += A[i].kind == RFM_MOVE_ACT_MIDI && A[i].track == 14;
    CHECK(n > 0 && !count(RFM_MOVE_ACT_INST));
    rfmv_seq_stop(&M);
    /* its held step: dim, the knob writes nothing */
    rfmv_seq_select(&M, 13), rfmv_seq_kpage_set(&M, KPG_INST), rest();
    CHECK(rfmv_inst_page(&M) == 0);
    step(0, 1), adv_ms(RFM_MOVE_SEQ_HOLD_MS + 20), knob(2, 5);
    CHECK(rfmv_seq_lock_get(&M, kc, 0, LK(P_TIMB)) == -1 && rfmv_seq_lock_get(&M, kc, 0, LK(P_HARM)) == 99);
    step(0, 0), rest();
    rfmv_kit_route_set(&M, 13, 1);
    CHECK(rfmv_seq_lock_get(&M, kc, 0, LK(P_HARM)) == 99);   /* (the kit's: kept) */
    /* copies across the border leave 136..251 out, both ways; the CC and TRIG locks go; inside each side all go */
    rfmv_seq_lock_set(&M, kc, 0, 74, 5), rfmv_seq_lock_set(&M, kc, 0, RFM_MOVE_TRIG_CHANCE, 50);
    rfmv_seq_clip_dup(&M, kc, SEQ_CLIP(4, 1));
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(4, 1), 0, LK(P_HARM)) == -1 && rfmv_seq_lock_get(&M, SEQ_CLIP(4, 1), 0, 74) == 5 &&
          rfmv_seq_lock_get(&M, SEQ_CLIP(4, 1), 0, RFM_MOVE_TRIG_CHANCE) == 50);
    rfmv_seq_clip_dup(&M, kc, SEQ_CLIP(15, 1));
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(15, 1), 0, LK(P_HARM)) == 99);
    rfmv_seq_lock_set(&M, SEQ_CLIP(0, 5), 2, LK(P_FM), 12);
    rfmv_seq_copy_clip(&M, SEQ_CLIP(0, 5)), rfmv_seq_paste_clip(&M, SEQ_CLIP(12, 5));
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(12, 5), 2, LK(P_FM)) == -1);
    rfmv_seq_copy_step(&M, SEQ_CLIP(0, 5), 2), M.seq.clip_step = 2, rfmv_seq_paste_step(&M, SEQ_CLIP(14, 5), 2);
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(14, 5), 2, LK(P_FM)) == -1);
    rfmv_seq_copy_step(&M, kc, 0), M.seq.clip_step = 0, rfmv_seq_paste_step(&M, SEQ_CLIP(3, 5), 0);
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(3, 5), 0, LK(P_HARM)) == -1 && rfmv_seq_lock_get(&M, SEQ_CLIP(3, 5), 0, 74) == 5);
    rfmv_seq_track_copy(&M, 13, 6);
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(6, 0), 0, LK(P_HARM)) == -1);
    /* saved and read: both kept, each on its side */
    n = rfm_move_project_save(&M, b, RFM_MOVE_PROJECT_MAX);
    CHECK(n > 0 && b[5] == 3 && rfm_move_project_check(b, (uint32_t)n) == 0);
    fresh();
    CHECK(rfm_move_project_load(&M, 1, b, (uint32_t)n) == 0);
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(0, 5), 2, LK(P_FM)) == 12 && rfmv_seq_lock_get(&M, kc, 0, LK(P_HARM)) == 99);
    /* the same file from a build before instruments (its flags byte 1): the ones on tracks 1..12 could only be a kit
     * clip's, copied there: gone; the kit's own stay */
    b[5] = 1;
    for (h = 2166136261u, k = 0; k < (uint32_t)n - 4; k++)
        h = (h ^ b[k]) * 16777619u;
    b[n - 4] = (uint8_t)h, b[n - 3] = (uint8_t)(h >> 8), b[n - 2] = (uint8_t)(h >> 16), b[n - 1] = (uint8_t)(h >> 24);
    fresh();
    CHECK(rfm_move_project_load(&M, 1, b, (uint32_t)n) == 0);
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(0, 5), 2, LK(P_FM)) == -1 && rfmv_seq_lock_get(&M, kc, 0, LK(P_HARM)) == 99 &&
          rfmv_seq_lock_get(&M, SEQ_CLIP(4, 1), 0, 74) == 5);
    /* a core without the capability (an older one's behaviour with the file): it loads, sends nothing for them, keeps
     * them, and keeps the bit */
    b[5] = 3;
    for (h = 2166136261u, k = 0; k < (uint32_t)n - 4; k++)
        h = (h ^ b[k]) * 16777619u;
    b[n - 4] = (uint8_t)h, b[n - 3] = (uint8_t)(h >> 8), b[n - 2] = (uint8_t)(h >> 16), b[n - 1] = (uint8_t)(h >> 24);
    fresh_caps(CAPS & ~RFM_MOVE_CAP_INST);
    CHECK(rfm_move_project_load(&M, 1, b, (uint32_t)n) == 0);
    i = find(RFM_MOVE_ACT_PROJECT_FW);
    CHECK(i >= 0 && !strcmp(AID[i], "sw-plaits"));
    slots("", "", ""), rfm_move_proj_fw(&M, 0, RFM_MOVE_PFW_MISSING), adv_ms(50);
    CHECK(rfmv_seq_lock_get(&M, SEQ_CLIP(0, 5), 2, LK(P_FM)) == 12);
    M.seq.tr[0].active = 5, bpm120();
    play(), run_ticks(16 * 24), rfmv_seq_stop(&M);
    CHECK(!count(RFM_MOVE_ACT_INST));
    for (i = 0; i < nact; i++)
        CHECK(A[i].kind != RFM_MOVE_ACT_MIDI || (A[i].bytes[0] & 0xF0) != 0xB0 || A[i].bytes[1] < 120);
    n = rfm_move_project_save(&M, b, RFM_MOVE_PROJECT_MAX);
    CHECK(n > 0 && b[5] == 3);
    free(b);
}

/* ================================================================ refused === */
static void t_refused(void)
{
    char ids[RFM_MOVE_FW_SLOTS][RFM_MOVE_FW_ID_MAX];
    uint8_t *b = malloc(RFM_MOVE_PROJECT_MAX);
    int n;
    page1();
    n = rfm_move_project_save(&M, b, RFM_MOVE_PROJECT_MAX);
    CHECK(n > 0 && rfm_move_project_load(&M, 2, b, (uint32_t)n) == 0);
    plaits(0), rfm_move_proj_fw(&M, 0, RFM_MOVE_PFW_READY), rest(), clear();
    rfm_move_inst_refused(&M, 0, "Too busy");
    CHECK(!M.fw.slot_id[0][0] && rfm_move_inst_value(&M, 0, 0) < 0);
    shot("9_refused");
    adv_ms(100), rest();
    rfmv_pfw_saved_ids(&M, ids);
    CHECK(!strcmp(ids[0], "sw-plaits"));                /* (the project keeps it) */
    slots("", "", ""), adv_ms(50), rfmv_pfw_saved_ids(&M, ids);   /* (the host's own report of it) */
    CHECK(!strcmp(ids[0], "sw-plaits"));
    slots("felucca", "", ""), adv_ms(50);               /* until the user puts something there */
    rfmv_pfw_saved_ids(&M, ids);
    CHECK(!strcmp(ids[0], "felucca"));
    /* one loaded by hand, which the project did not hold when it was opened: kept the same way */
    plaits(1), adv_ms(50);
    CHECK(!M.pfw_want[1][0]);
    rfm_move_inst_refused(&M, 1, "Too busy"), slots("felucca", "", ""), adv_ms(50);
    rfmv_pfw_saved_ids(&M, ids);
    CHECKF(!strcmp(ids[1], "sw-plaits") && !M.fw.slot_id[1][0], "'%s'", ids[1]);
    rfm_move_inst_refused(&M, 0, "Too busy");           /* (a firmware: nothing) */
    CHECK(!strcmp(M.fw.slot_id[0], "felucca"));
    free(b);
}

int main(void)
{
    t_off();
    t_browser();
    t_layout();
    t_pages();
    t_values();
    t_lock_edit();
    t_lock_play();
    t_kit();
    t_refused();
    return check_done("move_inst");
}
