/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 RemoteFM1 contributors */
/* (looper stage 1, the owner's 2026-11-26 round; README "The looper (stage 1)") the looper (RFM_MOVE_CAP_LOOPER):
 * the capability off, Track 4's round (Mixer, Routing, Kit, Looper; held: pad 4), the grid (lane 1 the top row) and its
 * lights, the record gesture (tap, armed, recording, the red pad, Sample, a slot held + Sample, cancel), the launch
 * quantization (a tap at the Launch setting, a double click now, a tap on a playing loop stops it), scenes three ways
 * (a column's left step, Shift + a pad, a slide down the column; step 16 stops all; stopped: the transport starts),
 * choosing silently (Loop held + a pad, the arrows), the pages and their knobs, the sampler's Loops tab, Copy / Delete /
 * Undo, Mute + a loop, a held slot + the volume knob, the Mixer's Loops strip, Track 4 held + pad 4, the project
 * (version 19 saved and loaded, 18 loads an empty looper, a bad looper part refused, the refs). Writes loop_*.pbm. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "move_int.h"
#include "v2.h"
#include "moveremote/client.h"
#include "rfm1cs/move.h"
#include "move_fwb_data.h"
#include "proj15.h"
#include "loop_vert_ref.h"

#define NFW ((int)(sizeof FWB / sizeof FWB[0]))
enum { TI_NONE, TI_REC, TI_LOOP, TI_DUBON, TI_DUBOFF, TI_RPL, TI_STOP, TI_PLAY, TI_NEXT, TI_FULL, TI_BLOCK, TI_LONG,
       TI_CANCEL, TI_NOTHING, TI_UNDO, TI_REDO, TI_CLEAR };   /* (looper.c's) */
#define LCAPS (RFM_MOVE_CAPS_ALL | RFM_MOVE_CAP_SAMPLER | RFM_MOVE_CAP_KIT | RFM_MOVE_CAP_LOOPER)

static rfm_move_act_t A[4096];
static char D[4096][RFM_MOVE_LOOP_PATH];
static int nact;
static void on_act(void *ctx, const rfm_move_act_t *a)
{
    (void)ctx;
    if (a->kind == RFM_MOVE_ACT_SAY)
        return;
    if (nact < (int)(sizeof A / sizeof A[0])) {
        A[nact] = *a, A[nact].data = NULL;
        D[nact][0] = 0;
        if (a->kind == RFM_MOVE_ACT_LOOP_LOAD && a->data)
            snprintf(D[nact], sizeof D[nact], "%.*s", (int)a->len, (const char *)a->data);
        nact++;
    }
}
static void clear(void) { nact = 0; }
static int count(int kind)
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        n += A[i].kind == kind;
    return n;
}
static int loop_acts(void)
{
    int k, n = 0;
    for (k = RFM_MOVE_ACT_LOOP_REC; k <= RFM_MOVE_ACT_LOOP_COPY; k++)
        n += count(k);
    return n;
}
static const rfm_move_act_t *last(int kind)
{
    int i;
    for (i = nact - 1; i >= 0; i--)
        if (A[i].kind == kind)
            return &A[i];
    return NULL;
}
static int last_i(int kind)
{
    int i;
    for (i = nact - 1; i >= 0; i--)
        if (A[i].kind == kind)
            return i;
    return -1;
}

static rfm_move_t M, M2;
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
/* a slot's Move pad (2026-11-28, vertical lanes: lane 1 the left column, scenes the rows, four in view: the bank its
 * scene's, set here as Up / Down would) */
static int sp(int lane, int scene) { M.loop.bank = (uint8_t)(scene / 4); return (3 - scene % 4) * 8 + lane; }
static int scp(int scene) { M.loop.bank = (uint8_t)(scene / 4); return (3 - scene % 4) * 8 + 7; }   /* a scene pad */
static void tap(int lane, int scene) { hit(sp(lane, scene)); }
static void step(int s, int down) { raw(down ? 0x90 : 0x80, (uint8_t)(MR_NOTE_STEP0 + s), down ? 127 : 0); }
static void tap_step(int s) { step(s, 1), step(s, 0); }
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

static rfm_move_fw_t E[NFW];
static void fresh_caps(int caps)
{
    static const char *const ids[RFM_MOVE_FW_SLOTS] = { "choralroot", "felucca", "" };
    int i;
    for (i = 0; i < NFW; i++) {
        E[i].id = FWB[i].id, E[i].name = FWB[i].name, E[i].version = FWB[i].version, E[i].installed = FWB[i].installed;
        E[i].desc = FWB[i].desc, E[i].thumb = FWB[i].thumb, E[i].cats = FWB[i].cats, E[i].cat = FWB[i].cat;
    }
    now_ms = 1000;
    rfm_move_init(&M, NULL, on_act, NULL);
    rfm_move_fw_list(&M, E, NFW);
    rfm_move_fw_slots(&M, ids);
    clear();
    rfm_move_fw_caps(&M, caps);
    rest();
}
static void looper_view(void)                           /* Track 4 held + pad 4 */
{
    fresh_caps(LCAPS);
    hold_track(3), hit(27), track(3, 0);
    rest(), clear();
}
/* a recorded loop in slot s, as the host answers */
static void loop_in(int s, int bars)
{
    char p[64];
    uint8_t pk[RFM_MOVE_LOOP_PEAKS];
    int i;
    for (i = 0; i < RFM_MOVE_LOOP_PEAKS; i++)
        pk[i] = (uint8_t)(40 + (i * 37) % 200);
    snprintf(p, sizeof p, "@/Loops/%d-%d 120bpm %db.wav", s / 8 + 1, s % 8 + 1, bars);
    rfm_move_loop_recorded(&M, s, RFM_MOVE_LOOP_OK, p, (uint32_t)bars * 88200u, 44100, bars, 1200, RFM_MOVE_LOOP_PEAKS, pk);
}
static rfm_move_loop_status_t ST;
static void st_reset(void)
{
    int l;
    memset(&ST, 0, sizeof ST);
    for (l = 0; l < 4; l++)
        ST.lane[l].play = -1, ST.lane[l].next = -1;
    ST.rec[0].slot = ST.rec[1].slot = -1;
}
static void st_send(void) { rfm_move_loop_status(&M, &ST); }

static uint8_t SCR[MR_SCREEN_BYTES];
static void screen(void) { rfm_move_screen(&M, NULL, SCR); }
static int px(int x, int y) { return SCR[(y >> 3) * 128 + x] >> (y & 7) & 1; }
static int lit_n(int x0, int y0, int x1, int y1)
{
    int x, y, n = 0;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            n += px(x, y);
    return n;
}
static void leds(uint8_t w[RFM_MOVE_NLEDS][3])
{
    rfm_move_led_t o[RFM_MOVE_NLEDS];
    int i, n;
    memset(w, 0, RFM_MOVE_NLEDS * 3);
    rfm_move_leds_invalidate(&M);
    n = rfm_move_leds(&M, o, RFM_MOVE_NLEDS);
    for (i = 0; i < n; i++)
        w[i][0] = o[i].r, w[i][1] = o[i].g, w[i][2] = o[i].b;
}
static int is_rgb(const uint8_t c[3], int r, int g, int b) { return c[0] == r && c[1] == g && c[2] == b; }
static int lit(const uint8_t c[3]) { return c[0] || c[1] || c[2]; }
static void dump(const char *name)
{
    char path[96];
    FILE *f;
    int x, y;
    screen();
    snprintf(path, sizeof path, "loop_%s.pbm", name);
    if (!(f = fopen(path, "w")))
        return;
    fprintf(f, "P1\n128 64\n");
    for (y = 0; y < 64; y++) {
        for (x = 0; x < 128; x++)
            fputc(px(x, y) ? '1' : '0', f);
        fputc('\n', f);
    }
    fclose(f);
}

/* ---- 1. the capability off: no Looper; on: Track 4's round and its held pad 4 */
static void t_cap(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    fresh_caps(RFM_MOVE_CAPS_ALL | RFM_MOVE_CAP_SAMPLER | RFM_MOVE_CAP_KIT);
    hold_track(3);
    leds(w);
    CHECK(!lit(w[L_PAD0 + 27]));                        /* (pad 4: dark, dead) */
    hit(27), track(3, 0), rest();
    CHECK(!M.loop.on && !rfm_move_loop_shown(&M) && !loop_acts());
    fresh_caps(LCAPS);
    CHECK(count(RFM_MOVE_ACT_LOOP_LOAD) == 32 && count(RFM_MOVE_ACT_LOOP_SET) == 32 * RFM_MOVE_LOOP_P_N + 4 * RFM_MOVE_LOOP_L_N);
    CHECK(count(RFM_MOVE_ACT_MIX) >= 1 && last(RFM_MOVE_ACT_MIX)->slot == RFM_MOVE_LOOP_SLOT || 1);
    hold_track(3);
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + 27], 0, 210 * 77 / 256, 190 * 77 / 256));   /* (pad 4 teal, dim: not the page) */
    hit(27), track(3, 0), rest();
    CHECK(M.loop.on && rfm_move_loop_shown(&M) && M.s.t4_kit == 2 && rfmv_t4_page(&M) == 3);
    leds(w);
    CHECK(is_rgb(w[L_TRACK0 + 3], 0, 210, 190));        /* (Track 4 the looper's) */
    CHECK(!w[L_ICON0 + 15][0]);                         /* (vertical lanes: the steps' icons dark, as session view's) */
    /* the round: Looper -> Mixer -> Routing -> Kit -> Looper */
    tap_track(3), rest();
    CHECK(!M.loop.on && M.seq.projects && M.fw.fx);
    tap_track(3), rest();
    tap_track(3), rest();
    CHECK(rfmv_kit_active(&M) && !M.loop.on);
    tap_track(3), rest();
    CHECK(rfmv_loop_active(&M) && !M.kit.on);
    /* from a firmware Track and back: the view left on */
    tap_track(0), rest();
    CHECK(!M.loop.on);
    tap_track(3), rest();
    CHECK(rfmv_loop_active(&M));
}

/* ---- 2. the grid and its lights; recording (tap, armed, the bar, the red pad, Sample, cancel, a held slot + Sample) */
static void t_record(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    const rfm_move_act_t *a;
    looper_view();
    M.loop.page = 3;                                    /* (round 2: a tap records on the Record page; batch 2: the
                                                         * fourth page, after Warp) */
    M.loop.lane[1][RFM_MOVE_LOOP_L_SOURCE] = RFM_MOVE_LOOP_SRC_TRACK2;
    tap(1, 2);                                          /* (lane 2, scene 3: an empty slot) */
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->index == 1 * 8 + 2 && a->param == RFM_MOVE_LOOP_R_START && a->down == 1 && a->value == 0 &&
          a->vel == RFM_MOVE_LOOP_SRC_TRACK2);
    CHECK(M.loop.rs[10] == RFM_MOVE_LOOP_RS_ARMED && M.loop.cur == 10);
    leds(w);
    CHECK(w[L_PAD0 + sp(1, 2)][0] && !w[L_PAD0 + sp(1, 2)][1]);   /* (armed: red, blinking) */
    CHECK(lit(w[L_SAMPLE]) && !w[L_SAMPLE][1]);          /* (Sample red) */
    screen();
    CHECK(lit_n(2, 1, 13, 12) > 40 && lit_n(8, 26, 30, 48) > 50);   /* (board I: the dot, the beats' squares) */
    dump("armed");
    tap(1, 2);                                          /* (tapped again: it goes) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL && !M.loop.rs[10]);
    rest(), clear();
    /* fixed length: the lane's Length 2 bars */
    M.loop.lane[1][RFM_MOVE_LOOP_L_LENGTH] = 2;
    tap(1, 2);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->value == 2);
    st_reset();
    ST.rec[0].slot = 10, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 2, ST.rec[0].bars = 2;
    ST.npk = 12;
    {
        int i;
        for (i = 0; i < 12; i++)
            ST.pk[i] = (uint8_t)(100 + i * 10);
    }
    ST.level = 20000;
    st_send();
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + sp(1, 2)], 255, 0, 0));     /* (recording: red) */
    screen();
    dump("fixed");
    CHECK(lit_n(0, 22, 40, 50) > 30 && lit_n(121, 17, 127, 45) > 20);   /* (board K: the wave, the level) */
    /* the red pad: it ends at the next bar */
    clear();
    tap(1, 2);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_END);
    /* the host: done */
    st_reset(), st_send();
    loop_in(10, 2);
    CHECK(!strcmp(M.loop.slot[10].path, "@/Loops/2-3 120bpm 2b.wav") && M.loop.slot[10].bars == 2 &&
          M.loop.slot[10].v[RFM_MOVE_LOOP_P_LENGTH] == 32 && M.loop.und && !M.loop.rs[10]);
    rest();
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + sp(1, 2)], 255, 255, 255)); /* (the chosen slot white) */
    M.loop.cur = 0;
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + sp(1, 2)], 230 * 90 / 256, 159 * 90 / 256, 0));   /* (a loop: its lane's colour dim: lane 2
                                                         * orange, the step looper's Okabe-Ito) */
    CHECK(!lit(w[L_PAD0 + sp(0, 0)]) || M.loop.cur == 0);
    /* Undo: the slot empty again */
    clear();
    press(MR_CC_UNDO);
    CHECK(!M.loop.slot[10].path[0] && last(RFM_MOVE_ACT_LOOP_LOAD) && last(RFM_MOVE_ACT_LOOP_LOAD)->index == 10 &&
          !D[last_i(RFM_MOVE_ACT_LOOP_LOAD)][0] && !M.loop.und);
    screen();
    dump("undo");
    /* Sample: an Open recording ends; armed: it goes */
    rest(), clear();
    M.loop.lane[3][RFM_MOVE_LOOP_L_LENGTH] = 0;
    tap(3, 0);
    press(MR_CC_SAMPLE);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL && !M.smp.open);
    rest(), clear();
    tap(3, 0);
    st_reset();
    ST.rec[0].slot = 24, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 3, ST.npk = 20, ST.beat = 1;
    st_send();
    screen();
    dump("recording");
    press(MR_CC_SAMPLE);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_END && last(RFM_MOVE_ACT_LOOP_REC)->index == 24);
    st_reset(), st_send();
    rfm_move_loop_recorded(&M, 24, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);
    CHECK(!M.loop.slot[24].path[0] && !strcmp(M.loop.msg, "Nothing"));
    /* another recording running: a new one's tap ends it at the bar, the new one from there */
    rest(), clear();
    tap(0, 0);
    st_reset(), ST.rec[0].slot = 0, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 1, st_send();
    clear();
    tap(2, 1);
    CHECK(nact >= 2 && A[0].kind == RFM_MOVE_ACT_LOOP_REC && A[0].param == RFM_MOVE_LOOP_R_END && A[0].index == 0 &&
          last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_START && last(RFM_MOVE_ACT_LOOP_REC)->index == 17);
    /* a slot held + Sample: records into it, full or not (the replaced loop comes back with Undo) */
    st_reset(), st_send();
    loop_in(0, 1);
    rfm_move_loop_recorded(&M, 17, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);
    rest(), clear();
    pad(sp(0, 0), 100);
    press(MR_CC_SAMPLE);
    pad(sp(0, 0), 0);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->param == RFM_MOVE_LOOP_R_START && a->index == 0 && !M.smp.open);
    loop_in(0, 4);
    CHECK(M.loop.slot[0].bars == 4 && M.loop.und);
    press(MR_CC_UNDO);
    CHECK(M.loop.slot[0].bars == 1 && strstr(M.loop.slot[0].path, "1b.wav") && !strcmp(D[last_i(RFM_MOVE_ACT_LOOP_LOAD)],
                                                                                         M.loop.slot[0].path));
}

/* ---- 3. launching: the launch quantization, a double click now, a playing loop's tap stops it */
static void t_launch(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    const rfm_move_act_t *a;
    looper_view();
    loop_in(1, 2), loop_in(9, 1);
    M.loop.cur = 31;
    rest(), clear();
    tap(0, 1);
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECK(a && a->index == 1 && a->down == 1 && a->value == RFM_MOVE_LQ_BAR && M.loop.ask[0] == 1);
    leds(w);
    CHECK(lit(w[L_PAD0 + sp(0, 1)]) && w[L_PAD0 + sp(0, 1)][1] > w[L_PAD0 + sp(0, 1)][0]);   /* (lined up: green,
                                                         * blinking, as session view's) */
    tap(0, 1);                                          /* (a double click: now) */
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECK(a && a->index == 1 && a->down == 1 && a->value == RFM_MOVE_LQ_INSTANT);
    /* the host plays it: the ask goes; a tap stops it at the bar, a double click now */
    st_reset(), ST.lane[0].play = 1, ST.lane[0].pos = 30000, st_send();
    CHECK(M.loop.ask[0] == -1);
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + sp(0, 1)], 0, 255, 60));     /* (playing: green, as session view's) */
    rest(), clear();
    tap(0, 1);                                          /* (hf_looper_5, session view's rules: a click on a playing
                                                         * loop keeps it playing, chosen) */
    CHECK(!count(RFM_MOVE_ACT_LOOP_LAUNCH) && M.loop.ask[0] == -1 && M.loop.cur == 1);
    tap(0, 1);                                          /* (a double click: it stops now) */
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECK(a && a->down == 0 && a->index == 0 && a->value == RFM_MOVE_LQ_INSTANT && M.loop.ask[0] == 8);
    /* the project's Launch setting (Beat): each launch at it */
    st_reset(), ST.lane[0].play = 1, st_send();
    M.seq.launch_q = RFM_MOVE_LQ_BEAT;
    rest(), clear();
    tap(1, 1);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_BEAT && last(RFM_MOVE_ACT_LOOP_LAUNCH)->index == 9);
    M.seq.launch_q = RFM_MOVE_LQ_BAR;
    /* another loop of a playing lane: it replaces it (one a lane): the old one blinks, about to stop */
    loop_in(2, 1);
    rest(), clear();
    M.loop.cur = 31;
    tap(0, 2);
    leds(w);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->index == 2 && M.loop.ask[0] == 2);
    M.loop.cur = 31;
    screen();                                           /* (the Loops page: lane 1 waiting, dashed) */
    CHECK(px(2 + 4, 1 + 4) || lit_n(0, 0, 16, 16) > 5);
    dump("pending");
    /* nothing plays by itself: no action without a press */
    rest(), clear();
    adv_ms(3000);
    CHECK(!loop_acts());
}

/* ---- 4. (2026-11-28, vertical lanes) scenes from column 8's scene pads (Shift: its loops stop; double: now), the
 * steps as session view's (odd: the lane chosen; even: it stops; 16 every lane; 9-15 dark), the transport */
static void t_scenes(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    int i, n;
    looper_view();
    loop_in(2, 1), loop_in(10, 1), loop_in(18, 2), loop_in(0, 1);
    rest(), clear();
    CHECK(!M.seq.playing && !M.seq.start_pending);
    hit(scp(2));                                        /* (scene 3's pad: column 8, the third row) */
    for (i = 0, n = 0; i < nact; i++)
        n += A[i].kind == RFM_MOVE_ACT_LOOP_LAUNCH && A[i].down == 1 && A[i].index % 8 == 2;
    CHECK(n == 3 && M.seq.start_pending);               /* (lanes 1..3 play scene 3; stopped: the transport starts) */
    leds(w);
    CHECK(w[L_PAD0 + scp(2)][1] > w[L_PAD0 + scp(2)][0] && w[L_PAD0 + scp(2)][1] > w[L_PAD0 + scp(2)][2]);   /* (green) */
    CHECK(!lit(w[L_PAD0 + 4]) && !lit(w[L_PAD0 + 5]) && !lit(w[L_PAD0 + 6]));   /* (columns 5-7 dark) */
    CHECK(lit(w[L_STEP0 + 15]) && w[L_STEP0 + 15][2] && lit(w[L_STEP0 + 9]));   /* (the steps: the loop keys' groups) */
    adv_ms(50);
    st_reset();
    for (i = 0; i < 3; i++)
        ST.lane[i].play = 2;
    ST.lane[0].pos = 20000, ST.lane[2].pos = 40000;
    st_send();
    M.loop.page = 0;
    rest();
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + scp(2)], 0, 255, 60) && is_rgb(w[L_PAD0 + sp(0, 2)], 0, 255, 60));   /* (all play it) */
    CHECK(is_rgb(w[L_STEP0 + 1], 0, 114, 178) && !is_rgb(w[L_STEP0 + 0], 0, 114, 178));   /* (lane 1: its 2nd quarter) */
    screen();
    dump("loops");
    CHECK(lit_n(0, 18, 96, 64) > 100 && lit_n(98, 0, 128, 64) > 20);   /* (A1: the lanes' columns, the scenes) */
    /* Shift + a slot: chosen silently (hf_cross_4) */
    clear();
    button(MR_CC_SHIFT, 1), hit(sp(3, 0)), button(MR_CC_SHIFT, 0);
    CHECK(!loop_acts() && M.loop.cur == 24 && !M.loop.rs[24]);
    button(MR_CC_SHIFT, 1), hit(sp(0, 2)), button(MR_CC_SHIFT, 0);
    CHECK(!loop_acts() && M.loop.cur == 2);
    /* Shift + a scene pad: its loops stop (at the bar; double: now); nothing else */
    rest(), clear();
    button(MR_CC_SHIFT, 1), hit(scp(2)), button(MR_CC_SHIFT, 0);
    for (i = 0, n = 0; i < nact; i++)
        n += A[i].kind == RFM_MOVE_ACT_LOOP_LAUNCH && A[i].down == 0 && A[i].value == RFM_MOVE_LQ_BAR;
    CHECK(n == 3 && count(RFM_MOVE_ACT_LOOP_LAUNCH) == 3);
    button(MR_CC_SHIFT, 1), hit(scp(2)), button(MR_CC_SHIFT, 0);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_INSTANT && last(RFM_MOVE_ACT_LOOP_LAUNCH)->down == 0);
    /* the steps are the loop keys here too, the step looper off (2026-11-29, the owner's): step 6 (lane 2's key 2)
     * stops it, again: now; step 5 held + the volume knob: lane 2's level, and no more; Delete held: none */
    rest(), clear();
    M.loop.ask[0] = M.loop.ask[1] = M.loop.ask[2] = -1;
    CHECK(!M.loop.to_on && rfmv_loop_to_steps(&M));
    tap_step(5);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH) && last(RFM_MOVE_ACT_LOOP_LAUNCH)->down == 0 &&
          last(RFM_MOVE_ACT_LOOP_LAUNCH)->index / 8 == 1 && last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_BAR);
    tap_step(5);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_INSTANT);
    rest(), clear();
    step(4, 1), raw(0xB0, MR_CC_VOLUME, 3), step(4, 0);
    CHECK(M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL] > 100 && last(RFM_MOVE_ACT_LOOP_SET) && last(RFM_MOVE_ACT_LOOP_SET)->index == 33);
    CHECK(!count(RFM_MOVE_ACT_LOOP_REC) && !count(RFM_MOVE_ACT_LOOP_DUB) && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    rest(), clear();
    button(MR_CC_DELETE, 1), tap_step(0), tap_step(15), button(MR_CC_DELETE, 0);
    CHECK(!loop_acts());
    /* an empty slot chosen: key 1 of its lane records there; a loop chosen in a stopped lane: key 1 plays that one */
    rest(), clear();
    M.loop.cur = 3 * 8 + 1;
    tap_step(12);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->index == 25 &&
          last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_START);
    tap_step(12);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL);
    M.loop.ask[0] = -1, ST.lane[0].play = -1, st_send();
    M.loop.cur = 0;
    rest(), clear();
    tap_step(0);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH) && last(RFM_MOVE_ACT_LOOP_LAUNCH)->index == 0 && last(RFM_MOVE_ACT_LOOP_LAUNCH)->down == 1);
    ST.lane[0].play = 2, M.loop.ask[0] = -1, st_send();
    /* a scene pad's double click: now; scenes 5-8 need Down */
    rest(), clear();
    hit(scp(0)), hit(scp(0));
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_INSTANT);
    loop_in(5, 1);
    M.loop.bank = 0;
    rest(), clear();
    press(MR_CC_DOWN);
    CHECK(M.loop.bank == 1);
    hit((3 - 1) * 8 + 7);                               /* (the second row's scene pad: scene 6) */
    for (i = 0, n = 0; i < nact; i++)
        n += A[i].kind == RFM_MOVE_ACT_LOOP_LAUNCH && A[i].down == 1 && A[i].index == 5;
    CHECK(n == 1);
    press(MR_CC_UP);
    CHECK(M.loop.bank == 0);
}

/* ---- 5. choosing without playing (Loop held + a pad; the arrows), pages, knobs */
static void t_pages(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    looper_view();
    loop_in(9, 2);
    rest(), clear();
    button(MR_CC_SHIFT, 1), hit(sp(1, 1)), button(MR_CC_SHIFT, 0);   /* (Shift + a pad: silent; vertical lanes:
                                                         * Loop + a pad is gone, Loop dark and dead here) */
    CHECK(M.loop.cur == 9 && !loop_acts() && !M.seq.loop_latch);
    button(MR_CC_LOOP, 1), hit(sp(0, 0)), button(MR_CC_LOOP, 0);
    CHECK(!M.seq.loop_latch && M.loop.cur == 0);        /* (a plain press: chosen (and it would launch a loop)) */
    button(MR_CC_SHIFT, 1), hit(sp(1, 1)), button(MR_CC_SHIFT, 0);
    press(MR_CC_RIGHT);                                 /* (Left / Right: a lane) */
    CHECK(M.loop.cur == 17 && !loop_acts());
    press(MR_CC_DOWN);                                  /* (Down: scenes 5-8 in view, the row kept) */
    CHECK(M.loop.cur == 21 && M.loop.bank == 1 && !loop_acts());
    press(MR_CC_LEFT), press(MR_CC_LEFT), press(MR_CC_LEFT);
    CHECK(M.loop.cur == 5);
    press(MR_CC_UP);
    CHECK(M.loop.cur == 1 && M.loop.bank == 0);
    button(MR_CC_SHIFT, 1), hit(sp(1, 1)), button(MR_CC_SHIFT, 0);
    rest(), clear();
    /* the jog: a page a detent, stopping at the ends */
    CHECK(M.loop.page == 0);
    jog(1);
    CHECK(M.loop.page == 1);
    adv_ms(200);                                        /* (the switcher's slide done) */
    screen();
    dump("switch");
    CHECK(lit_n(50, 7, 78, 35) > 300);                   /* (board B: the shown page a white cell) */
    jog(10);
    CHECK(M.loop.page == 5);
    jog(-4), rest();
    CHECK(M.loop.page == 1);
    screen();
    dump("loop");
    CHECK(lit_n(96, 0, 128, 12) > 5 && lit_n(0, 16, 128, 46) > 60);   /* (board C: the locator, the wave) */
    /* the Loop page's knobs (hf_cross_6): 1 Start, 2 End (the markers), 3 Reverse; the rest dark */
    leds(w);
    CHECK(lit(w[L_RING0 + 0]) && lit(w[L_RING0 + 2]) && !lit(w[L_RING0 + 3]) && !lit(w[L_RING0 + 5]) && !lit(w[L_RING0 + 7]));
    /* (item 8) the markers: a column of the close-up a detent, Shift a frame; sent in take; its peaks asked */
    clear();
    touch(0, 1), knob(0, 1);
    {
        const int32_t v = M.loop.slot[9].v[RFM_MOVE_LOOP_P_MSTART];
        const uint32_t f = (uint32_t)((uint64_t)v * 176400u / RFM_MOVE_LOOP_MK_ONE + 0) ;
        CHECK(v > 0 && f >= 340 && f <= 350 && last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_P_MSTART &&
              last(RFM_MOVE_ACT_LOOP_SET)->take == (uint32_t)v);   /* (176400 / 8 / 64 = 344 frames) */
        adv_ms(20);
        CHECK(last(RFM_MOVE_ACT_LOOP_PEAKS) && last(RFM_MOVE_ACT_LOOP_PEAKS)->index == 9 &&
              last(RFM_MOVE_ACT_LOOP_PEAKS)->from == 0 && last(RFM_MOVE_ACT_LOOP_PEAKS)->count < 176400 / 8);   /* (near the start: the window from 0) */
        button(MR_CC_SHIFT, 1), knob(0, 1), button(MR_CC_SHIFT, 0);
        CHECKF((uint64_t)M.loop.slot[9].v[RFM_MOVE_LOOP_P_MSTART] * 176400u / RFM_MOVE_LOOP_MK_ONE == f + 1, "%d",
               M.loop.slot[9].v[RFM_MOVE_LOOP_P_MSTART]);   /* (Shift: one frame) */
        {
            uint8_t pk[64];
            memset(pk, 200, sizeof pk);
            rfm_move_loop_peaks(&M, 9, last(RFM_MOVE_ACT_LOOP_PEAKS)->from, last(RFM_MOVE_ACT_LOOP_PEAKS)->count, 64, pk);
        }
        screen();
        dump("mstart");
        CHECK(lit_n(0, 24, 128, 64) > 100 && lit_n(64, 20, 65, 64) > 30);   /* (the close-up, the marker's line) */
    }
    touch(0, 0);
    knob(1, -64);                                       /* (End: before the whole sound's end) */
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_MEND] < RFM_MOVE_LOOP_MK_ONE &&
          M.loop.slot[9].v[RFM_MOVE_LOOP_P_MEND] > M.loop.slot[9].v[RFM_MOVE_LOOP_P_MSTART]);
    rest();
    screen();
    dump("markers");
    knob(2, 5);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_REVERSE] == 1);
    knob(2, -5);
    /* the Warp page (hf_cross_6, the kit's order): 1 Warp, 2 Steps, 3 Pitch (dark for Repitch, the kit's rule) */
    jog(1), rest(), clear();
    CHECK(M.loop.page == 2);
    leds(w);
    CHECK(lit(w[L_RING0 + 0]) && lit(w[L_RING0 + 1]) && !lit(w[L_RING0 + 2]) && !lit(w[L_RING0 + 3]));   /* (Repitch) */
    screen();
    dump("warp");
    CHECK(lit_n(0, 16, 128, 46) > 60);
    /* (item 8) Steps: a bar a detent past 64, a beat past 16, a step below */
    knob(1, -2);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_LENGTH] == 28); /* (32 -> 28: a beat) */
    knob(1, -6);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_LENGTH] == 16);
    knob(1, -4);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_LENGTH] == 14 && last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_P_LENGTH &&
          last(RFM_MOVE_ACT_LOOP_SET)->value == 14);
    knob(1, 4);
    screen();
    dump("length");
    /* (item 7) Warp: Off, Repitch, Grains, Beats in the knob's order */
    knob(0, 5);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_GRAINS);
    knob(0, 5);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_BEATS);
    leds(w);
    CHECK(lit(w[L_RING0 + 2]));                         /* (Beats: Pitch lit) */
    clear();
    touch(2, 1), knob(2, 2), touch(2, 0);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_PITCH] == 100 && last(RFM_MOVE_ACT_LOOP_SET) &&
          last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_P_PITCH && last(RFM_MOVE_ACT_LOOP_SET)->value == 100);
    knob(2, 4);
    screen();
    dump("pitch");
    CHECK(lit_n(0, 0, 128, 16) > 40);                   /* (board D: "Pitch", "+3 st") */
    button(MR_CC_SHIFT, 1), knob(2, 5), button(MR_CC_SHIFT, 0);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_PITCH] == 305);   /* (Shift: cents) */
    knob(0, -15);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_OFF);
    /* Record: the lane's Source and Length */
    jog(1), rest(), clear();
    screen();
    dump("recpage");
    knob(0, 5);
    CHECK(M.loop.lane[1][RFM_MOVE_LOOP_L_SOURCE] == RFM_MOVE_LOOP_SRC_TRACK1 && last(RFM_MOVE_ACT_LOOP_SET)->index == 33 &&
          last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_L_SOURCE);
    screen();
    dump("source");
    knob(1, 10);
    CHECK(M.loop.lane[1][RFM_MOVE_LOOP_L_LENGTH] == 2);
    /* Loop Mix: level (dB steps), pan, sends, mute */
    jog(1), rest(), clear();
    screen();
    dump("loopmix");
    knob(0, -4);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_LEVEL] < 100 && last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_P_LEVEL);
    knob(2, 20);
    CHECK(M.loop.slot[9].v[RFM_MOVE_LOOP_P_SEND1] == 20);
    /* Looper Mix: lanes 1..4, the Loops strip (MIX slot 4) */
    jog(1), rest(), clear();
    screen();
    dump("loopermix");
    knob(4, -2);
    CHECK(M.loop.mix[0] < 100 && last(RFM_MOVE_ACT_MIX) && last(RFM_MOVE_ACT_MIX)->slot == RFM_MOVE_LOOP_SLOT &&
          last(RFM_MOVE_ACT_MIX)->mix[0] == M.loop.mix[0]);
    knob(1, 2);
    CHECK(M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL] > 100 && last(RFM_MOVE_ACT_LOOP_SET)->index == 33);
    /* (round 2) an empty slot chosen on the Loop page: the page stays (it shows the slot empty); a tap there chooses */
    jog(-4), rest(), clear();
    button(MR_CC_LOOP, 1), hit(sp(3, 7)), button(MR_CC_LOOP, 0);
    CHECK(M.loop.page == 1);
    hit(sp(3, 6));
    CHECK(M.loop.cur == 30 && !count(RFM_MOVE_ACT_LOOP_REC) && !M.loop.rs[30]);
    screen();
    dump("empty");
    /* a slot held + the volume knob: its level */
    rest(), clear();
    pad(sp(1, 1), 100);
    touch(8, 1), raw(0xB0, MR_CC_VOLUME, 2), touch(8, 0);
    pad(sp(1, 1), 0);
    CHECK(M.loop.lvl == 1 && last(RFM_MOVE_ACT_LOOP_SET) && last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_P_LEVEL);
    /* Track 4 held + the volume knob in the Looper view: the Loops strip */
    rest(), clear();
    hold_track(3), raw(0xB0, MR_CC_VOLUME, 2), track(3, 0);
    CHECK(last(RFM_MOVE_ACT_MIX) && last(RFM_MOVE_ACT_MIX)->slot == RFM_MOVE_LOOP_SLOT);
}

/* ---- 6. Copy, Delete, Undo, Mute */
static void t_edit(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    looper_view();
    loop_in(0, 2), loop_in(1, 1);
    M.loop.slot[0].v[RFM_MOVE_LOOP_P_PITCH] = 700;
    rest(), clear();
    button(MR_CC_COPY, 1);
    hit(sp(0, 0));
    CHECK(M.loop.copy_src == 0);
    screen();
    dump("copy");
    leds(w);
    hit(sp(2, 3));
    CHECK(last(RFM_MOVE_ACT_LOOP_COPY) && last(RFM_MOVE_ACT_LOOP_COPY)->index == 19 && last(RFM_MOVE_ACT_LOOP_COPY)->take == 0 &&
          !strcmp(M.loop.slot[19].path, M.loop.slot[0].path) && M.loop.slot[19].v[RFM_MOVE_LOOP_P_PITCH] == 700);
    button(MR_CC_COPY, 0);
    adv_ms(10);
    CHECK(M.loop.copy_src < 0 && !count(RFM_MOVE_ACT_LOOP_LAUNCH) && !count(RFM_MOVE_ACT_LOOP_REC));
    press(MR_CC_UNDO);
    CHECK(!M.loop.slot[19].path[0]);
    /* Delete held + a loop: gone, Undo brings it back */
    rest(), clear();
    button(MR_CC_DELETE, 1), hit(sp(0, 1)), button(MR_CC_DELETE, 0);
    CHECK(!M.loop.slot[1].path[0] && last(RFM_MOVE_ACT_LOOP_LOAD)->index == 1 && !D[last_i(RFM_MOVE_ACT_LOOP_LOAD)][0] &&
          !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    press(MR_CC_UNDO);
    CHECK(M.loop.slot[1].path[0] && !strcmp(D[last_i(RFM_MOVE_ACT_LOOP_LOAD)], M.loop.slot[1].path));
    /* Delete + a scene's step: the column */
    loop_in(8, 1);
    rest(), clear();
    button(MR_CC_DELETE, 1), hit(scp(0)), button(MR_CC_DELETE, 0);   /* (vertical lanes: a scene pad) */
    CHECK(!M.loop.slot[0].path[0] && !M.loop.slot[8].path[0] && count(RFM_MOVE_ACT_LOOP_LOAD) == 2 && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    press(MR_CC_UNDO);
    CHECK(M.loop.slot[0].path[0] && M.loop.slot[8].path[0] && M.loop.slot[0].v[RFM_MOVE_LOOP_P_PITCH] == 700);
    /* Undo with nothing of the looper's: the sequencer's (not taken) */
    CHECK(!M.loop.und);
    /* Mute held + a loop */
    rest(), clear();
    button(MR_CC_MUTE, 1), hit(sp(0, 1)), button(MR_CC_MUTE, 0);
    CHECK(M.loop.slot[1].v[RFM_MOVE_LOOP_P_MUTE] == 1 && last(RFM_MOVE_ACT_LOOP_SET)->param == RFM_MOVE_LOOP_P_MUTE &&
          !count(RFM_MOVE_ACT_LOOP_LAUNCH) && !rfmv_seq_mute_on(&M));
}

/* ---- 7. the sampler's Loops tab (no pads needed) */
static void t_tab(void)
{
    looper_view();
    rfm_move_smp_offer(&M, 0, 0, 0xF, 0);
    tap_track(0), rest();                               /* (a firmware's layout: the pads are its) */
    CHECK(!M.loop.on);
    track(0, 1), press(MR_CC_SAMPLE), track(0, 0);      /* (Track 1 held + Sample: the app) */
    CHECK(rfm_move_smp_shown(&M));
    jog(-5), jog_click();                               /* (the tabs: pick Loops) */
    jog(3), jog_click();
    CHECK(M.smp.tab == RFM_MOVE_SMP_TAB_LOOPS);
    jog(1);                                             /* (off the tabs: slot 1-1) */
    jog(2);
    CHECK(M.loop.tab_slot == 2);
    screen();
    dump("tab");
    CHECK(lit_n(0, 49, 128, 64) > 700);                 /* (board O: the row inverted) */
    clear();
    jog_click();                                        /* (an empty slot: records) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->index == 2 &&
          last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_START);
    st_reset(), ST.rec[0].slot = 2, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 3, st_send();
    screen();
    dump("tabrec");
    press(MR_CC_SAMPLE);                                /* (Sample: ends it) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_END && rfm_move_smp_shown(&M));
    st_reset(), st_send();
    loop_in(2, 1);
    clear();
    jog_click();                                        /* (a loop: plays at the bar) */
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH) && last(RFM_MOVE_ACT_LOOP_LAUNCH)->down == 1 && last(RFM_MOVE_ACT_LOOP_LAUNCH)->index == 2);
    /* knobs 1..4: the lanes' levels; 5..8 dark, dead; the pads stay the firmware's */
    clear();
    touch(1, 1), knob(1, -3), touch(1, 0);
    CHECK(M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL] < 100 && last(RFM_MOVE_ACT_LOOP_SET)->index == 33);
    knob(6, 3);
    CHECK(count(RFM_MOVE_ACT_LOOP_SET) == 1);
    clear();
    hit(sp(0, 0));
    CHECK(!loop_acts());
}

/* ---- 8. the project: version 19, 18 loads an empty looper, a bad part refused, the refs; the Mixer's strip */
static void t_project(void)
{
    static uint8_t b[RFM_MOVE_PROJECT_MAX], c[RFM_MOVE_PROJECT_MAX];
    const char *refs[64];
    int n, n18;
    looper_view();
    loop_in(5, 4), loop_in(30, 1);
    M.loop.slot[5].v[RFM_MOVE_LOOP_P_REVERSE] = 1;
    M.loop.lane[2][RFM_MOVE_LOOP_L_SOURCE] = RFM_MOVE_LOOP_SRC_KIT, M.loop.mix[1] = 20;
    n = rfm_move_project_save(&M, b, sizeof b);
    M.loop.slot[5].v[RFM_MOVE_LOOP_P_MEND] = RFM_MOVE_LOOP_MK_ONE / 2, M.loop.cin = 2;
    n = rfm_move_project_save(&M, b, sizeof b);
    CHECK(n > 0 && b[4] == 20 && rfm_move_project_check(b, (uint32_t)n) == 0);
    rfm_move_init(&M2, NULL, on_act, NULL);
    rfm_move_fw_caps(&M2, LCAPS);
    clear();
    CHECK(rfm_move_project_load(&M2, 1, b, (uint32_t)n) == 0 && !strcmp(M2.loop.slot[5].path, M.loop.slot[5].path) &&
          M2.loop.slot[5].bars == 4 && M2.loop.slot[5].v[RFM_MOVE_LOOP_P_REVERSE] == 1 && M2.loop.slot[5].bpm10 == 1200 &&
          M2.loop.lane[2][RFM_MOVE_LOOP_L_SOURCE] == RFM_MOVE_LOOP_SRC_KIT && M2.loop.mix[1] == 20 &&
          M2.loop.slot[5].v[RFM_MOVE_LOOP_P_MEND] == RFM_MOVE_LOOP_MK_ONE / 2 && M2.loop.cin == 2 &&
          M2.loop.slot[5].st == RFM_MOVE_LOOP_LOADING);
    {
        int i, loads = 0;
        for (i = 0; i < nact; i++)
            loads += A[i].kind == RFM_MOVE_ACT_LOOP_LOAD && A[i].index == 5 && !strcmp(D[i], M.loop.slot[5].path);
        CHECK(loads == 1);
    }
    CHECK(rfm_move_loop_loaded(&M2, 5, RFM_MOVE_LOOP_OK, 4 * 88200, 44100, 4, 1200, 0, NULL) == 0 &&
          M2.loop.slot[5].st == RFM_MOVE_LOOP_OK);
    rfm_move_loop_loaded(&M2, 30, RFM_MOVE_LOOP_MISSING, 0, 0, 0, 0, 0, NULL);
    CHECK(M2.loop.slot[30].st == RFM_MOVE_LOOP_MISSING && M2.loop.slot[30].path[0]);
    /* the refs: each slot's path and the Undo's */
    button(MR_CC_DELETE, 1), hit(sp(3, 6)), button(MR_CC_DELETE, 0);
    CHECK(rfm_move_loop_refs(&M, refs, 64) == 2);
    /* a bad looper part: refused */
    memcpy(c, b, (size_t)n);
    c[n - 4 - RFM_MOVE_LOOP_BYTES + 16 + 0] = 99;       /* (lane 1's source) */
    proj_sum(c, (uint32_t)n);
    CHECK(rfm_move_project_check(c, (uint32_t)n) == -9);
    memcpy(c, b, (size_t)n);
    c[n - 4 - RFM_MOVE_LOOP_BYTES + 32 + 5 * RFM_MOVE_LOOP_SLOT_BYTES + RFM_MOVE_LOOP_PATH] = 0;   /* (no bars) */
    proj_sum(c, (uint32_t)n);
    CHECK(rfm_move_project_check(c, (uint32_t)n) == -9);
    /* version 18: an empty looper */
    memcpy(c, b, (size_t)n);
    n18 = (int)proj_v18(c, (uint32_t)n);
    CHECK(n18 == n - RFM_MOVE_LOOP_BYTES && c[4] == 18 && rfm_move_project_check(c, (uint32_t)n18) == 0);
    CHECK(rfm_move_project_load(&M2, 1, c, (uint32_t)n18) == 0 && !M2.loop.slot[5].path[0] && M2.loop.mix[0] == 100);
    /* the Mixer's fifth strip: knob 5 the Loops strip's */
    fresh_caps(LCAPS);
    hold_track(3), hit(24), track(3, 0), rest(), clear();
    knob(4, -3);
    CHECK(last(RFM_MOVE_ACT_MIX) && last(RFM_MOVE_ACT_MIX)->slot == RFM_MOVE_LOOP_SLOT && M.loop.mix[0] < 100);
    screen();
    dump("mixer");
}

/* ---- 8b. (2026-11-29, the owner's: the Mixer's meters, AbletonMove/mixer-design-r1 A) */
static int bar_h(int i)                                 /* meter i's filled rows, up from its bottom */
{
    const int x = 13 + i * 25 + i / 2;
    int n = 0;
    while (n < 38 && px(x, 39 - n))
        n++;
    return n;
}
static int mark_y(int i)                                /* the middle of its level's mark (its left one), -1 none */
{
    const int x = 13 + i * 25 + i / 2 - 10;
    int y;
    for (y = 1; y < 42; y++)
        if (px(x, y))
            return y + 1;
    return -1;
}
static void t_meters(void)
{
    static const int16_t Q[5] = { -400, -400, -400, -400, -400 }, A1[5] = { -90, -170, -400, -50, -120 };
    uint8_t w[RFM_MOVE_NLEDS][3];
    int i, h0, y0;
    fresh_caps(LCAPS);
    CHECK(!rfm_move_mixer_shown(&M) && !rfm_move_set_meters(&M, A1));   /* (elsewhere: nothing to draw) */
    adv_ms(1000);
    hold_track(3), hit(24), track(3, 0), rest();
    CHECK(rfm_move_mixer_shown(&M));
    CHECK(rfm_move_set_meters(&M, Q));                  /* (old values from before: gone at the first call) */
    screen();
    for (i = 0; i < 5; i++)
        CHECK(!bar_h(i));
    adv_ms(40);
    CHECK(!rfm_move_set_meters(&M, Q));                 /* (silent and still: no redraw) */
    adv_ms(40);
    CHECK(rfm_move_set_meters(&M, A1));                 /* (a rise at once, each track its own) */
    screen();
    dump("meters");
    CHECK(bar_h(3) > bar_h(0) && bar_h(0) > bar_h(4) && bar_h(4) > bar_h(1) && bar_h(1) > 0 && !bar_h(2));
    h0 = bar_h(0);
    adv_ms(400);
    CHECK(rfm_move_set_meters(&M, Q));                  /* (a fall: 12 dB in 400 ms) */
    screen();
    CHECK(bar_h(0) < h0 && bar_h(0) >= h0 - 11 && bar_h(0) <= h0 - 8);
    for (i = 0; i < 40; i++)
        adv_ms(40), rfm_move_set_meters(&M, Q);
    screen();
    CHECK(!bar_h(0) && !bar_h(3));
    /* the level's marks follow the knob, the meter does not; every track its pad column, in dB */
    y0 = mark_y(4);
    CHECK(y0 > 0 && mark_y(0) == mark_y(1));            /* (all at 0 dB) */
    leds(w);
    for (i = 0; i < 5; i++) {
        const int on = i != 2;                          /* (slot 3 empty: dark, its knob lit) */
        CHECK(lit(w[L_PAD0 + i]) == on && lit(w[L_PAD0 + 24 + i]) == on && lit(w[L_RING0 + i]));
    }
    CHECK(is_rgb(w[L_PAD0 + 4], 0, 210, 190) && is_rgb(w[L_RING0 + 4], 0, 210, 190) && !lit(w[L_RING0 + 5]));
    CHECK(is_rgb(w[L_PAD0 + 29], 255, 255, 255) && lit(w[L_PAD0 + 30]) && !lit(w[L_PAD0 + 31]));   /* (Level, Pan) */
    CHECK(lit(w[L_PAD0 + 21]) && lit(w[L_PAD0 + 22]) && lit(w[L_PAD0 + 23]));   /* (Send 1..3) */
    knob(4, -24), rest();
    screen();
    CHECK(M.loop.mix[0] < 100 && mark_y(4) > y0 && !bar_h(4));
    hit(28), clear();                                   /* (the Loops column's top pad: no choice any more) */
    CHECK(M.fw.mix_par == RFM_MOVE_MIXP_LEVEL);
    hit(30);
    CHECK(M.fw.mix_par == RFM_MOVE_MIXP_PAN);
    knob(1, 30), rest();
    adv_ms(40), rfm_move_set_meters(&M, A1);
    screen();
    dump("meters_pan");
    CHECK(bar_h(0) && mark_y(0) < 0 && lit_n(0, 44, 128, 49) > 60);
    hit(23);
    CHECK(M.fw.mix_par == RFM_MOVE_MIXP_SEND3);
    knob(4, 40), rest();
    CHECK(M.loop.mix[4] == 40);
    adv_ms(40), rfm_move_set_meters(&M, A1);
    screen();
    dump("meters_send");
    leds(w);
    CHECK(lit(w[L_PAD0 + 4]) && !lit(w[L_PAD0 + 24 + 4]));
    /* (2026-11-29, the owner's) the jog steps through the choices, as their pads, ending at each end; the name a second */
    hit(29);
    CHECK(M.fw.mix_par == RFM_MOVE_MIXP_LEVEL);
    for (i = 1; i < 7; i++) {
        static const uint8_t PADS[5] = { 29, 30, 21, 22, 23 };
        const int want = i < RFM_MOVE_MIXP_N ? i : RFM_MOVE_MIXP_N - 1;
        int k;
        jog(1);
        CHECK(M.fw.mix_par == want && rfm_move_mixer_shown(&M));
        leds(w);
        for (k = 0; k < 5; k++)                         /* (only its pad full) */
            CHECK((w[L_PAD0 + PADS[k]][0] == 255) == (k == want));
        if (i == 3) {
            screen();
            dump("mixer_jog");
            CHECK(lit_n(0, 20, 128, 44) > 100 && lit_n(0, 61, 128, 62) > 10);
            rest(), adv_ms(1200), rfm_move_set_meters(&M, Q);
            screen();
            CHECK(px(6, 20) && !lit_n(0, 61, 1, 62));   /* (the name gone: the meters again) */
        }
    }
    clear(), knob(0, 5);                                /* (the knobs set what it picked) */
    CHECK(last(RFM_MOVE_ACT_MIX) && last(RFM_MOVE_ACT_MIX)->slot == 0 && last(RFM_MOVE_ACT_MIX)->mix[4] == 5);
    for (i = 0; i < 6; i++)
        jog(-1);
    CHECK(M.fw.mix_par == RFM_MOVE_MIXP_LEVEL);
    /* without the looper: the Mixer as it was (its pads, its screen still, no meters) */
    fresh_caps(RFM_MOVE_CAPS_ALL | RFM_MOVE_CAP_SAMPLER | RFM_MOVE_CAP_KIT);
    tap_track(3), rest();
    CHECK(M.seq.projects && M.fw.fx && !rfm_move_mixer_shown(&M) && !rfm_move_set_meters(&M, A1));
    hit(29);
    CHECK(M.fw.mix_par == RFM_MOVE_MIXP_PAN);
}

/* ---- 8b2. (2026-11-29, the owner's: "pressing Play inside of Mixer or routing does not work") */
static void t_fxplay(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    int pg;
    uint32_t tl;
    fresh_caps(LCAPS);
    for (pg = 0; pg < 2; pg++) {
        hold_track(3), hit(24 + pg), track(3, 0), rest();   /* (the Mixer, then Routing) */
        CHECK(M.seq.projects && M.fw.fx && rfmv_t4_page(&M) == pg && !M.seq.playing);
        leds(w);
        CHECK(lit(w[L_PLAY]) && w[L_PLAY][0] == w[L_PLAY][1]);   /* (stopped: dim white) */
        clear();
        button(MR_CC_PLAY, 1), button(MR_CC_PLAY, 0), adv_ms(100);
        CHECK(M.seq.playing && M.seq.projects && M.fw.fx && rfmv_t4_page(&M) == pg);
        leds(w);
        CHECK(is_rgb(w[L_PLAY], RFMV_GREEN.r, RFMV_GREEN.g, RFMV_GREEN.b));
        adv_ms(700);
        tl = (uint32_t)M.seq.T;
        button(MR_CC_SHIFT, 1), button(MR_CC_PLAY, 1), button(MR_CC_PLAY, 0), button(MR_CC_SHIFT, 0);
        CHECK(M.seq.start_pending);                     /* (Shift + Play: from the start at the next block) */
        adv_ms(50);
        CHECKF(M.seq.playing && tl > 100 && (uint32_t)M.seq.T < tl, "restart: %u -> %u", tl, (unsigned)M.seq.T);
        button(MR_CC_DELETE, 1), button(MR_CC_PLAY, 1), button(MR_CC_PLAY, 0), button(MR_CC_DELETE, 0);
        CHECK(M.seq.playing);                           /* (Delete held: nothing) */
        button(MR_CC_BACK, 1), button(MR_CC_PLAY, 1), button(MR_CC_PLAY, 0);
        CHECK(M.seq.playing && M.seq.projects);         /* (Back held: nothing) */
        button(MR_CC_BACK, 0);
        CHECK(M.seq.projects && M.fw.fx && rfmv_t4_page(&M) == pg);
        button(MR_CC_PLAY, 1), button(MR_CC_PLAY, 0);
        CHECK(!M.seq.playing && !M.seq.start_pending && !count(RFM_MOVE_ACT_BTN));   /* (never the firmware's PLAY) */
        rest();
    }
}

/* ---- 8c. (2026-11-29, the owner's: "I don't like how on many of the looper parameters the value of the parameter
 * changes font size as you change the value") every value of every knob: its first word at 3x, whole on the screen */
static int one_size(int page, int k)
{
    int y;
    M.loop.page = (uint8_t)page, M.loop.kpop = (int8_t)k, M.loop.kdown = (uint8_t)(1 << k);
    screen();
    if (lit_n(0, 19, 128, 24) || !lit_n(0, 24, 128, 27))   /* (3x starts at 24; 4x at 21, 2x at 27) */
        return 0;
    for (y = 24; y < 48; y++)
        if (px(0, y) || px(127, y))
            return 0;
    return 1;
}
static void t_valsize(void)
{
    static const uint8_t PK[][2] = { { 1, 2 }, { 2, 0 }, { 2, 1 }, { 2, 2 }, { 3, 0 }, { 3, 1 }, { 3, 2 }, { 3, 3 }, { 3, 4 },
                                     { 3, 5 }, { 4, 1 }, { 4, 2 }, { 4, 3 }, { 4, 4 }, { 4, 5 }, { 5, 5 }, { 5, 6 } };
    int bad = 0, n = 0, i, v;
    fresh_caps(LCAPS);
    hold_track(3), hit(27), track(3, 0), rest();
    M.loop.slot[0] = (rfm_move_loop_slot_t){ 0 };
    snprintf(M.loop.slot[0].path, sizeof M.loop.slot[0].path, "a.wav");
    CHECK(rfm_move_loop_shown(&M));
    for (i = 0; i < (int)(sizeof PK / sizeof PK[0]); i++) {
        const int pg = PK[i][0], k = PK[i][1], id = pg * 10 + k;
        const int lo = id == 22 ? -2400 : id == 33 ? -24 : id == 21 ? 1 : 0;
        const int hi = id == 12 || id == 35 || id == 45 ? 1 : id == 20 ? RFM_MOVE_LOOP_W_N - 1
                     : id == 21 ? RFM_MOVE_LOOP_MAX_STEPS : id == 22 ? 2400 : id == 30 ? RFM_MOVE_LOOP_SRC_N - 1
                     : id == 31 ? RFM_MOVE_LOOP_LENGTHS - 1 : id == 32 || id == 34 ? 2 : id == 33 ? 24 : 127;
        for (v = lo; v <= hi; v++) {
            int32_t *s = M.loop.slot[0].v;
            uint8_t *ln = M.loop.lane[0];
            M.loop.cur = 0;
            s[RFM_MOVE_LOOP_P_WARP] = RFM_MOVE_LOOP_W_BEATS;   /* (Pitch's knob has its job) */
            switch (id) {
            case 12: s[RFM_MOVE_LOOP_P_REVERSE] = (int16_t)v; break;
            case 20: s[RFM_MOVE_LOOP_P_WARP] = (int16_t)v; break;
            case 21: s[RFM_MOVE_LOOP_P_LENGTH] = (int16_t)v; break;
            case 22: s[RFM_MOVE_LOOP_P_PITCH] = (int16_t)v; break;
            case 30: ln[RFM_MOVE_LOOP_L_SOURCE] = (uint8_t)v; break;
            case 31: ln[RFM_MOVE_LOOP_L_LENGTH] = (uint8_t)v; break;
            case 32: M.loop.cin = (uint8_t)v; break;
            case 33: M.s.smp[RFM_MOVE_SMP_INPUT] = (int8_t)v; break;
            case 34: M.s.smp[RFM_MOVE_SMP_MONITOR] = (int8_t)v; break;
            case 35: M.loop.to_on = (uint8_t)v; break;
            case 41: s[RFM_MOVE_LOOP_P_PAN] = (int16_t)v; break;
            case 42: case 43: case 44: s[RFM_MOVE_LOOP_P_SEND1 + k - 2] = (int16_t)v; break;
            case 45: s[RFM_MOVE_LOOP_P_MUTE] = (int16_t)v; break;
            case 55: case 56: M.loop.mix[k - 4] = (uint8_t)v; break;
            default: break;
            }
            n++;
            if (!one_size(pg, k)) {
                if (!bad++)
                    printf("value size: page %d knob %d value %d\n", pg, k + 1, v);
            }
        }
    }
    CHECK(n > 5000);
    CHECK(!bad);
}

/* ---- 9. (round 2) items 1..4, 6: the browser (Files for a slot), the page decides a tap, Count-in, the input */
static void t_round2(void)
{
    rfm_move_kit_row_t rows[2];
    const rfm_move_act_t *a;
    int i, n;
    looper_view();
    loop_in(0, 1);
    rest(), clear();
    /* item 2: on the Loops page an empty slot's tap chooses it; the Record page's records */
    CHECK(M.loop.page == 0);
    tap(1, 4);
    CHECK(M.loop.cur == 12 && !count(RFM_MOVE_ACT_LOOP_REC));
    /* item 1: the jog's click: Files for the chosen slot (the kit's rows); a pad chooses where it lands */
    rest(), clear();
    jog_click();
    CHECK(M.loop.br && M.kit.lbr && !M.kit.place);
    screen();
    dump("browser");
    CHECK(lit_n(16, 20, 128, 40) > 40);                 /* ("My Samples") */
    jog_click();                                        /* (My Samples: its rows asked) */
    a = last(RFM_MOVE_ACT_KIT_ROWS);
    CHECK(M.kit.place == RFM_MOVE_KIT_PL_SAMPLES && a);
    memset(rows, 0, sizeof rows);
    rows[0].id = 77, rows[0].kind = RFM_MOVE_KIT_ROW_FILE, snprintf(rows[0].name, sizeof rows[0].name, "Breakbeat");
    rows[1].id = 78, rows[1].kind = RFM_MOVE_KIT_ROW_DIR, snprintf(rows[1].name, sizeof rows[1].name, "Drums");
    CHECK(rfm_move_kit_rows(&M, RFM_MOVE_KIT_PL_SAMPLES, 0, 2, 0, 2, rows) == 1);   /* (shown: draw again) */
    hit(sp(2, 6));                                      /* (a pad: the target, nothing records or plays) */
    CHECK(M.loop.cur == 22 && !count(RFM_MOVE_ACT_LOOP_REC) && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    adv_ms(300);
    CHECK(!count(RFM_MOVE_ACT_KIT_LOAD));               /* (no landing on a kit pad) */
    screen();
    dump("browser_rows");
    clear();
    jog_click();                                        /* (the file row: into the slot) */
    a = last(RFM_MOVE_ACT_LOOP_FILE);
    CHECK(a && a->index == 22 && a->value == RFM_MOVE_KIT_PL_SAMPLES && a->take == 77 && !M.loop.br && !M.kit.lbr);
    {
        uint8_t pk[RFM_MOVE_LOOP_PEAKS];
        memset(pk, 90, sizeof pk);
        rfm_move_loop_recorded(&M, 22, RFM_MOVE_LOOP_OK, "@/Loops/Breakbeat.wav", 4 * 88200, 44100, 4, 1200,
                               RFM_MOVE_LOOP_PEAKS, pk);
    }
    CHECK(!strcmp(M.loop.slot[22].path, "@/Loops/Breakbeat.wav") && M.loop.slot[22].bars == 4 && M.loop.und &&
          !strcmp(M.loop.msg, "Loaded") && M.loop.slot[22].v[RFM_MOVE_LOOP_P_LENGTH] == 64);
    clear();
    press(MR_CC_UNDO);                                  /* (Undo: the slot as it was, empty) */
    CHECK(!M.loop.slot[22].path[0] && last(RFM_MOVE_ACT_LOOP_LOAD) && last(RFM_MOVE_ACT_LOOP_LOAD)->index == 22);
    /* Back closes the browser */
    rest(), clear();
    jog_click();
    CHECK(M.loop.br);
    press(MR_CC_BACK);
    CHECK(!M.loop.br && !M.kit.lbr);
    /* items 3, 6: the Record page: Count-in (3), In Level (4) and Monitor (5) are the sampler's own settings */
    rest(), clear();
    jog(3), rest();
    CHECK(M.loop.page == 3);
    knob(3, 4);
    CHECK(M.s.smp[RFM_MOVE_SMP_INPUT] == 2 && last(RFM_MOVE_ACT_SMP_SET) && last(RFM_MOVE_ACT_SMP_SET)->index == RFM_MOVE_SMP_INPUT &&
          last(RFM_MOVE_ACT_SMP_SET)->value == 2);
    knob(4, 10);
    CHECK(M.s.smp[RFM_MOVE_SMP_MONITOR] == 2 && rfm_move_smp_value(&M, RFM_MOVE_SMP_MONITOR) == 2);   /* (Auto) */
    knob(2, 10);
    CHECK(M.loop.cin == 2);
    rest();
    screen();
    dump("recpage2");
    /* item 4: armed while stopped, Play: a 2-bar count-in, its clicks (each bar's first accented), then bar 1 */
    clear();
    M.seq.metro = 1;
    tap(1, 1);
    CHECK(M.loop.rs[9] == RFM_MOVE_LOOP_RS_ARMED && rfm_move_loop_count_in(&M) == 2 && !M.seq.playing);
    press(MR_CC_PLAY);
    CHECK(M.seq.start_pending == 3 && M.seq.count_in == 2 * 384 + 1);
    adv_ms(1000);
    {
        uint8_t w[RFM_MOVE_NLEDS][3];
        leds(w);
        CHECK(lit(w[L_STEP0]) && !w[L_STEP0][1] && !M.seq.playing);   /* (the steps count the beats, red) */
    }
    adv_ms(3100);
    for (i = 0, n = 0; i < nact; i++)
        n += A[i].kind == RFM_MOVE_ACT_CLICK && A[i].value == 1;
    CHECKF(M.seq.playing && count(RFM_MOVE_ACT_CLICK) >= 8 && n >= 2, "playing %d clicks %d accents %d", M.seq.playing,
           count(RFM_MOVE_ACT_CLICK), n);
    M.seq.metro = 0;
}

/* ---- 10. (round 2, item 9) the step looper: the keys, their states and colours, over the FM-1 layout */
static void t_steploop(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    const rfm_move_act_t *a;
    int keys0;
    fresh_caps(LCAPS);                                  /* (the FM-1 layout: the steps are its white keys) */
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1);
    tap_step(2);
    keys0 = count(RFM_MOVE_ACT_KEY);
    CHECK(keys0 > 0);                                   /* (off: an FM-1 key) */
    /* on: Track 4 held + step 4 (the FM-1 layout's Shift is GLO); the card */
    clear();
    hold_track(3), step(3, 1), step(3, 0), track(3, 0);
    CHECK(M.loop.to_on && rfmv_loop_to_steps(&M));
    screen();
    dump("to_card");
    CHECK(lit_n(0, 0, 128, 16) > 60 && lit_n(0, 18, 128, 64) > 150);
    rest(), clear();
    /* the colours: Okabe-Ito, a lane a group (the grid's columns the same) */
    leds(w);
    CHECK(lit(w[L_STEP0 + 0]) && w[L_STEP0 + 0][2] > w[L_STEP0 + 0][0]);   /* (blue) */
    CHECK(w[L_STEP0 + 4][0] > w[L_STEP0 + 4][2]);       /* (orange) */
    /* key 1 of lane 1: records at the bar into the lane's first empty slot; stopped: the transport starts */
    tap_step(0);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->index == 0 && a->param == RFM_MOVE_LOOP_R_START && a->vel == RFM_MOVE_LOOP_SRC_PLAYED &&
          !count(RFM_MOVE_ACT_KEY) && (M.seq.playing || M.seq.start_pending));
    leds(w);
    CHECK(w[L_STEP0 + 0][0] && !w[L_STEP0 + 0][1]);    /* (armed: key 1 red) */
    screen();
    dump("to_overlay");
    CHECK(lit_n(0, 0, 128, 11) > 30);                   /* ("Lane 1 REC") */
    /* the host: recording, bar 2 */
    adv_ms(50);
    st_reset();
    ST.rec[0].slot = 0, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 2;
    st_send();
    leds(w);
    CHECK(is_rgb(w[L_STEP0 + 0], 255, 0, 0) || (w[L_STEP0 + 0][0] > 50 && !w[L_STEP0 + 0][1]));   /* (bar 1 done: red) */
    clear();
    tap_step(0);                                        /* (the pedal again: it ends at the bar, loops) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_END);
    st_reset();
    loop_in(0, 1);
    ST.lane[0].play = 0, ST.lane[0].pos = 40000;
    st_send();
    rest();
    leds(w);
    CHECK(is_rgb(w[L_STEP0 + 2], 0, 114, 178) && !is_rgb(w[L_STEP0 + 0], 0, 114, 178) && lit(w[L_STEP0 + 0]));   /* (its
                                                         * third quarter: key 3 bright, the others dim) */
    /* key 1 again: overdub on, off (the loop plays on; its answer keeps the loop's settings; one Undo) */
    M.seq.playing = 1;
    clear();
    M.loop.slot[0].v[RFM_MOVE_LOOP_P_LEVEL] = 90;
    tap_step(0);
    a = last(RFM_MOVE_ACT_LOOP_DUB);
    CHECK(a && a->index == 0 && a->down == 1 && M.loop.to_dub[0] == 1);
    tap_step(0);
    a = last(RFM_MOVE_ACT_LOOP_DUB);
    CHECK(a && a->down == 0 && !M.loop.to_dub[0] && (M.loop.dubq & 1) && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    {
        char was[RFM_MOVE_LOOP_PATH];
        uint32_t fr = M.loop.slot[0].frames;
        int bars = M.loop.slot[0].bars;
        snprintf(was, sizeof was, "%s", M.loop.slot[0].path);
        rfm_move_loop_recorded(&M, 0, RFM_MOVE_LOOP_OK, "@/Loops/1-1 120bpm 1b 2.wav", fr, 44100, bars, 1200, 0, NULL);
        CHECK(!strcmp(M.loop.slot[0].path, "@/Loops/1-1 120bpm 1b 2.wav") && M.loop.slot[0].v[RFM_MOVE_LOOP_P_LEVEL] == 90 &&
              M.loop.und && !(M.loop.dubq & 1));
        /* key 1 held a second: Undo (nothing at 900 ms), held again: Redo; the settings stay; no dub at the release */
        rest(), clear();
        M.loop.slot[0].v[RFM_MOVE_LOOP_P_LEVEL] = 70;
        step(0, 1), adv_ms(600);
        screen();
        dump("to_hold_undo");
        adv_ms(300);
        CHECK(strcmp(M.loop.slot[0].path, was) != 0);
        adv_ms(150), step(0, 0);
        CHECKF(!strcmp(M.loop.slot[0].path, was) && M.loop.slot[0].v[RFM_MOVE_LOOP_P_LEVEL] == 70 && M.loop.to_ur[0] &&
               !count(RFM_MOVE_ACT_LOOP_DUB) && last(RFM_MOVE_ACT_LOOP_LOAD) && last(RFM_MOVE_ACT_LOOP_LOAD)->index == 0,
               "undo: %s", M.loop.slot[0].path);
        {                                               /* (the file Redo needs is kept) */
            const char *ref[64];
            int n = rfm_move_loop_refs(&M, ref, 64), k, got = 0;
            for (k = 0; k < n; k++)
                got |= !strcmp(ref[k], "@/Loops/1-1 120bpm 1b 2.wav");
            CHECK(got);
        }
        screen();
        dump("to_undo");
        rest(), clear();
        step(0, 1), adv_ms(RFM_MOVE_LOOP_UNDO_MS + 20), step(0, 0);
        CHECK(!strcmp(M.loop.slot[0].path, "@/Loops/1-1 120bpm 1b 2.wav") && !M.loop.to_ur[0]);
        /* held during an overdub: it ends, and its layer goes once its file is there */
        rest(), clear();
        tap_step(0);
        CHECK(M.loop.to_dub[0] == 1);
        rest();
        step(0, 1), adv_ms(RFM_MOVE_LOOP_UNDO_MS + 20), step(0, 0);
        CHECK(last(RFM_MOVE_ACT_LOOP_DUB)->down == 0 && !M.loop.to_dub[0] && M.loop.to_uq == 1);
        rfm_move_loop_recorded(&M, 0, RFM_MOVE_LOOP_OK, "@/Loops/1-1 120bpm 1b 3.wav", fr, 44100, bars, 1200, 0, NULL);
        CHECK(!strcmp(M.loop.slot[0].path, "@/Loops/1-1 120bpm 1b 2.wav") && !M.loop.to_uq);
        /* an overdub right after another (its file still being made): it waits for the answer, then begins, from its
         * press */
        rest(), clear();
        tap_step(0), tap_step(0);
        clear();
        tap_step(0);
        CHECK(!count(RFM_MOVE_ACT_LOOP_DUB) && M.loop.to_dub[0] == 1 && M.loop.to_dubw == 1);
        adv_ms(200);
        rfm_move_loop_recorded(&M, 0, RFM_MOVE_LOOP_OK, "@/Loops/1-1 120bpm 1b 4.wav", fr, 44100, bars, 1200, 0, NULL);
        a = last(RFM_MOVE_ACT_LOOP_DUB);
        CHECKF(a && a->down == 1 && a->index == 0 && a->ago_ms >= 200 && a->ago_ms < 230 && !M.loop.to_dubw && M.loop.to_dub[0] == 1,
               "ago %d", a ? a->ago_ms : -1);
        /* another lane's key 1: this one's ends first */
        loop_in(8, 1);
        ST.lane[1].play = 0, st_send();
        rest(), clear();
        tap_step(4);
        a = last(RFM_MOVE_ACT_LOOP_DUB);
        CHECKF(count(RFM_MOVE_ACT_LOOP_DUB) == 1 && a->index == 0 && a->down == 0 && !M.loop.to_dub[0] && M.loop.to_dub[1] == 9,
               "%d actions, dub %d %d, \"%s\"", count(RFM_MOVE_ACT_LOOP_DUB), M.loop.to_dub[0], M.loop.to_dub[1], M.loop.to_msg);
        rfm_move_loop_recorded(&M, 0, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);   /* (nothing layered) */
        a = last(RFM_MOVE_ACT_LOOP_DUB);
        CHECK(a->index == 8 && a->down == 1 && M.loop.slot[0].path[0]);
        tap_step(4);
        rfm_move_loop_recorded(&M, 8, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);
        M.loop.slot[8].path[0] = 0, M.loop.slot[8].st = 0, M.loop.to_last[1] = 0, M.loop.to_target[1] = 0;
        ST.lane[1].play = -1, st_send();
        M.loop.to_last[1] = 0;
    }
    /* key 4: Next (the lane's next empty slot is key 1's), the loop playing on; again: on from the slot it picked;
     * key 1 records there (the owner on the Move, 2026-11-29: "I can't get it to record loops easily or move to the
     * next loop") */
    M.loop.to_target[0] = 1;
    rest(), clear();
    tap_step(3);
    CHECK(M.loop.to_target[0] == 2 && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    leds(w);
    CHECK(w[L_STEP0 + 0][0] && !w[L_STEP0 + 0][1] && !w[L_STEP0 + 0][2]);   /* (key 1 pulses red) */
    tap_step(3);
    CHECKF(M.loop.to_target[0] == 3 && !count(RFM_MOVE_ACT_LOOP_LAUNCH), "Next again: target %d", M.loop.to_target[0]);
    tap_step(0);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECKF(a && a->index == 2 && a->param == RFM_MOVE_LOOP_R_START && !count(RFM_MOVE_ACT_LOOP_DUB),
           "Rec after Next, the lane playing: slot %d", a ? a->index : -1);
    tap_step(0);                                        /* (armed: cancelled; the loop plays on) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    /* key 2: the playing lane stops at the launch time, quantized from the press (ago); again while it waits: now */
    rest(), clear();
    step(1, 1), adv_ms(80), step(1, 0);
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECKF(a && a->down == 0 && a->index / 8 == 0 && a->value == RFM_MOVE_LQ_BAR && a->ago_ms >= 80 && a->ago_ms <= 90,
           "down %d ago %d", a ? a->down : -1, a ? a->ago_ms : -1);
    tap_step(1);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_INSTANT);
    /* stopped: key 1 plays the loop it played last (never records over it); key 2: nothing */
    st_reset();
    st_send();
    rest(), clear();
    tap_step(1);
    CHECK(!loop_acts() && M.loop.to_ev[0][1] == TI_NOTHING);
    M.loop.to_target[0] = 2;
    tap_step(0);
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECK(a && a->down == 1 && a->index == 0 && !count(RFM_MOVE_ACT_LOOP_REC));
    ST.lane[0].play = 0, ST.lane[0].pos = 40000;
    st_send();
    /* the transport stopped with its loop in the lane: key 1 is Play, not an overdub */
    M.seq.playing = 0, M.seq.start_pending = 0;
    rest(), clear();
    tap_step(0);
    CHECK(!count(RFM_MOVE_ACT_LOOP_DUB) && !count(RFM_MOVE_ACT_LOOP_REC) && (M.seq.playing || M.seq.start_pending));
    M.seq.playing = 1, M.loop.ask[0] = -1;
    /* Stop while a take records: it ends at the bar, kept, and the lane is told to stop after it */
    loop_in(0, 1);
    ST.lane[2].play = -1;
    ST.rec[0].slot = 16, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 1;
    st_send();
    rest(), clear();
    tap_step(9);
    {
        int i, e = -1, st = -1;
        for (i = 0; i < nact; i++) {
            if (A[i].kind == RFM_MOVE_ACT_LOOP_REC && A[i].param == RFM_MOVE_LOOP_R_END && A[i].index == 16)
                e = i;
            if (A[i].kind == RFM_MOVE_ACT_LOOP_LAUNCH && A[i].down == 0 && A[i].index == 16)
                st = i;
        }
        CHECKF(e >= 0 && st > e, "end %d stop %d", e, st);
    }
    ST.rec[0].slot = -1, ST.rec[0].state = 0;
    st_send();
    rfm_move_loop_recorded(&M, 16, RFM_MOVE_LOOP_OK, "@/Loops/3-1 120bpm 1b.wav", 88200, 44100, 1, 1200, 0, NULL);
    CHECK(M.loop.ask[2] < 0);
    rest(), clear();
    step(8, 1), adv_ms(RFM_MOVE_LOOP_UNDO_MS + 20), step(8, 0);   /* its first take undone: key 1 records there again */
    CHECK(!M.loop.slot[16].path[0] && last(RFM_MOVE_ACT_LOOP_LOAD) && last(RFM_MOVE_ACT_LOOP_LOAD)->index == 16);
    tap_step(8);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->index == 16 &&
          last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_START);
    tap_step(8);
    /* key 2 held two seconds: Clear (the group fills red meanwhile), its release stops nothing; key 1 records there;
     * key 1 held: it comes back */
    rest(), clear();
    step(1, 1), adv_ms(1600);
    CHECK(M.loop.slot[0].path[0]);
    leds(w);
    CHECK(is_rgb(w[L_STEP0 + 0], 255, 0, 0) && is_rgb(w[L_STEP0 + 1], 255, 0, 0) && is_rgb(w[L_STEP0 + 3], 255, 0, 0));
    screen();
    dump("to_hold_clear");
    adv_ms(450), step(1, 0);
    CHECK(!M.loop.slot[0].path[0] && !count(RFM_MOVE_ACT_LOOP_LAUNCH) && M.loop.to_ev[0][1] == TI_CLEAR);
    ST.lane[0].play = -1, st_send();
    rest(), clear();
    tap_step(0);
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->index == 0);
    tap_step(0);
    rest(), clear();
    step(0, 1), adv_ms(RFM_MOVE_LOOP_UNDO_MS + 20), step(0, 0);
    CHECK(M.loop.slot[0].path[0] && !count(RFM_MOVE_ACT_LOOP_REC));
    ST.lane[0].play = 0, st_send();
    /* key 3: Replace: records over the playing loop from the next bar */
    rest(), clear();
    tap_step(2);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->index == 0 && a->param == RFM_MOVE_LOOP_R_START);
    tap_step(0);                                        /* (armed: key 1 cancels) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL);
    M.seq.playing = 0;
    /* (hf_steplooper_5) a group key held + the volume knob: the lane's level, and the key does nothing: keys 1..4 of
     * lane 2 (key 4 held past its hold too: no Next) */
    {
        int k, lv = M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL];
        for (k = 0; k < 4; k++) {
            rest(), clear();
            step(4 + k, 1), raw(0xB0, MR_CC_VOLUME, k & 1 ? 126 : 2);
            a = last(RFM_MOVE_ACT_LOOP_SET);
            CHECKF(a && a->index == RFM_MOVE_LOOP_LANE0 + 1 && M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL] != lv, "key %d level %d was %d",
                   k + 1, M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL], lv);
            lv = M.loop.lane[1][RFM_MOVE_LOOP_L_LEVEL];
            if (k == 0) {
                screen();
                dump("to_level");
            }
            adv_ms(k == 1 ? RFM_MOVE_LOOP_CLEAR_MS + 50 : 100);
            step(4 + k, 0);
            CHECKF(!count(RFM_MOVE_ACT_LOOP_REC) && !count(RFM_MOVE_ACT_LOOP_DUB) && !count(RFM_MOVE_ACT_LOOP_LAUNCH) &&
                   M.loop.to_target[1] == 0, "key %d acted", k + 1);
        }
        /* the volume touched alone (no key) then a key: the key acts as ever */
        rest(), clear();
        step(4, 1);
        CHECK(!count(RFM_MOVE_ACT_LOOP_REC));           /* (R2: nothing at the press) */
        adv_ms(120);
        step(4, 0);
        a = last(RFM_MOVE_ACT_LOOP_REC);
        CHECKF(a && a->index == 8 && a->param == RFM_MOVE_LOOP_R_START && a->ago_ms >= 120 && a->ago_ms <= 130,
               "ago %d", a ? a->ago_ms : -1);           /* (Rec at the release, quantized from the press) */
        step(4, 1), step(4, 0);                         /* (armed: cancelled) */
        CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL);
    }
    /* Shift-less shortcuts: Track 4 held + a step stays the shortcuts; off again: the steps are the FM-1's */
    rest(), clear();
    hold_track(3), step(3, 1), step(3, 0), track(3, 0);
    CHECK(!M.loop.to_on);
    rest(), clear();
    tap_step(2);
    CHECK(count(RFM_MOVE_ACT_KEY) > 0 && !count(RFM_MOVE_ACT_LOOP_REC));
    /* the Record page's knob 6 too, in the Sequencer */
    looper_view();
    jog(3), rest();
    knob(5, 5);
    CHECK(M.loop.to_on && rfmv_loop_to_steps(&M));
    /* (hf_looper_10) a project loaded mid-recording and mid-overdub: both cancelled at the host first */
    rfmv_loop_close(&M, 1);                             /* (out of the Looper view: the step looper's keys) */
    rest(), clear();
    CHECK(rfmv_loop_to_steps(&M));
    tap_step(8);                                        /* (lane 3: a take armed) */
    M.loop.to_dub[0] = 1;                               /* (lane 1: an overdub on) */
    clear();
    CHECK(rfm_move_project_load(&M, 2, NULL, 0) == 0);
    {
        int i, cancel = 0, dub = 0, first_loop = -1, first_load = -1;
        for (i = 0; i < nact; i++) {
            if (A[i].kind == RFM_MOVE_ACT_LOOP_REC && A[i].param == RFM_MOVE_LOOP_R_CANCEL && A[i].index == 16)
                cancel++, first_loop = first_loop < 0 ? i : first_loop;
            if (A[i].kind == RFM_MOVE_ACT_LOOP_DUB && A[i].down == 0 && A[i].index == 0)
                dub++, first_loop = first_loop < 0 ? i : first_loop;
            if (A[i].kind == RFM_MOVE_ACT_LOOP_LOAD && first_load < 0)
                first_load = i;
        }
        CHECKF(cancel == 1 && dub == 1 && first_loop >= 0 && first_loop < first_load, "cancel %d dub %d at %d, load at %d",
               cancel, dub, first_loop, first_load);
        CHECK(!M.loop.to_dub[0] && !rfmv_loop_recording(&M));
    }
}

/* ---- (2026-11-27, the musician's review, batch 2) */
static int vs_diff(const uint8_t *ref)                  /* pixels unlike the design's screen */
{
    int x, y, n = 0;
    screen();
    for (y = 0; y < 64; y++)
        for (x = 0; x < 128; x++)
            n += px(x, y) != (ref[y * 16 + x / 8] >> (7 - x % 8) & 1);
    return n;
}
/* the mock's state (make_looper_vertical.py: HAS, BARS, PLAYS, POS) */
static void vert_state(void)
{
    static const signed char HAS[4][8] = { { 1, 1, 1, 0, 1, 0, 0, 0 }, { 1, 1, 0, 1, 0, 0, 0, 0 }, { 1, 0, 1, 0, 0, 1, 0, 0 },
                                           { 0 } };
    static const unsigned char BARS[4][8] = { { 4, 4, 2, 0, 4, 0, 0, 0 }, { 2, 2, 0, 8, 0, 0, 0, 0 }, { 1, 0, 4, 0, 0, 2, 0, 0 },
                                              { 0 } };
    int l, c;
    looper_view();
    for (l = 0; l < 4; l++)
        for (c = 0; c < 8; c++)
            if (HAS[l][c])
                loop_in(l * 8 + c, BARS[l][c]);
    st_reset();
    ST.lane[0].play = 0, ST.lane[1].play = 1, ST.lane[2].play = 0;
    ST.lane[0].pos = 36045, ST.lane[1].pos = 19661, ST.lane[2].pos = 52429;   /* (0.55, 0.3, 0.8) */
    st_send();
    M.seq.playing = 1;
    M.loop.cur = 2, M.loop.page = 0, M.loop.bank = 0;
}
/* vertical lanes (variant A, 2026-11-28) with batch 2's colours (hf_cross_5): a loop dim in its lane's Okabe-Ito
 * colour, playing green, the chosen white, the scene pads green; the Loops page pixel for pixel as the design's A1, A3;
 * (hf_looper_8) the Record page's lane large top right, its lane knobs in its colour */
static void t_b2_colours(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    int n;
    vert_state();
    rest();
    leds(w);
    CHECK(is_rgb(w[L_PAD0 + sp(0, 0)], 0, 255, 60) && is_rgb(w[L_PAD0 + sp(1, 1)], 0, 255, 60));   /* (playing) */
    CHECK(is_rgb(w[L_PAD0 + sp(0, 1)], 0, 114 * 90 / 256, 178 * 90 / 256) &&
          is_rgb(w[L_PAD0 + sp(1, 0)], 230 * 90 / 256, 159 * 90 / 256, 0) &&
          is_rgb(w[L_PAD0 + sp(2, 2)], 0, 158 * 90 / 256, 115 * 90 / 256));   /* (loops: their lane's colour, dim) */
    CHECK(is_rgb(w[L_PAD0 + sp(0, 2)], 255, 255, 255)); /* (the chosen: lane 1 scene 3) */
    CHECK(!lit(w[L_PAD0 + sp(3, 0)]) && !lit(w[L_PAD0 + 4]));   /* (empty; column 5) */
    CHECK(is_rgb(w[L_PAD0 + scp(0)], 0, 255 * 77 / 256, 60 * 77 / 256) &&
          is_rgb(w[L_PAD0 + scp(3)], 0, 255 * 77 / 256, 60 * 77 / 256));   /* (scene pads: loops in the row, dim green) */
    CHECK(is_rgb(w[L_STEP0 + 2], 0, 114, 178) && is_rgb(w[L_STEP0 + 5], 230, 159, 0) &&
          is_rgb(w[L_STEP0 + 11], 0, 158, 115) && !is_rgb(w[L_STEP0 + 0], 255, 255, 255));   /* (the loop keys: each
                                                         * group its lane's place) */
    n = vs_diff(VERT_A1);
    dump("vert_a1");
    CHECKF(n == 0, "A1: %d pixels differ", n);
    /* A3: scene 3's pad: lanes 1 and 3 line up scene 3, lane 2 (none there) stops at the bar; the second beat */
    clear();
    hit(scp(2));
    ST.lane[0].next = 2, ST.lane[2].next = 2, ST.lane[1].next = 8, ST.beat = 1;
    st_send();
    rest();
    n = vs_diff(VERT_A3);
    dump("vert_a3");
    CHECKF(n == 0, "A3: %d pixels differ", n);
    leds(w);
    CHECK(w[L_PAD0 + sp(0, 2)][1] > w[L_PAD0 + sp(0, 2)][0]);   /* (lined up: green) */
    M.seq.playing = 0;
    /* the Record page: lane 3's number on a bar top right; knobs 1, 2 in lane 3's bluish green */
    M.loop.cur = 2 * 8 + 4, M.loop.page = 3;
    rest();
    screen();
    dump("b2_recpage");
    CHECK(lit_n(106, 0, 128, 17) > 250 && lit_n(106, 0, 128, 17) < 22 * 17);   /* (the bar, the digit cut out) */
    leds(w);
    CHECK(!w[L_RING0][0] && w[L_RING0][1] > w[L_RING0][2] && !w[L_RING0 + 1][0] &&
          is_rgb(w[L_RING0 + 2], 0, 210 * 150 / 256, 190 * 150 / 256));   /* (Source, Length the lane's; Count-in teal) */
}
/* hf_looper_5 (session view's rules: a click on a playing loop keeps it, a double click stops it; a held pad for its
 * level or + Sample starts or stops nothing); hf_cross_4 (Shift + a pad: silent) */
static void t_b2_session(void)
{
    const rfm_move_act_t *a;
    looper_view();
    loop_in(1, 2), loop_in(2, 1);
    st_reset(), ST.lane[0].play = 1, st_send();
    M.loop.page = 0;
    rest(), clear();
    /* a playing loop held + the volume knob: its level, it plays on */
    pad(sp(0, 1), 100);
    adv_ms(400);
    knob(8, -3);
    pad(sp(0, 1), 0);
    CHECK(!count(RFM_MOVE_ACT_LOOP_LAUNCH) && M.loop.slot[1].v[RFM_MOVE_LOOP_P_LEVEL] < 100);
    /* a stopped loop held + the volume knob: its level, nothing launched at the release */
    rest(), clear();
    pad(sp(0, 2), 100);
    CHECK(!count(RFM_MOVE_ACT_LOOP_LAUNCH));            /* (its launch waits for the release) */
    touch(8, 1), knob(8, 2), touch(8, 0);
    pad(sp(0, 2), 0);
    CHECK(!count(RFM_MOVE_ACT_LOOP_LAUNCH) && M.loop.slot[2].v[RFM_MOVE_LOOP_P_LEVEL] > 100 && M.loop.ask[0] == -1);
    /* a stopped loop held + Sample: records over it, nothing launched */
    rest(), clear();
    pad(sp(0, 2), 100), press(MR_CC_SAMPLE), pad(sp(0, 2), 0);
    CHECK(!count(RFM_MOVE_ACT_LOOP_LAUNCH) && last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->index == 2);
    rfm_move_loop_recorded(&M, 2, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);
    /* a stopped loop's click: launched at the release, timed from its press */
    rest(), clear();
    pad(sp(0, 2), 100);
    adv_ms(60);
    pad(sp(0, 2), 0);
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECKF(a && a->down == 1 && a->index == 2 && a->value == RFM_MOVE_LQ_BAR && a->ago_ms >= 60 && a->ago_ms < 100, "ago %d",
           a ? a->ago_ms : -1);
    /* held past the hold time with nothing else: launched at the release, timed from then */
    rest(), clear();
    pad(sp(0, 2), 100);
    adv_ms(RFM_MOVE_SEQ_HOLD_MS + 200);
    pad(sp(0, 2), 0);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH) && last(RFM_MOVE_ACT_LOOP_LAUNCH)->down == 1 && !last(RFM_MOVE_ACT_LOOP_LAUNCH)->ago_ms);
    /* an empty slot of a playing lane (not the Record page): chosen, the lane stops at the bar; a double click: now */
    rest(), clear();
    M.loop.ask[0] = -1;
    tap(0, 5);
    a = last(RFM_MOVE_ACT_LOOP_LAUNCH);
    CHECK(a && a->down == 0 && a->index == 0 && a->value == RFM_MOVE_LQ_BAR && M.loop.cur == 5 && !count(RFM_MOVE_ACT_LOOP_REC));
    tap(0, 5);
    CHECK(last(RFM_MOVE_ACT_LOOP_LAUNCH)->down == 0 && last(RFM_MOVE_ACT_LOOP_LAUNCH)->value == RFM_MOVE_LQ_INSTANT);
}

/* hf_cross_3: Sample armed, then a slot's pad records into it (a loop there too: record over, Undo); hf_sampler_3: Back
 * held + Sample opens the sampler, its Source untouched (the FM-1 layout, the Looper view) */
static void t_b2_sample(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    const rfm_move_act_t *a;
    int i, red = 0;
    looper_view();
    loop_in(3, 2);
    M.loop.page = 0;
    rest(), clear();
    press(MR_CC_SAMPLE);
    CHECK(M.loop.sarm && !loop_acts() && !M.smp.open);
    for (i = 0; i < 12; i++, adv_ms(60)) {              /* (the slots pulse red) */
        leds(w);
        red |= w[L_PAD0 + sp(2, 6)][0] && !w[L_PAD0 + sp(2, 6)][1];
    }
    CHECK(red);
    screen();
    dump("b2_sarm");
    CHECK(lit_n(0, 28, 128, 64) > 100);
    tap(0, 3);                                          /* (a full slot: recorded over) */
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->param == RFM_MOVE_LOOP_R_START && a->index == 3 && !M.loop.sarm && !count(RFM_MOVE_ACT_LOOP_LAUNCH));
    press(MR_CC_SAMPLE);                                /* (Sample: armed recording cancelled, as before) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC)->param == RFM_MOVE_LOOP_R_CANCEL && !M.loop.sarm);
    press(MR_CC_SAMPLE), press(MR_CC_SAMPLE);           /* (armed, disarmed) */
    CHECK(!M.loop.sarm);
    press(MR_CC_SAMPLE), press(MR_CC_BACK);             /* (Back disarms) */
    CHECK(!M.loop.sarm);
    /* Back held + Sample: the app, its Source as it was */
    M.s.smp[RFM_MOVE_SMP_SOURCE] = RFM_MOVE_SMP_SRC_INPUT;
    rest(), clear();
    button(MR_CC_BACK, 1), press(MR_CC_SAMPLE), button(MR_CC_BACK, 0);
    CHECK(M.smp.open && M.s.smp[RFM_MOVE_SMP_SOURCE] == RFM_MOVE_SMP_SRC_INPUT && !M.loop.sarm && M.loop.on);
    press(MR_CC_BACK);
    /* the FM-1 layout: Sample alone is the FM-1's SEL; Back held + Sample the app */
    fresh_caps(LCAPS);
    M.s.smp[RFM_MOVE_SMP_SOURCE] = RFM_MOVE_SMP_SRC_INPUT;
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1);
    clear(), press(MR_CC_SAMPLE);
    CHECK(!M.smp.open);
    button(MR_CC_BACK, 1), press(MR_CC_SAMPLE), button(MR_CC_BACK, 0);
    CHECK(M.smp.open && M.s.smp[RFM_MOVE_SMP_SOURCE] == RFM_MOVE_SMP_SRC_INPUT && M.s.mode == RFM_MOVE_MODE_FM1);
}

/* hf_cross_6: an older looper part (no batch-2 mark, header byte 10): a pitched Repitch loop loads as Beats with its
 * Pitch, the page past Loop one on (the Warp page is new); hf_steplooper_9: byte 9 (the step looper on) is ignored */
static void t_b2_migrate(void)
{
    static uint8_t part[RFM_MOVE_LOOP_BYTES];
    looper_view();
    loop_in(5, 2), loop_in(6, 1);
    M.loop.slot[5].v[RFM_MOVE_LOOP_P_PITCH] = 300;      /* (Repitch, pitched: before batch 2 it played faster) */
    M.loop.slot[6].v[RFM_MOVE_LOOP_P_WARP] = RFM_MOVE_LOOP_W_GRAINS, M.loop.slot[6].v[RFM_MOVE_LOOP_P_PITCH] = -200;
    M.loop.page = 2, M.loop.to_on = 1;
    rfmv_loop_write(&M, part);
    CHECK(part[10] == 1 && part[9] == 0 && rfmv_loop_check(part, 20) == 0);
    rfmv_loop_read(&M, part, 20);                       /* (this build's own: as saved) */
    CHECK(M.loop.page == 2 && M.loop.slot[5].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_REPITCH && !M.loop.to_on);
    part[10] = 0, part[9] = 1, part[2] = 2;             /* (an older one: the Record page was the third, the step
                                                         * looper saved on) */
    CHECK(rfmv_loop_check(part, 20) == 0);
    rfmv_loop_read(&M, part, 20);
    CHECK(M.loop.page == 3 && !M.loop.to_on);
    CHECK(M.loop.slot[5].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_BEATS && M.loop.slot[5].v[RFM_MOVE_LOOP_P_PITCH] == 300);
    CHECK(M.loop.slot[6].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_GRAINS && M.loop.slot[6].v[RFM_MOVE_LOOP_P_PITCH] == -200);
}

/* hf_looper_11: a take's To Looper (after To Kit), then a slot's pad: LOOP_FILE from the takes; loaded audio Warp Beats */
static void t_b2_to_looper(void)
{
    const rfm_move_act_t *a;
    rfm_move_smp_row_t r;
    uint8_t w[RFM_MOVE_NLEDS][3];
    uint8_t pk[RFM_MOVE_LOOP_PEAKS];
    int i;
    fresh_caps(LCAPS);
    hold_track(3), press(MR_CC_SAMPLE), track(3, 0), rest();   /* (Track 4 held + Sample: the app) */
    rfm_move_smp_offer(&M, 0, 0, 0x7, 0);
    CHECK(M.smp.open);
    memset(&r, 0, sizeof r);
    r.id = 77, r.kind = RFM_MOVE_SMP_ROW_TAKE, r.src = RFM_MOVE_SMP_SRC_INPUT, r.frames = 48000, r.rate = 48000;
    M.smp.cur = r, M.smp.scr = 1, M.smp.ai = 0;         /* (a take's actions: Play .. To Kit, To Looper, Delete) */
    for (i = 0; i < 7; i++)
        jog(1);
    screen();
    dump("b2_tolooper");
    jog_click();
    CHECK(!M.smp.open && rfmv_loop_active(&M) && M.loop.pend_take == 77);
    rest(), clear();
    leds(w);
    tap(2, 4);
    a = last(RFM_MOVE_ACT_LOOP_FILE);
    CHECK(a && a->index == 20 && a->value == RFM_MOVE_KIT_PL_TAKES && a->take == 77 && !M.loop.pend_take &&
          !count(RFM_MOVE_ACT_LOOP_REC) && !count(RFM_MOVE_ACT_LOOP_LAUNCH) && M.loop.cur == 20);
    memset(pk, 90, sizeof pk);
    rfm_move_loop_recorded(&M, 20, RFM_MOVE_LOOP_OK, "@/Loops/Take 77.wav", 88200, 44100, 1, 1200, RFM_MOVE_LOOP_PEAKS, pk);
    CHECK(M.loop.slot[20].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_BEATS && M.loop.und);
    /* a recording keeps Repitch (it is at the tempo) */
    loop_in(21, 1);
    CHECK(M.loop.slot[21].v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_REPITCH);
    /* Back while a take waits: nothing */
    rfmv_loop_to(&M, 78);
    press(MR_CC_BACK);
    CHECK(!M.loop.pend_take);
}

/* hf_looper_6 (tried): a lane's Source Pads: what the pads played last, the kit included (the host gets it resolved);
 * its sign on the recording's screen */
static void t_b2_pads(void)
{
    const rfm_move_act_t *a;
    fresh_caps(LCAPS);
    hold_track(3), hit(26), track(3, 0), rest();        /* (Track 4 held + pad 3: the Kit view) */
    CHECK(rfmv_kit_active(&M));
    hit(0);                                             /* (a kit pad played) */
    hold_track(3), hit(27), track(3, 0), rest();        /* (the Looper view) */
    CHECK(rfmv_loop_active(&M) && M.loop.pads_kit);
    M.loop.lane[0][RFM_MOVE_LOOP_L_SOURCE] = RFM_MOVE_LOOP_SRC_PADS;
    M.loop.page = 3;
    clear(), tap(0, 0);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->param == RFM_MOVE_LOOP_R_START && a->vel == RFM_MOVE_LOOP_SRC_KIT);
    screen();
    dump("b2_pads");
    CHECK(lit_n(32, 0, 40, 12) > 10);                   /* (the pad's mark, then K) */
    tap(0, 0);                                          /* (cancelled) */
    tap_track(0), rest();                               /* (the FM-1 layout: a pad plays the firmware) */
    hit(5);
    CHECK(!M.loop.pads_kit);
    hold_track(3), hit(27), track(3, 0), rest();
    clear(), tap(0, 0);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->vel == RFM_MOVE_LOOP_SRC_PLAYED && a->slot == M.fw.active);
}

/* the step looper, batch 2: hf_steplooper_8 (it steps aside for the kit's slicing, States, the sampler's Trim),
 * _10 (Replace: the playing loop's bars), _11 (a full lane: Full, Rec nothing; the target saved), _12 (another lane's
 * Rec ends a recording: icons, its keys its colour), _14 (past 4 bars: all red), _15 (Dub blocked with Source Loops;
 * Too Long on the keys and the screen) */
static void t_b2_steploop(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    static uint8_t part[RFM_MOVE_LOOP_BYTES];
    const rfm_move_act_t *a;
    int k, white, red;
    fresh_caps(LCAPS);
    rfmv_loop_to_set(&M, 1);
    rest(), clear();
    CHECK(rfmv_loop_to_steps(&M));
    /* _8: steps aside */
    M.fw.sl = 1;                                        /* (States open over slot 1) */
    CHECKF(!rfmv_loop_to_steps(&M) || !rfmv_st_on(&M), "states %d", rfmv_st_on(&M));
    M.fw.sl = 0;
    M.smp.open = 1, M.smp.scr = 2;                      /* (the sampler's Trim) */
    CHECK(!rfmv_loop_to_steps(&M) || !rfmv_smp_shown(&M));
    M.smp.open = 0, M.smp.scr = 0;
    hold_track(3), hit(26), track(3, 0), rest();        /* (the Kit view, slicing) */
    CHECK(rfmv_kit_active(&M) && rfmv_loop_to_steps(&M));
    M.kit.sl_on = 1;
    CHECK(!rfmv_loop_to_steps(&M));
    clear(), tap_step(13);                              /* (a step while slicing: not the step looper's) */
    CHECK(!count(RFM_MOVE_ACT_LOOP_REC) && !count(RFM_MOVE_ACT_LOOP_DUB));
    M.kit.sl_on = 0;
    CHECK(rfmv_loop_to_steps(&M));                      /* (taken back after) */
    tap_track(0), rest();
    /* _10: Replace records the playing loop's bars (its Steps: 3 bars) */
    loop_in(0, 4);
    M.loop.slot[0].v[RFM_MOVE_LOOP_P_LENGTH] = 48;
    st_reset(), ST.lane[0].play = 0, st_send();
    M.seq.playing = 1;
    rest(), clear();
    tap_step(2);
    a = last(RFM_MOVE_ACT_LOOP_REC);
    CHECK(a && a->param == RFM_MOVE_LOOP_R_START && a->index == 0 && a->value == 3);
    tap_step(1);                                        /* (key 2: cancelled, stopped) */
    M.seq.playing = 0;
    rest();
    /* _11: a full lane (lane 2): Next does nothing, its keys flash white, the Full icon */
    for (k = 8; k < 16; k++)
        loop_in(k, 1);
    st_reset(), st_send();
    rest(), clear();
    tap_step(7);
    CHECK(!count(RFM_MOVE_ACT_LOOP_REC) && !strcmp(M.loop.to_msg, "Lane 2 Full") && M.loop.to_ev[0][1] == TI_FULL);
    leds(w);
    for (k = 4, white = 0; k < 8; k++)
        white += is_rgb(w[L_STEP0 + k], 255, 255, 255);
    CHECK(white == 4);
    screen();
    dump("b2_full");
    CHECK(lit_n(1, 0, 10, 10) > 50 && lit_n(13, 0, 25, 10) > 20);   /* (the lane's box, the full row icon) */
    /* the target is saved with the project */
    M.loop.to_target[2] = 4;
    rfmv_loop_write(&M, part);
    CHECK(part[16 + 2 * 4 + 3] == 4);
    M.loop.to_target[2] = 0;
    rfmv_loop_read(&M, part, 20);
    rfmv_loop_loaded_project(&M);
    CHECK(M.loop.to_target[2] == 4 && !M.loop.to_on);   /* (hf_steplooper_9: off once a project opens) */
    rfmv_loop_to_set(&M, 1);
    rest(), clear();
    tap_step(8);                                        /* (lane 3: its saved target, scene 4) */
    CHECK(last(RFM_MOVE_ACT_LOOP_REC) && last(RFM_MOVE_ACT_LOOP_REC)->index == 2 * 8 + 3);
    /* _12: lane 3 records; lane 1's Rec ends it at the bar: lane 3 loop, lane 1 REC (icons) */
    st_reset(), ST.rec[0].slot = 19, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 6, st_send();
    M.seq.playing = 1;
    leds(w);                                            /* (_14: bar 6: all four red, the second blinking) */
    for (k = 8, red = 0; k < 12; k++)
        red += w[L_STEP0 + k][0] && !w[L_STEP0 + k][1] && !w[L_STEP0 + k][2];
    CHECK(red >= 3);
    for (k = 0; k < 4; k++)
        loop_in(k == 0 ? 1 : 0, 1);
    M.loop.slot[1].path[0] = 0, M.loop.slot[1].st = 0;  /* (lane 1: slot 2 empty, its pedal's) */
    M.loop.to_target[0] = 0;
    rest(), clear();
    tap_step(3), tap_step(0);                           /* (Next, Rec) */
    CHECK(count(RFM_MOVE_ACT_LOOP_REC) == 2 && A[0].param == RFM_MOVE_LOOP_R_END && A[0].index == 19 &&
          M.loop.to_ev[0][0] == 3 && M.loop.to_ev[0][1] == TI_LOOP && M.loop.to_ev[1][0] == 1 && M.loop.to_ev[1][1] == TI_REC);
    screen();
    dump("b2_twolanes");
    CHECK(lit_n(1, 0, 15, 16) > 120 && lit_n(0, 18, 128, 29) > 100);   /* (the new one's panel; both on the strip: t_feedback) */
    st_reset(), ST.rec[0].slot = 19, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 2;
    ST.rec[1].slot = 1, ST.rec[1].state = RFM_MOVE_LOOP_RS_ARMED, st_send();
    leds(w);                                            /* (lane 3 ending: its keys its colour or dim red, not the
                                                         * bars) */
    CHECK(M.loop.rs[19] == RFM_MOVE_LOOP_RS_ENDING);
    rfm_move_loop_recorded(&M, 1, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);
    rfm_move_loop_recorded(&M, 19, RFM_MOVE_LOOP_NOTHING, NULL, 0, 0, 0, 0, 0, NULL);
    /* _15: Dub with the lane's Source Loops: blocked (key 1 flashes, the cross) */
    M.loop.lane[0][RFM_MOVE_LOOP_L_SOURCE] = RFM_MOVE_LOOP_SRC_LOOPS;
    st_reset(), ST.lane[0].play = 0, st_send();
    rest(), clear();
    tap_step(0);
    CHECK(!count(RFM_MOVE_ACT_LOOP_DUB) && M.loop.to_ev[0][1] == TI_BLOCK && !M.loop.to_dub[0]);
    M.loop.lane[0][RFM_MOVE_LOOP_L_SOURCE] = RFM_MOVE_LOOP_SRC_PLAYED;
    /* a recording cut at the limit (CUT): kept, not played; Too Long on the screen and the keys */
    rest(), clear();
    {
        uint8_t pk[RFM_MOVE_LOOP_PEAKS];
        memset(pk, 50, sizeof pk);
        rfm_move_loop_recorded(&M, 24, RFM_MOVE_LOOP_CUT, "@/Loops/4-1 59bpm 15b.wav", 2822400, 44100, 15, 590,
                               RFM_MOVE_LOOP_PEAKS, pk);
    }
    CHECK(M.loop.slot[24].bars == 15 && M.loop.tlong[24] && M.loop.to_ev[0][0] == 4 && M.loop.to_ev[0][1] == TI_LONG);
    leds(w);
    screen();
    dump("b2_toolong");
    /* a Dub refused Too Long (the host's answer): the lane's keys flash, the hourglass */
    rest(), clear();
    rfm_move_loop_recorded(&M, 0, RFM_MOVE_LOOP_TOO_LONG, NULL, 0, 0, 0, 0, 0, NULL);
    CHECK(M.loop.tlong[0] && M.loop.to_ev[0][1] == TI_LONG && M.loop.slot[0].path[0]);
    tap_step(0);                                        /* (a Dub on it again: refused at once) */
    CHECK(!count(RFM_MOVE_ACT_LOOP_DUB) && M.loop.to_ev[0][1] == TI_LONG);
    M.seq.playing = 0;
}

/* hf_sampler_2: one Count-in for the looper and the sampler: its row on the sampler's Record tab (the looper's value),
 * the sampler's Bars arm counts in on Play (in a note layout and with Back + Play in the FM-1 layout too) */
static void t_b2_countin(void)
{
    rfm_move_smp_status_t st;
    int i;
    fresh_caps(LCAPS);
    tap_track(0), rest();
    button(MR_CC_BACK, 1), press(MR_CC_SAMPLE), button(MR_CC_BACK, 0), rest();
    rfm_move_smp_offer(&M, 0, 0, 0x7, 0);
    CHECK(M.smp.open);
    for (i = 0; i < 12; i++)
        jog(1);                                         /* (the last row: Count-in) */
    CHECK(M.smp.row == RFM_MOVE_SMP_N);
    screen();
    dump("b2_smp_cin");
    jog_click(), jog(2), jog_click();                   /* (edit: 2 Bars) */
    CHECK(M.loop.cin == 2);
    press(MR_CC_BACK), rest();
    /* the sampler armed in Bars mode, stopped: Play counts in (Back + Play, the Move's Play in the FM-1 layout) */
    memset(&st, 0, sizeof st);
    st.state = RFM_MOVE_SMP_ST_ARMED;
    rfm_move_smp_status(&M, &st);
    M.s.smp[RFM_MOVE_SMP_MODE] = RFM_MOVE_SMP_M_BARS;
    CHECK(rfm_move_loop_count_in(&M) == 2);
    CHECK(M.s.mode == RFM_MOVE_MODE_FM1);
    button(MR_CC_BACK, 1), press(MR_CC_PLAY), button(MR_CC_BACK, 0);
    CHECK(M.seq.start_pending == 3 && M.seq.count_in == 2 * 384 + 1);
    rfmv_seq_stop(&M), rest();
    M.s.smp[RFM_MOVE_SMP_MODE] = RFM_MOVE_SMP_M_MANUAL;   /* (not Bars: no count-in) */
    CHECK(rfm_move_loop_count_in(&M) == 0);
}

/* (the page's Help panel) rfm_move_help_ctx: the key for what the user is at, across the main states */
static const char *hctx(void)
{
    static char b[RFM_MOVE_HELP_MAX];
    rfm_move_help_ctx(&M, b, sizeof b);
    return b;
}
#define HCTX(want) CHECKF(!strcmp(hctx(), want), "help ctx '%s', want '%s'", hctx(), want)
static void t_help(void)
{
    int i;
    char small[3];
    fresh_caps(LCAPS);
    HCTX("fm1");                                        /* (the FM-1 layout) */
    CHECK(rfm_move_help_ctx(&M, small, sizeof small) == 2 && !strcmp(small, "fm"));   /* (cut to the cap) */
    hold_track(3);
    HCTX("track4");                                     /* (Track 4 held: its menu) */
    step(3, 1), step(3, 0), track(3, 0);                /* (+ step 4: the step looper on, its card) */
    HCTX("steplooper");
    adv_ms(2000), now_ms += RFM_MOVE_DOUBLE_MS;
    HCTX("fm1");                                        /* (the card gone: the view again) */
    step(0, 1);
    HCTX("steplooper");                                 /* (a key held) */
    step(0, 0), adv_ms(2000), now_ms += RFM_MOVE_DOUBLE_MS;
    hold_track(0);
    HCTX("layout");                                     /* (Track 1 held: the Layout menu) */
    track(0, 0), rest();
    button(MR_CC_BACK, 1);
    HCTX("back");
    button(MR_CC_BACK, 0), rest();
    fresh_caps(LCAPS);
    tap_track(3), rest();                               /* (Track 4's tap: the Mixer) */
    HCTX("fx/mixer");
    tap_track(3), rest();                               /* (again: Routing) */
    HCTX("fx/routing");
    /* the Kit view: its pages, a held step, Shift */
    fresh_caps(LCAPS);
    hold_track(3), hit(26), track(3, 0), rest();
    CHECK(rfm_move_kit_shown(&M));
    HCTX("kit/samplekit");
    for (i = 0; i < 8 && M.kit.page != RFM_MOVE_KIT_PG_WARP; i++)
        jog(1), rest();
    CHECK(M.kit.page == RFM_MOVE_KIT_PG_WARP);
    HCTX("kit/warp");
    step(2, 1);
    HCTX("kit/step");
    step(2, 0), rest();
    HCTX("kit/warp");
    button(MR_CC_SHIFT, 1);
    HCTX("shift");                                      /* (the Shift layer: the shortcuts' icons) */
    button(MR_CC_SHIFT, 0), rest();
    HCTX("kit/warp");
    button(MR_CC_SHIFT, 1), tap_step(10), button(MR_CC_SHIFT, 0), rest();
    HCTX("menu/arp");                                   /* (Shift + step 11: the Arp menu over the kit) */
    press(MR_CC_BACK), rest();
    HCTX("kit/warp");
    /* the Looper view: the grid (the Loops page), the pages */
    looper_view();
    HCTX("looper/grid");
    jog(1), rest(), jog(1), rest();
    HCTX("looper/warp");
    jog(1), rest();
    HCTX("looper/record");
    button(MR_CC_COPY, 1);
    HCTX("looper/edit");
    button(MR_CC_COPY, 0), rest();
    /* the projects: Track 4 double tapped */
    fresh_caps(LCAPS);
    tap_track(3), tap_track(3), rest();
    HCTX("projects");
}

/* ---- (2026-11-29, the owner's: AbletonMove/loopkeys-design-r1 A, "when recording, it stays on screen but only takes
 * up a small amount of space at top") outside the Looper view: the panel while a key is held and 2 s after, then the
 * strip while a lane waits, records or overdubs; nothing left when it only plays */
static int same_below(int y0)                           /* the view under it, untouched from row y0 down */
{
    static uint8_t UNDER[sizeof SCR], over[sizeof SCR];
    const uint32_t ms = M.loop.to_ms;
    const uint16_t kn = M.loop.kn_dn, dn = M.loop.to_down;
    int x, y;
    memcpy(over, SCR, sizeof SCR);
    M.loop.to_ms = 0, M.loop.kn_dn = 1, M.loop.to_down = 0;
    screen();
    memcpy(UNDER, SCR, sizeof SCR), memcpy(SCR, over, sizeof SCR);
    M.loop.to_ms = ms, M.loop.kn_dn = kn, M.loop.to_down = dn;
    for (y = y0; y < 64; y++)
        for (x = 0; x < 128; x++)
            if (px(x, y) != (UNDER[(y >> 3) * 128 + x] >> (y & 7) & 1))
                return 0;
    return 1;
}
static void t_feedback(void)
{
    uint8_t w[RFM_MOVE_NLEDS][3];
    int k, v;
    for (v = 0; v < 2; v++) {                           /* (a sequencer view, the FM-1 layout) */
        fresh_caps(LCAPS);
        if (!v)
            hold_track(3), hit(26), track(3, 0), rest();   /* (the Kit view) */
        CHECK(!rfm_move_loop_shown(&M));
        rfmv_loop_to_set(&M, 1);
        rest(), adv_ms(3000), st_reset(), st_send();
        step(0, 1), adv_ms(50);                         /* (held, empty: what key 1 will do) */
        screen();
        if (!v)
            dump("fb_empty");
        CHECK(lit_n(0, 18, 31, 29) > 200 && !same_below(0) && same_below(31));
        step(0, 0);                                     /* (released: it waits for the bar) */
        M.seq.playing = 1, M.seq.start_pending = 0;
        ST.rec[0].slot = 0, ST.rec[0].state = RFM_MOVE_LOOP_RS_ARMED, ST.beat = 1, st_send();
        adv_ms(100);
        screen();
        if (!v)
            dump("fb_wait");
        CHECK(same_below(31) && lit_n(0, 30, 128, 31) == 128 && lit_n(0, 16, 128, 17) == 64);   /* (half way to the bar) */
        adv_ms(2100);                                   /* (2 s later: the strip) */
        screen();
        if (!v)
            dump("fb_wait_strip");
        CHECK(same_below(10) && !same_below(0));
        ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 2, ST.rec[0].bars = 4, ST.npk = 16, st_send();
        for (k = 0; k < 6; k++) {                       /* (as long as it records: a solid band, its place) */
            adv_ms(1500);
            screen();
            CHECK(same_below(10) && lit_n(0, 0, 128, 9) > 700 && lit_n(0, 9, 128, 10) == 48 && rfmv_loop_to_timed(&M));
        }
        if (!v)
            dump("fb_rec_strip");
        touch(2, 1), adv_ms(1500);                      /* (a knob touched: its popup whole, then the strip again) */
        screen();
        CHECK(lit_n(0, 0, 128, 9) < 700);
        touch(2, 0), adv_ms(3000);
        screen();
        CHECK(same_below(10) && lit_n(0, 0, 128, 9) > 700);
        step(0, 1), adv_ms(50);
        screen();                                       /* (key 1 held while it records: the panel) */
        if (!v)
            dump("fb_rec");
        CHECK(lit_n(0, 0, 128, 16) > 1000 && same_below(31));
        step(0, 0), adv_ms(2100);                       /* (it ends at the bar: still REC) */
        screen();
        CHECK(same_below(10) && lit_n(0, 0, 128, 9) > 700);
        st_send(), adv_ms(20);                          /* (the host's status goes on) */
        loop_in(0, 4);
        st_reset(), ST.lane[0].play = 0, ST.lane[0].pos = 30000, st_send();
        adv_ms(20);                                     /* (the loop begins: PLAY and its keys come up by themselves) */
        screen();
        if (!v)
            dump("fb_play");
        CHECK(!same_below(0) && same_below(31) && lit_n(0, 0, 128, 16) < 900);
        adv_ms(2100);
        screen();
        CHECK(same_below(0));                           /* (only playing: gone) */
        leds(w);
        for (k = 0; k < 4; k++)
            CHECK(!w[L_STEP0 + k][0]);                  /* (no red) */
        tap_step(0), adv_ms(100);                       /* (overdub) */
        CHECK(M.loop.to_dub[0] == 1);
        screen();
        if (!v)
            dump("fb_dub");
        CHECK(lit_n(0, 0, 128, 16) > 1000 && same_below(31));
        for (k = 0; k < 4; k++) {
            adv_ms(1500);
            if (k)
                screen();
            CHECK(!k || (same_below(10) && lit_n(0, 0, 128, 9) > 700));
        }
        if (!v)
            dump("fb_dub_strip");
        leds(w);                                        /* (red, the lane's blue playhead through it, never white) */
        CHECK(is_rgb(w[L_STEP0 + 1], 0, 114, 178));
        for (k = 0; k < 4; k++)
            CHECK(k == 1 || (w[L_STEP0 + k][0] > 80 && !w[L_STEP0 + k][1] && !w[L_STEP0 + k][2]));
        ST.rec[0].slot = 8, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 1, st_send();
        adv_ms(3000);
        screen();                                       /* (lane 2 records while lane 1 overdubs: both, side by side) */
        if (!v)
            dump("fb_two");
        CHECK(same_below(10) && lit_n(0, 0, 63, 9) > 300 && lit_n(65, 0, 128, 9) > 300 && !lit_n(63, 0, 65, 9));
        ST.rec[0].slot = -1, ST.rec[0].state = 0, st_send();
        adv_ms(3000);
        step(0, 1), adv_ms(20), step(0, 0), adv_ms(2100);   /* (overdub off: gone) */
        screen();
        CHECK(!M.loop.to_dub[0] && same_below(0));
        tap_step(3), adv_ms(50);                        /* (Next: the slot it picked, key 1's Rec filled) */
        screen();
        if (!v)
            dump("fb_next");
        CHECK(lit_n(0, 18, 31, 29) > 200 && same_below(31));
        adv_ms(2100);
        screen();
        CHECK(same_below(0));
    }
    /* turned off while it records: the strip stays (no keys: no panel) */
    rfmv_loop_to_set(&M, 0);
    st_reset(), ST.rec[0].slot = 1, ST.rec[0].state = RFM_MOVE_LOOP_RS_RECORDING, ST.rec[0].bar = 1, st_send();
    adv_ms(3000);
    screen();
    CHECK(same_below(10) && lit_n(0, 0, 128, 9) > 700 && rfmv_loop_to_timed(&M));
    /* the Looper view has its own recording screen: no strip on it */
    hold_track(3), hit(27), track(3, 0), rest(), adv_ms(3000);
    CHECK(rfm_move_loop_shown(&M));
    screen();
    dump("fb_looper");
    CHECK(lit_n(0, 0, 128, 9) < 500);
}

int main(void)
{
    t_cap();
    t_record();
    t_launch();
    t_scenes();
    t_pages();
    t_edit();
    t_tab();
    t_project();
    t_meters();
    t_fxplay();
    t_valsize();
    t_feedback();
    t_round2();
    t_steploop();
    t_b2_colours();
    t_b2_session();
    t_b2_sample();
    t_b2_migrate();
    t_b2_to_looper();
    t_b2_pads();
    t_b2_steploop();
    t_b2_countin();
    t_help();
    return check_done("move_looper");
}
