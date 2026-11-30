/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 RemoteFM1 contributors */
/* rfm_move's sequencer (Track 4): the data model, steps and polyphony, lengths and pages, playback on the internal
 * clock (exact frames), the external MIDI clock, quantized launches, scenes, mutes and every path that must let go
 * of sounding notes, recording, Capture, copy / cut / paste, undo / redo, CC locks, scale and root on the Move, the
 * project grid and its actions, the project blob (round trip, and a fuzzed loader), the autosave and three golden
 * screens. Input goes in as the Move's raw USB-MIDI packets through mr_decode, as in test_move.c. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "padlock.h"
#include "proj15.h"
#include "move_int.h"
#include "moveremote/client.h"
#include "rfm1cs/move.h"

/* ---- the actions, with absolute frames; the notes sounding; the host's project store */
typedef struct { rfm_move_act_t a; uint64_t at; } act_t;
static act_t acts[8192];
static int nact;
static uint64_t base;                                   /* the absolute frame of the current advance call */
static int sounding[16][128];
static uint8_t store[RFM_MOVE_PROJECTS][RFM_MOVE_PROJECT_MAX];
static uint32_t store_n[RFM_MOVE_PROJECTS];
static int answer_sync, nsave, nload, ndel, last_slot, ncut, npaste, ncolor;
static uint8_t pbuf[RFM_MOVE_PROJECT_MAX];
static uint32_t pbuf_n;
static rfm_move_t *answer_m;

static char said[4096];                                 /* (the words said, "|" after each; reset by hand) */
static void on_act(void *ctx, const rfm_move_act_t *a)
{
    (void)ctx;
    if (a->kind == RFM_MOVE_ACT_SAY && a->data)
        snprintf(said + strlen(said), sizeof said - strlen(said), "%s|", (const char *)a->data);
    if (nact < 8192)
        acts[nact].a = *a, acts[nact].at = base + a->frame, nact++;
    if (a->kind == RFM_MOVE_ACT_MIDI && a->n == 3) {
        const int st = a->bytes[0] & 0xF0, ch = a->bytes[0] & 15, n = a->bytes[1];
        if (st == 0x90 && a->bytes[2])
            sounding[ch][n]++;
        else if (st == 0x80 || st == 0x90)
            sounding[ch][n]--;
    }
    if (a->kind == RFM_MOVE_ACT_PROJECT_SAVE) {
        nsave++, last_slot = a->index;
        if (a->index < RFM_MOVE_PROJECTS && a->len <= RFM_MOVE_PROJECT_MAX && a->data) {
            memcpy(store[a->index], a->data, a->len);
            store_n[a->index] = a->len;
        }
    }
    if (a->kind == RFM_MOVE_ACT_PROJECT_LOAD) {
        nload++, last_slot = a->index;
        if (answer_sync && answer_m)
            rfm_move_project_load(answer_m, a->index, store[a->index], store_n[a->index]);
    }
    if (a->kind == RFM_MOVE_ACT_PROJECT_DELETE)
        ndel++, last_slot = a->index, store_n[a->index] = 0;
    if (a->kind == RFM_MOVE_ACT_PROJECT_CUT || a->kind == RFM_MOVE_ACT_PROJECT_COPY) {   /* the host's buffer */
        memcpy(pbuf, store[a->index], store_n[a->index]), pbuf_n = store_n[a->index];
        if (a->kind == RFM_MOVE_ACT_PROJECT_CUT)
            store_n[a->index] = 0, ncut++;
    }
    if (a->kind == RFM_MOVE_ACT_PROJECT_PASTE)
        memcpy(store[a->index], pbuf, pbuf_n), store_n[a->index] = pbuf_n, npaste++;
    if (a->kind == RFM_MOVE_ACT_PROJECT_COLOR && store_n[a->index]) {   /* byte 18, the check again */
        uint32_t h = 2166136261u, k;
        store[a->index][18] = (uint8_t)a->value;
        for (k = 0; k < store_n[a->index] - 4; k++)
            h = (h ^ store[a->index][k]) * 16777619u;
        for (k = 0; k < 4; k++)
            store[a->index][store_n[a->index] - 4 + k] = (uint8_t)(h >> (8 * k));
        ncolor++;
    }
}
static void clear(void) { nact = 0; }
static int stuck(void)
{
    int c, n, s = 0;
    for (c = 0; c < 16; c++)
        for (n = 0; n < 128; n++)
            s += sounding[c][n] != 0;
    return s;
}
static void reset_sounding(void) { memset(sounding, 0, sizeof sounding); }

static uint32_t now_ms;
static void raw(rfm_move_t *m, uint8_t st, uint8_t d1, uint8_t d2)
{
    const uint8_t pkt[4] = { (uint8_t)(st >> 4), st, d1, d2 };
    mr_event_t ev;
    mr_decode(pkt, 0, &ev);
    rfm_move_input(m, &ev, now_ms += 5);
}
static void pad(rfm_move_t *m, int p, int vel) { raw(m, vel ? 0x90 : 0x80, (uint8_t)(MR_NOTE_PAD0 + p), (uint8_t)vel); }
static void step(rfm_move_t *m, int s, int down) { raw(m, down ? 0x90 : 0x80, (uint8_t)(MR_NOTE_STEP0 + s), down ? 127 : 0); }
static void tap_step(rfm_move_t *m, int s) { step(m, s, 1), step(m, s, 0); }
static void button(rfm_move_t *m, int cc, int down) { raw(m, 0xB0, (uint8_t)cc, down ? 127 : 0); }
static void write_pbm(const char *path, const uint8_t *packed);
static void rest(rfm_move_t *m);
static void dblgap(rfm_move_t *m);
static int px_at(const uint8_t *packed, int x, int y);
static int lit_in(const uint8_t *out, int x0, int y0, int x1, int y1)
{
    int x, y, n = 0;
    for (y = y0; y < y1; y++)
        for (x = x0; x < x1; x++)
            n += out[(y >> 3) * 128 + x] >> (y & 7) & 1;
    return n;
}
static int lit(const uint8_t *packed)                   /* the pixels on */
{
    int i, n = 0;
    for (i = 0; i < 1024; i++)
        n += __builtin_popcount(packed[i]);
    return n;
}
static void press(rfm_move_t *m, int cc) { button(m, cc, 1), button(m, cc, 0); }
static void knob(rfm_move_t *m, int k, int d) { raw(m, 0xB0, (uint8_t)(MR_CC_KNOB1 + k), (uint8_t)(d & 127)); }
static void jog(rfm_move_t *m, int d) { raw(m, 0xB0, MR_CC_JOG, (uint8_t)(d & 127)); }
static void jog_click(rfm_move_t *m) { raw(m, 0xB0, MR_CC_JOG_CLICK, 127), raw(m, 0xB0, MR_CC_JOG_CLICK, 0); }
static void track(rfm_move_t *m, int t, int down) { button(m, MR_CC_TRACK1 - t, down); }

#define OFF_TEST_NOTE0 602                              /* the first note in a blob */
#define RATE 48000u
#define FPT 250u                                        /* frames a tick at 120 BPM, 48 kHz */
#define FPS (FPT * 24u)                                 /* a step: 6000 */
static void adv(rfm_move_t *m, uint32_t frames)        /* in blocks of 128, as an audio callback */
{
    while (frames) {
        const uint32_t n = frames < 128 ? frames : 128;
        rfm_move_seq_advance(m, n, RATE);
        base += n, frames -= n;
    }
}
static void clock_in(rfm_move_t *m, uint8_t b)
{
    const uint8_t msg[1] = { b };
    rfm_move_seq_midi_in(m, msg, 1);
}

static int find_midi(int st, int d1, int d2, uint64_t *at)   /* the first such action */
{
    int i;
    for (i = 0; i < nact; i++)
        if (acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.bytes[0] == st && acts[i].a.bytes[1] == d1 &&
            (d2 < 0 || acts[i].a.bytes[2] == d2)) {
            if (at)
                *at = acts[i].at;
            return 1;
        }
    return 0;
}
static int count_midi(int st, int d1)
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        n += acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.bytes[0] == st && (d1 < 0 || acts[i].a.bytes[1] == d1);
    return n;
}

static rfm_move_t M, M2;                                /* (150 KB each: not on the stack) */

/* a fresh core in Sequencer mode, track view, the clock at frame 0 */
static void fresh(rfm_move_t *m)
{
    rfm_move_init(m, NULL, on_act, NULL);
    rfm_move_set_slot_layout(m, 0, RFM_MOVE_LAY_SCALE);   /* (0.9.0: slot 0's note layout IS the sequencer, track 1) */
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->seq.trig && !m->seq.view && m->seq.sel_track == 0);
    m->seq.trig = 0;                                    /* (these tests start on the CC page: bank 1) */
    m->pop = POP_NONE;
    base = 0;
    clear();
    reset_sounding();
    nsave = nload = ndel = 0;
}
static int clip_of(const rfm_move_t *m) { return SEQ_CLIP(m->seq.sel_track, m->seq.tr[m->seq.sel_track].sel); }
static int nnotes_clip(const rfm_move_t *m, int clip)
{
    int lo, hi = rfmv_seq_clip_range(m, clip, &lo);
    return hi - lo;
}


/* ================================================================ the data model, steps === */
static void test_model(void)
{
    rfm_move_t *m = &M;
    int lo, hi, i, mst;
    fresh(m);
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->seq.view == 0 && m->seq.sel_track == 0);
    for (i = 0; i < 16; i++)
        CHECK(m->seq.tr[i].ch == i && m->seq.tr[i].active == 0 && m->seq.tr[i].sel == 0);
    CHECK(SEQ_CLIP(3, 5) == 3 * 16 + 5 && m->seq.len[SEQ_CLIP(15, 15)] == 16);
    /* nothing played yet: an empty step gets the root (C3); no start (only Play starts the transport, the owner's);
     * a tap on a step with notes clears it (Move) */
    tap_step(m, 2);
    CHECK(m->seq.nnotes == 1 && rfmv_seq_find(m, 0, 2, 48) >= 0 && !m->seq.start_pending && !m->seq.playing);
    rfm_move_seq_play(m, 0);
    tap_step(m, 2);
    CHECK(m->seq.nnotes == 0 && !m->seq.start_pending);
    /* Move's pad, then step: a pad played (E3, pad 2 in C major) is what empty steps get */
    pad(m, 2, 90), pad(m, 2, 0);
    CHECK(m->seq.nlast == 1 && m->seq.last_note[0] == 52 && m->seq.last_vel[0] == 90);
    tap_step(m, 0);
    CHECK(!m->seq.start_pending);
    tap_step(m, 4), tap_step(m, 15);
    CHECK(m->seq.nnotes == 3 && rfmv_seq_find(m, 0, 0, 52) >= 0 && rfmv_seq_find(m, 0, 15, 52) >= 0);
    CHECK(m->seq.notes[0].vel == 90 && m->seq.notes[0].len == 24 && m->seq.notes[0].micro == 0);
    CHECK(!m->seq.start_pending);                       /* (the clip had notes: no start) */
    tap_step(m, 4);                                     /* notes: cleared */
    CHECK(m->seq.nnotes == 2 && rfmv_seq_find(m, 0, 4, 52) < 0);
    /* a chord held (C3 100, G3 70), then a step: exactly those notes (step 1's E3 replaced) */
    pad(m, 0, 100), pad(m, 4, 70);
    tap_step(m, 0);
    pad(m, 0, 0), pad(m, 4, 0);
    hi = rfmv_seq_range(m, 0, 0, &lo);
    CHECK(hi - lo == 2 && m->seq.notes[lo].note == 48 && m->seq.notes[lo].vel == 100 &&
          m->seq.notes[lo + 1].note == 55 && m->seq.notes[lo + 1].vel == 70);
    /* no pad held: an empty step gets the last step's notes, with their velocities */
    tap_step(m, 6);
    hi = rfmv_seq_range(m, 0, 6, &lo);
    CHECK(hi - lo == 2 && m->seq.notes[lo].note == 48 && m->seq.notes[lo + 1].vel == 70);
    tap_step(m, 6);
    CHECK(rfmv_seq_range(m, 0, 6, &lo) == lo);
    /* a chord held over two steps: both get it */
    pad(m, 1, 80), pad(m, 3, 81);                       /* D3 F3 */
    tap_step(m, 12), tap_step(m, 13);
    pad(m, 1, 0), pad(m, 3, 0);
    CHECK(rfmv_seq_find(m, 0, 12, 50) >= 0 && rfmv_seq_find(m, 0, 12, 53) >= 0 && rfmv_seq_find(m, 0, 13, 53) >= 0);
    CHECK(m->seq.nlast == 2 && m->seq.last_note[0] == 50 && m->seq.last_note[1] == 53);
    rfmv_seq_step_clear(m, 0, 12), rfmv_seq_step_clear(m, 0, 13);
    pad(m, 0, 100), pad(m, 0, 0);
    pad(m, 4, 70), pad(m, 4, 0);                        /* (one after the other: the last one, G3) */
    CHECK(m->seq.nlast == 1 && m->seq.last_note[0] == 55);
    /* hold an empty step: nothing goes in until pads are pressed (the owner: not the last notes); pads in and
     * out of it (not recorded, still sounding) */
    step(m, 8, 1);
    CHECK(rfmv_seq_range(m, 0, 8, &lo) == lo);
    pad(m, 0, 100), pad(m, 0, 0);                       /* C3 in */
    pad(m, 2, 100), pad(m, 2, 0);                       /* E3 in */
    pad(m, 4, 100), pad(m, 4, 0);                       /* G3 in */
    pad(m, 4, 100), pad(m, 4, 0);                       /* .. and out */
    step(m, 8, 0);
    hi = rfmv_seq_range(m, 0, 8, &lo);
    CHECK(hi - lo == 2 && m->seq.notes[lo].note == 48 && m->seq.notes[lo + 1].note == 52);
    CHECK(m->seq.nlast == 2 && m->seq.last_note[0] == 48 && m->seq.last_note[1] == 52);   /* (the edited step's) */
    /* up to RFM_MOVE_SEQ_POLY notes a step */
    for (i = 0; i < 12; i++)
        rfmv_seq_note_put(m, 0, 10, 60 + i, 100, 24, 0);
    hi = rfmv_seq_range(m, 0, 10, &lo);
    CHECK(hi - lo == RFM_MOVE_SEQ_POLY);
    /* hold a step + a later step: the notes' length reaches it */
    step(m, 8, 1), step(m, 11, 1), step(m, 11, 0), step(m, 8, 0);
    hi = rfmv_seq_range(m, 0, 8, &lo);
    CHECK(m->seq.notes[lo].len == 4 * 24 && m->seq.notes[lo + 1].len == 4 * 24);
    CHECK(rfmv_seq_find(m, 0, 11, 55) < 0);              /* (the second step added nothing) */
    /* hold + jog: the length by 2 ticks (Move: 10 % of a step); Shift + jog: whole steps */
    step(m, 8, 1), jog(m, -2);
    hi = rfmv_seq_range(m, 0, 8, &lo);
    CHECK(m->seq.notes[lo].len == 4 * 24 - 4);
    button(m, MR_CC_SHIFT, 1), jog(m, -1), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.notes[lo].len == 2 * 24);
    step(m, 8, 0);
    CHECK(rfmv_seq_find(m, 0, 8, 48) >= 0);             /* (edited while held: not cleared on release) */
    /* hold a step (Move): the volume knob = velocity, Left / Right = nudge (Shift: a tick), Up / Down = transpose
     * (Shift: an octave); none of them leaves the step's notes cleared on release */
    rfmv_seq_note_put(m, 0, 5, 60, 100, 24, 0), rfmv_seq_note_put(m, 0, 5, 64, 50, 24, 0);
    clear();
    mst = m->master;
    step(m, 5, 1);
    knob(m, 8, 5);
    hi = rfmv_seq_range(m, 0, 5, &lo);
    CHECK(m->seq.notes[lo].vel == 105 && m->seq.notes[lo + 1].vel == 55 && m->master == mst);   /* (not MASTER) */
    knob(m, 8, 40);
    CHECK(m->seq.notes[lo].vel == 127);
    press(m, MR_CC_RIGHT);
    CHECK(m->seq.notes[lo].micro == 2 && m->seq.page == 0);
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_LEFT), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.notes[lo].micro == 1);
    for (i = 0; i < 10; i++)
        press(m, MR_CC_RIGHT);
    CHECK(m->seq.notes[lo].micro == 11);                /* (at most +11: the step's own) */
    press(m, MR_CC_UP);
    CHECK(rfmv_seq_find(m, 0, 5, 61) >= 0 && rfmv_seq_find(m, 0, 5, 65) >= 0 && rfmv_seq_find(m, 0, 5, 60) < 0);
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_DOWN), button(m, MR_CC_SHIFT, 0);
    CHECK(rfmv_seq_find(m, 0, 5, 49) >= 0 && rfmv_seq_find(m, 0, 5, 53) >= 0 && m->s.octave == 0);
    CHECK(m->seq.notes[rfmv_seq_find(m, 0, 5, 49)].micro == 11 && m->seq.notes[rfmv_seq_find(m, 0, 5, 53)].vel == 95);
    step(m, 5, 0);
    CHECK(rfmv_seq_range(m, 0, 5, &lo) - lo == 2);
    rfmv_seq_step_clear(m, 0, 5);
    knob(m, 8, -2);
    CHECK(m->master == mst - 32);                         /* (no step held: MASTER again) */
    /* loops and pages (the owner's Loop): Loop + steps 1 and 4 held = pages 1..4; Left / Right page; Shift + Loop
     * doubles */
    button(m, MR_CC_LOOP, 1), step(m, 0, 1), step(m, 3, 1), step(m, 3, 0), step(m, 0, 0), button(m, MR_CC_LOOP, 0);
    CHECK(m->seq.len[0] == 64 && m->seq.lstart[0] == 0 && m->seq.page == 0);
    press(m, MR_CC_RIGHT), press(m, MR_CC_RIGHT);
    CHECK(m->seq.page == 2);
    pad(m, 0, 100), pad(m, 0, 0);
    tap_step(m, 1);                                     /* page 3, step 2 = step 34 */
    CHECK(rfmv_seq_find(m, 0, 33, 48) >= 0);
    press(m, MR_CC_RIGHT);
    CHECK(m->seq.page == 3 && m->seq.len[0] == 64);     /* (the bars there are) */
    press(m, MR_CC_LEFT), press(m, MR_CC_LEFT), press(m, MR_CC_LEFT), press(m, MR_CC_LEFT);
    CHECK(m->seq.page == 0);                            /* (no wrap: Left stops at bar 1) */
    m->seq.page = 3;
    press(m, MR_CC_LOOP);                               /* Loop latched (page edit): its LED glowing */
    {
        uint8_t w[13], w2[13];
        rfmv_rgb_t c[L_WHITE0];
        rfmv_seq_leds(m, c, w);
        adv(m, RATE / 4);
        rfmv_seq_leds(m, c, w2);
        CHECK(m->seq.loop_latch && w[W_LOOP] != w2[W_LOOP] && w[W_LOOP] >= 60 && w2[W_LOOP] >= 60);
    }
    press(m, MR_CC_RIGHT);
    CHECK(m->seq.page == 4 && m->seq.len[0] == 64);     /* (past the last page: a pending one, the clip unchanged) */
    press(m, MR_CC_LOOP);                               /* a tap again: off (the ghost page stays shown, for a step) */
    CHECK(!m->seq.loop_latch && !(m->seq.mods & SEQ_M_LOOP) && m->seq.page == 4);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 14), button(m, MR_CC_SHIFT, 0);   /* Shift + step 15: double (Move) */
    CHECK(m->seq.len[0] == 128 && rfmv_seq_find(m, 0, 33 + 64, 48) >= 0 && rfmv_seq_find(m, 0, 8 + 64, 52) >= 0);
    button(m, MR_CC_LOOP, 1), step(m, 15, 1), step(m, 0, 1), step(m, 0, 0), step(m, 15, 0), button(m, MR_CC_LOOP, 0);
    CHECK(m->seq.len[0] == 256 && m->seq.lstart[0] == 0);   /* (either order) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 14), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.len[0] == 256);                        /* (at most 16 pages) */
    button(m, MR_CC_LOOP, 1), tap_step(m, 2), button(m, MR_CC_LOOP, 0);   /* a tap: the page shown, the loop kept */
    CHECK(m->seq.len[0] == 256 && m->seq.page == 2);
    button(m, MR_CC_LOOP, 1), tap_step(m, 1), tap_step(m, 1), button(m, MR_CC_LOOP, 0);   /* a double tap: that page */
    CHECK(m->seq.len[0] == 16 && m->seq.lstart[0] == 16 && m->seq.page == 1);
    CHECK(rfmv_seq_find(m, 0, 33, 48) >= 0);            /* (outside the loop: kept, not played) */
    button(m, MR_CC_LOOP, 1), tap_step(m, 5), tap_step(m, 4), button(m, MR_CC_LOOP, 0);   /* (two pages: no double) */
    CHECK(m->seq.lstart[0] == 16 && m->seq.page == 4);
    /* Loop held + jog (Move): a step a detent; Shift: a page */
    button(m, MR_CC_LOOP, 1), button(m, MR_CC_SHIFT, 1), jog(m, 2), button(m, MR_CC_SHIFT, 0), button(m, MR_CC_LOOP, 0);
    CHECK(m->seq.len[0] == 48 && m->seq.lstart[0] == 16);
    button(m, MR_CC_LOOP, 1), jog(m, -3), button(m, MR_CC_LOOP, 0);
    CHECK(m->seq.len[0] == 45);
    press(m, MR_CC_UNDO);                               /* (one Loop hold, one undo) */
    CHECK(m->seq.len[0] == 48);
    button(m, MR_CC_LOOP, 1), button(m, MR_CC_SHIFT, 1), jog(m, -9), button(m, MR_CC_SHIFT, 0), button(m, MR_CC_LOOP, 0);
    CHECK(m->seq.len[0] == 16);
    press(m, MR_CC_UNDO), press(m, MR_CC_UNDO), press(m, MR_CC_UNDO);   /* (to before the double tap: pages 1..16) */
    CHECK(m->seq.lstart[0] == 0 && m->seq.len[0] == 256);
    button(m, MR_CC_LOOP, 1), tap_step(m, 0), tap_step(m, 0), button(m, MR_CC_LOOP, 0);
    CHECK(m->seq.len[0] == 16 && m->seq.lstart[0] == 0 && m->seq.page == 0);
    /* steps outside the loop can be edited (the owner: any page) */
    m->seq.len[0] = 8;
    clear();
    i = m->seq.nnotes;
    tap_step(m, 12);
    CHECK(m->seq.nnotes == i + 1);
    tap_step(m, 12);
    CHECK(m->seq.nnotes == i);
    m->seq.len[0] = 16;
    adv(m, 8 * FPS);                                    /* (held steps were heard: their previews end) */
    /* (0.9.0) Track 1 held (the merged menu) + step: the track, selected for slot 0 and routed to it, edited now
     * (slot 0's note layout is the sequencer); + jog: the key's root (no channel any more) */
    track(m, 0, 1);
    tap_step(m, 5);
    jog(m, 3);
    track(m, 0, 0);
    CHECK(m->seq.sel_track == 5 && m->seq.tr[5].ch == 5 && clip_of(m) == SEQ_CLIP(5, 0) && m->s.root == 3);
    CHECK(rfm_move_seq_lock(m, 0) == 5 && (m->seq.fx.ffilt[0] >> 5 & 1) && m->s.mode == RFM_MOVE_MODE_SEQ);
    pad(m, 0, 100);
    CHECK(find_midi(0x95, 51, 100, NULL));               /* the pads play the track's channel, in D# */
    pad(m, 0, 0);
    CHECK(find_midi(0x85, 51, 0, NULL) && stuck() == 0);
    m->s.root = m->seq.root = 0;
}

/* ================================================================ playback: exact frames === */
static void test_playback(void)
{
    rfm_move_t *m = &M;
    uint64_t at;
    int i, ons;
    fresh(m);
    pad(m, 0, 100), pad(m, 0, 0);                       /* C3 */
    tap_step(m, 0);
    pad(m, 0, 100), pad(m, 2, 80);                      /* C3 and E3 (velocity 80) held: step 5 */
    tap_step(m, 4);
    pad(m, 0, 0), pad(m, 2, 0);
    m->seq.notes[rfmv_seq_find(m, 0, 4, 52)].micro = 6;   /* a quarter step late */
    clear();
    CHECK(rfm_move_seq_bpm10(m) == 1200 && !rfm_move_seq_following(m));
    CHECK(!m->seq.start_pending && nact == 0);          /* (no start: Play) */
    press(m, MR_CC_PLAY);
    CHECK(m->seq.start_pending == 1 && nact == 0);
    adv(m, 2 * 16 * FPS);                               /* two bars */
    CHECK(m->seq.playing);
    CHECK(find_midi(0x90, 48, 100, &at) && at == 0);
    CHECK(find_midi(0x80, 48, 0, &at) && at == FPS);      /* one step long */
    for (i = 0, ons = 0; i < nact; i++)
        if (acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.bytes[0] == 0x90 && acts[i].a.bytes[1] == 48) {
            static const uint64_t want[4] = { 0, 4 * FPS, 16 * FPS, 20 * FPS };
            CHECKF(ons < 4 && acts[i].at == want[ons], "C3 #%d at %llu", ons, (unsigned long long)acts[i].at);
            ons++;
        }
    CHECK(ons == 4);
    CHECK(find_midi(0x90, 52, 80, &at) && at == 4 * FPS + 6 * FPT);   /* the micro offset: 6 ticks */
    CHECK(count_midi(0x90, 52) == 2 && count_midi(0x80, 52) == 2);
    /* every action from advance carries its frame within the call; the frames grow */
    for (i = 1; i < nact; i++)
        CHECK(acts[i].at >= acts[i - 1].at);
    {   /* (0.9.0) the clock out on its own clock: Start at its start, a clock every 4 ticks (24 PPQN), to every
         * firmware; Stop at its stop */
        int fa = 0, f8 = 0, fc = 0, bad = 0;
        uint64_t fa_at = 1;
        for (i = 0; i < nact; i++) {
            const rfm_move_act_t *a = &acts[i].a;
            if (a->kind != RFM_MOVE_ACT_MIDI || a->n != 1)
                continue;
            bad += a->dest != RFM_MOVE_DEST_ALL || a->track != 0;
            if (a->bytes[0] == 0xFA)
                fa++, fa_at = acts[i].at;
            else if (a->bytes[0] == 0xF8)
                bad += acts[i].at != (uint64_t)f8 * 4 * FPT, f8++;
        }
        CHECKF(fa == 1 && fa_at == 0 && f8 == 2 * 16 * 24 / 4 && !bad, "FA %d at %llu, F8 %d, bad %d", fa,
               (unsigned long long)fa_at, f8, bad);
        clear();
        press(m, MR_CC_PLAY);                           /* stop */
        for (i = 0; i < nact; i++)
            fc += acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.n == 1 && acts[i].a.bytes[0] == 0xFC &&
                  acts[i].a.dest == RFM_MOVE_DEST_ALL;
        CHECK(fc == 1);
    }
    CHECK(!m->seq.playing && stuck() == 0);
    /* 44.1 kHz: a tick is 229.6875 frames; step 2 is due at frame ceil(5512.5) = 5513 */
    fresh(m);
    rfmv_seq_note_put(m, 0, 1, 60, 100, 24, 0);
    rfm_move_seq_play(m, 1);
    for (i = 0; i < 130; i++) {
        rfm_move_seq_advance(m, 100, 44100);
        base += 100;
    }
    CHECK(find_midi(0x90, 60, 100, &at) && at == 5513);
    CHECK(find_midi(0x80, 60, 0, &at) && at == 11025);  /* tick 48: exactly 11025 */
    rfm_move_seq_play(m, 0);
    /* microseconds as the unit (rate 1e6): 120 BPM = 5208.33 us a tick, step 2 at 125000 us */
    fresh(m);
    rfmv_seq_note_put(m, 0, 1, 61, 100, 24, 0);
    rfm_move_seq_play(m, 1);
    for (i = 0; i < 20; i++) {
        rfm_move_seq_advance(m, 10000, 1000000);
        base += 10000;
    }
    CHECK(find_midi(0x90, 61, 100, &at) && at == 125000);
    /* tempo: set, clamped */
    rfm_move_seq_set_bpm(m, 90000);
    CHECK(m->seq.bpm10 == RFM_MOVE_SEQ_BPM10_MAX);
    rfm_move_seq_set_bpm(m, 1);
    CHECK(m->seq.bpm10 == RFM_MOVE_SEQ_BPM10_MIN);
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
}

/* ================================================================ the external clock === */
static void test_external(void)
{
    rfm_move_t *m = &M;
    uint64_t at;
    int i;
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, 0, 2, 62, 100, 6, 0);
    /* the firmware's clock at 120 BPM (a clock every 1000 frames at 48 kHz): Start, then clocks (0.5.5: EXT, the
     * user's choice; INT is the default) */
    CHECK(m->seq.clock_mode == RFM_MOVE_CLOCK_INTERNAL);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    adv(m, 480);                                        /* (the internal clock ran a little: no matter) */
    clock_in(m, 0xFA);
    CHECK(rfm_move_seq_following(m) && m->seq.start_pending == 2 && !m->seq.playing);
    clear();
    for (i = 0; i < 96; i++) {                          /* a bar */
        clock_in(m, 0xF8);
        if (i == 0)
            CHECK(m->seq.playing && find_midi(0x90, 60, 100, &at) && at == base);   /* bar 1 on the first clock */
        adv(m, 1000);
    }
    CHECK(find_midi(0x80, 60, 0, NULL) && find_midi(0x90, 62, 100, NULL) && find_midi(0x80, 62, 0, NULL));
    {   /* (0.9.0) following another clock: no clock out of ours (only on its own clock) */
        int n1 = 0;
        for (i = 0; i < nact; i++)
            n1 += acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.n == 1 &&
                  (acts[i].a.bytes[0] == 0xF8 || acts[i].a.bytes[0] == 0xFA);
        CHECKF(n1 == 0, "%d clock bytes out while following", n1);
    }
    CHECKF(abs(rfm_move_seq_bpm10(m) - 1200) <= 2, "measured %d", rfm_move_seq_bpm10(m));
    CHECK(m->seq.T >= 4 * 96 - 1 && m->seq.T <= 4 * 96 + 3);   /* (between clocks: at most 3 ticks ahead) */
    /* the step-3 note (tick 48 = clock 12) sounded within the clock period before clock 12 */
    {
        uint64_t on;
        find_midi(0x90, 62, 100, &on);
        CHECKF(on >= 480 + 11 * 1000 && on <= 480 + 12 * 1000, "E at %llu", (unsigned long long)on);
    }
    /* tap tempo while following: shown, no effect */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 4), now_ms += 400, tap_step(m, 4), button(m, MR_CC_SHIFT, 0);   /* (Shift +
                                                         * Tempo: a tap each) */
    CHECK(m->seq.bpm10 == 1200 && m->seq.msg == SEQ_MSG_EXTTAP && m->seq.smenu == RFM_MOVE_SM_TEMPO);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.smenu && m->s.mode == RFM_MOVE_MODE_SEQ);
    /* Stop: the sequencer stops, nothing left sounding */
    rfmv_seq_note_put(m, 0, 4, 64, 100, 24 * 8, 0);     /* a long one */
    for (i = 0; i < 20; i++)
        clock_in(m, 0xF8), adv(m, 1000);
    clock_in(m, 0xFC);
    CHECK(!m->seq.playing && stuck() == 0);
    /* (0.5.1) clocks keep coming after its stop: AUTO is ours again (a stopped firmware's clock is not followed);
     * Play on the Move starts at once, on its own clock */
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
    CHECK(!rfm_move_seq_following(m));
    for (i = 0; i < 10; i++)
        clock_in(m, 0xF8), adv(m, 1000);
    CHECK(!rfm_move_seq_following(m));
    press(m, MR_CC_PLAY), adv(m, 128);
    CHECK(m->seq.playing && !rfm_move_seq_following(m));
    rfm_move_seq_play(m, 0);
    /* Continue from a song position: followed again, at its next bar */
    {
        const uint8_t spp[3] = { 0xF2, 8, 0 };          /* 16th 8: half a bar */
        rfm_move_seq_midi_in(m, spp, 3);
    }
    CHECK(m->seq.spp == 8 && !rfm_move_seq_following(m));
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    m->seq.following = 0;                               /* (as before EXT's set: FB takes it from here) */
    clock_in(m, 0xFB);
    CHECK(rfm_move_seq_following(m) && m->seq.tl == 8 * 24 - 1);
    for (i = 0; i < 48; i++)
        clock_in(m, 0xF8), adv(m, 1000);
    CHECK(!m->seq.playing);
    clock_in(m, 0xF8), adv(m, 1000);
    CHECK(m->seq.playing && m->seq.tl - m->seq.T == RFM_MOVE_SEQ_BAR);
    /* the clock goes away (EXT, 0.5.5): still following, still playing, the position held, nothing sounding */
    {
        const int32_t T = m->seq.T;
        adv(m, RATE);
        CHECK(rfm_move_seq_following(m) && m->seq.playing && m->seq.ext_stall && stuck() == 0);
        adv(m, 16 * FPS);
        CHECK(m->seq.T <= T + 3);
    }
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
    /* INTERNAL ignores the clock; EXTERNAL waits for it */
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_INTERNAL);
    clock_in(m, 0xF8);
    CHECK(!rfm_move_seq_following(m));
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    CHECK(rfm_move_seq_following(m));
    {
        const int32_t tl = m->seq.tl;
        adv(m, RATE);
        CHECK(m->seq.tl <= tl + 3 && rfm_move_seq_following(m));   /* no clock: no ticks, no timeout */
    }
    /* Shift + step 2 (Move's Setup): the Global Settings menu, sticky; (0.6.2) a list on the jog: turn to a row,
     * click to edit (the jog then changes it), click again to leave; the knobs do nothing; the battery a row */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 1), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_GLOBAL && m->seq.clock_mode == RFM_MOVE_CLOCK_EXTERNAL && m->gl_row == 0);
    jog(m, -2);
    CHECK(m->seq.clock_mode == RFM_MOVE_CLOCK_EXTERNAL && m->gl_row == 0);   /* (selecting: the row, clamped) */
    jog(m, 1);                                          /* (0.6.12: Speech first, Clock second) */
    jog_click(m), jog(m, -2), jog_click(m);
    CHECK(m->seq.clock_mode == RFM_MOVE_CLOCK_AUTO && !m->gl_edit);
    knob(m, 1, RFM_MOVE_LIST_TICKS), knob(m, 2, -7);
    CHECK(m->s.vel_mode == RFM_MOVE_VEL_DYNAMIC && m->s.vel_level == 127);   /* (the knobs: nothing) */
    jog(m, 1), jog_click(m), jog(m, 1), jog_click(m);
    jog(m, 1), jog_click(m), jog(m, -7), jog_click(m);
    CHECK(m->s.vel_mode == RFM_MOVE_VEL_FIXED && m->s.vel_level == 120 && m->gl_row == 3);
    {
        uint8_t out[MR_SCREEN_BYTES], out2[MR_SCREEN_BYTES];
        m->seq.msg = 0;
        jog(m, 9);                                      /* (the last row; (0.6.10) the battery the header: "--" until
                                                         * its first STATUS) */
        rfm_move_screen(m, NULL, out);
        CHECK(m->battery == -1 && m->gl_row == rfmv_global_rows(m) - 1 && rfmv_global_rows(m) == 8);   /* (0.12.0: Launch;
                                                         * 0.14.0: FW Play; 2026-11-29: Low Octave) */
        CHECK(rfm_move_set_battery(m, 63, 0) == 1 && rfm_move_set_battery(m, 63, 0) == 0);
        CHECK(rfm_move_set_battery(m, 120, 0) == 1 && m->battery == 100);   /* (clamped) */
        rfm_move_set_battery(m, 63, 0);
        rfm_move_screen(m, NULL, out2);
        write_pbm("move_seq_global.pbm", out2);
        CHECK(memcmp(out, out2, sizeof out) != 0);      /* (63 %) */
        CHECK(px_at(out2, 5, 8) && px_at(out2, 13, 8) && !px_at(out2, 15, 8));   /* (the fill: 9 of 14 px) */
        CHECK(!px_at(out, 5, 8) && px_at(out, 3, 8) && px_at(out, 22, 8));   /* (empty: the outline, the nub) */
        jog(m, -9);
    }
    {   /* (the owner's 2026-11-25) Exit, the last row, only with RFM_MOVE_CAP_EXIT: a click asks, a second leaves (one
         * EXIT); Back or a turn while asked: not leaving */
        const int caps = m->fw.caps;
        int i, ex = 0;
        uint8_t out[MR_SCREEN_BYTES];
        rfm_move_fw_caps(m, caps | RFM_MOVE_CAP_EXIT);
        CHECK(rfmv_global_rows(m) == 9);
        jog(m, 9);
        CHECK(m->gl_row == 8 && !m->gl_edit);
        {                                               /* (2026-11-29, seen on the owner's Move) another row edited:
                                                         * the Exit row (the last of the four shown) asks nothing */
            int x, y, lit = 0, edit;
            jog(m, -1);
            jog_click(m);
            edit = m->gl_edit && m->gl_row == 7;
            rfm_move_screen(m, NULL, out);
            for (y = 52; y < 63; y++)
                for (x = 60; x < 123; x++)
                    lit += px_at(out, x, y);
            CHECKF(edit && !lit, "Low Octave edited: the Exit row has no Exit? (edit %d, %d px)", edit, lit);
            jog_click(m), jog(m, 1);
            CHECK(m->gl_row == 8 && !m->gl_edit);
        }
        {                                               /* (2026-11-26) the row's words: named, then asked */
            char w[48];
            rfmv_global_words(m, w, sizeof w);
            CHECKF(!strcmp(w, "Exit RemoteFM1"), "exit row: %s", w);
            nact = 0;
            jog_click(m);
            rfmv_global_words(m, w, sizeof w);
            CHECKF(!strcmp(w, "Click again to exit"), "exit asked: %s", w);
        }
        CHECK(m->gl_edit);
        rfm_move_screen(m, NULL, out);
        write_pbm("move_seq_global_exit.pbm", out);
        press(m, MR_CC_BACK);
        CHECK(!m->gl_edit && m->seq.smenu == RFM_MOVE_SM_GLOBAL);
        jog_click(m), jog(m, 1);
        CHECK(!m->gl_edit && m->gl_row == 8);
        for (i = 0; i < nact; i++)
            ex += acts[i].a.kind == RFM_MOVE_ACT_EXIT;
        CHECK(ex == 0);
        jog_click(m), jog_click(m);
        for (i = 0; i < nact; i++)
            ex += acts[i].a.kind == RFM_MOVE_ACT_EXIT;
        CHECK(ex == 1 && !m->gl_edit);
        jog(m, -9);
        rfm_move_fw_caps(m, caps);
        CHECK(rfmv_global_rows(m) == 8);
        jog(m, 9);                                      /* (2026-11-26) without the cap: no Exit row to reach */
        CHECK(m->gl_row == 7);
        nact = 0, jog_click(m), jog_click(m);
        for (i = 0, ex = 0; i < nact; i++)
            ex += acts[i].a.kind == RFM_MOVE_ACT_EXIT;
        CHECK(ex == 0 && !m->gl_edit);
        jog(m, -9);
    }
    m->s.vel_mode = RFM_MOVE_VEL_DYNAMIC, m->s.vel_level = 127;
    tap_step(m, 1);                                     /* (a plain step: (0.6.2) the menu's, it stays) */
    CHECK(m->seq.smenu == RFM_MOVE_SM_GLOBAL);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.smenu);
}

/* ================================================================ launching, scenes, mutes, note-offs === */
static void test_launch(void)
{
    rfm_move_t *m = &M;
    uint64_t at;
    int i;
    fresh(m);
    rfmv_seq_note_put(m, SEQ_CLIP(0, 0), 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(0, 1), 0, 62, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(1, 1), 2, 64, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(2, 0), 0, 67, 100, 16 * 24 * 4, 0);   /* track 3: a four-bar note */
    press(m, MR_CC_MENU);
    CHECK(m->seq.view == 1);
    rfm_move_seq_play(m, 1);
    adv(m, 5 * FPS);                                    /* into bar 1 */
    CHECK(sounding[2][67] == 1);
    /* track 1, scene 2 (pad: column 1, the second row from the top = 16): queued for the next bar */
    clear();
    pad(m, 16, 100), pad(m, 16, 0);
    CHECK(m->seq.tr[0].queued == 1 && m->seq.tr[0].active == 0 && nact == 0);
    adv(m, 12 * FPS);
    CHECK(m->seq.tr[0].active == 1 && find_midi(0x90, 62, 100, &at) && at == 16 * FPS && !find_midi(0x90, 60, -1, NULL));
    /* press the playing clip: it plays on (Move); an empty slot in the track (0.10.0, the owner's review: as Live's
     * stop button): selected, no clip made, the track stops at the next bar */
    now_ms += 1000;
    pad(m, 16, 100), pad(m, 16, 0);
    CHECK(m->seq.tr[0].queued == SEQ_NONE && m->seq.tr[0].active == 1);
    pad(m, 8, 100), pad(m, 8, 0);                       /* track 1, scene 3: empty */
    CHECK(m->seq.tr[0].queued == SEQ_STOP && m->seq.tr[0].sel == 2 && !rfmv_seq_clip_has(m, SEQ_CLIP(0, 2)));
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].active == -1 && !rfmv_seq_clip_has(m, SEQ_CLIP(0, 2)));
    /* a scene (0.10.0: the 8th column's pad) launches its row, scene 2 (tracks without a clip there stop: track 3's
     * long note ends) */
    clear();
    pad(m, 23, 100), pad(m, 23, 0);
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].active == 1 && m->seq.tr[1].active == 1 && m->seq.tr[2].active == -1);
    CHECK(find_midi(0x82, 67, 0, &at) && at == 48 * FPS && sounding[2][67] == 0);   /* (the clip change let it go) */
    adv(m, 3 * FPS);
    CHECK(find_midi(0x91, 64, 100, &at) && at == 48 * FPS + 2 * FPS);           /* (track 2: channel 2) */
    /* mute: Mute + step 2 = track 2, its sounding notes let go at once */
    rfmv_seq_note_put(m, SEQ_CLIP(1, 1), 4, 65, 100, 24 * 10, 0);
    adv(m, 16 * FPS + 5 * FPS);
    CHECK(sounding[1][65] == 1);
    button(m, MR_CC_MUTE, 1), tap_step(m, 1), button(m, MR_CC_MUTE, 0);
    CHECK(m->seq.tr[1].mute && sounding[1][65] == 0);
    clear();
    adv(m, 16 * FPS);
    CHECK(!find_midi(0x91, 64, -1, NULL));
    press(m, MR_CC_MUTE);                               /* (0.12.0, a2) Mute's click: its layer latched, no track muted */
    CHECK(!m->seq.tr[0].mute && m->seq.mute_latch);
    tap_step(m, 0);
    CHECK(m->seq.tr[0].mute);
    press(m, MR_CC_MUTE);                               /* (again: the latch ends) */
    CHECK(!m->seq.mute_latch);
    tap_step(m, 0);
    CHECK(m->seq.tr[0].mute);                           /* (a plain step now) */
    button(m, MR_CC_MUTE, 1), tap_step(m, 0), tap_step(m, 1), button(m, MR_CC_MUTE, 0);
    CHECK(!m->seq.tr[0].mute && !m->seq.tr[1].mute && !m->seq.mute_latch);
    /* stopped, a clip press makes it the track's clip at once (no start: Play, the owner's); an empty slot, stopped:
     * selected, the track plays nothing */
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
    pad(m, 24, 100), pad(m, 24, 0);                     /* track 1, scene 1 */
    CHECK(m->seq.tr[0].active == 0 && !m->seq.start_pending && !m->seq.playing);
    rfm_move_seq_play(m, 0);
    pad(m, 0, 100), pad(m, 0, 0);                       /* track 1, scene 4: empty: selected, no clip, no start */
    CHECK(m->seq.tr[0].active == -1 && m->seq.tr[0].sel == 3 && !m->seq.start_pending);
    CHECK(!rfmv_seq_clip_has(m, SEQ_CLIP(0, 3)));
    rfm_move_seq_play(m, 0);
    pad(m, 23, 100), pad(m, 23, 0);                     /* the scene pad of row 2: scene 2 across the tracks (stopped:
                                                         * at once; 0.11.0, the owner's: and it plays) */
    CHECK(m->seq.tr[1].active == 1 && m->seq.tr[0].active == 1 && m->seq.tr[2].active == -1 &&
          (m->seq.start_pending || m->seq.playing));
    rfm_move_seq_play(m, 0);
    /* the owner's session: a column a track (Left / Right one track at a time), a row a clip slot (Up / Down) */
    press(m, MR_CC_RIGHT), press(m, MR_CC_DOWN);
    CHECK(m->seq.track_page == 1 && m->seq.scene_off == 1);
    pad(m, 24, 100), pad(m, 24, 0);                     /* (top-left: track 2, scene 2) */
    CHECK(m->seq.sel_track == 1 && m->seq.tr[1].sel == 1);
    for (i = 0; i < 20; i++)
        press(m, MR_CC_RIGHT), press(m, MR_CC_DOWN);
    CHECK(m->seq.track_page == 9 && m->seq.scene_off == 12);   /* (0.10.0: 7 tracks in view) */
    for (i = 0; i < 20; i++)
        press(m, MR_CC_LEFT), press(m, MR_CC_UP);
    CHECK(m->seq.track_page == 0 && m->seq.scene_off == 0);
}

/* every path that ends the sequencer's notes */
static void play_long(rfm_move_t *m)
{
    int t;
    for (t = 0; t < 4; t++)
        rfmv_seq_note_put(m, SEQ_CLIP(t, 0), 0, 60 + t, 100, 24 * 200, 0);
    rfm_move_seq_play(m, 1);
    adv(m, 3 * FPS);
}
static void test_note_offs(void)
{
    rfm_move_t *m = &M;
    int t;
    fresh(m);
    play_long(m);
    CHECK(stuck() == 4);
    press(m, MR_CC_PLAY);                               /* 1 Play (stop) */
    CHECK(stuck() == 0);
    play_long(m);
    rfm_move_release_all(m);                            /* 2 the link drops */
    CHECK(stuck() == 0 && !m->seq.playing);
    play_long(m);
    for (t = 0; t < 4; t++)                             /* 3 mutes */
        rfmv_seq_mute(m, t, 1);
    CHECK(stuck() == 0);
    for (t = 0; t < 4; t++)
        rfmv_seq_mute(m, t, 0);
    rfm_move_seq_play(m, 0);
    play_long(m);
    rfm_move_project_load(m, 3, NULL, 0);               /* 4 a project change */
    CHECK(stuck() == 0 && !m->seq.playing && rfm_move_project_slot(m) == 3);
    fresh(m);
    play_long(m);
    /* 5 the track's channel changes (0.9.0: Workflow, Shift + step 3, the jog) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 2), button(m, MR_CC_SHIFT, 0);
    jog_click(m), jog(m, 1);                            /* (0.13.0: the click edits the selected channel) */
    CHECK(m->seq.smenu == RFM_MOVE_SM_WORKFLOW && m->seq.tr[0].ch == 1 && sounding[0][60] == 0);
    press(m, MR_CC_BACK);
    for (t = 0; t < 4; t++)                             /* 6 clip changes (stop at the bar) */
        rfmv_seq_launch(m, t, -1);
    adv(m, 16 * FPS);
    CHECK(stuck() == 0);
    /* 7 a mode change: the sequencer plays on in FM-1 mode, and its notes still end on time */
    rfm_move_seq_play(m, 0);
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 72, 100, 24 * 3, 0);
    rfm_move_seq_play(m, 1);
    adv(m, FPS);
    press(m, MR_CC_BACK);                               /* (0.9.0: Back with nothing open: nothing) */
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->seq.playing && sounding[0][72] == 1);
    track(m, 0, 1), pad(m, 24, 100), pad(m, 24, 0), track(m, 0, 0);   /* Track 1 held + pad 24: the FM-1 layout */
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1 && m->s.slot[0].lay == RFM_MOVE_LAY_FM1 && m->seq.playing && sounding[0][72] == 1);
    adv(m, 3 * FPS);
    CHECK(sounding[0][72] == 0);
    track(m, 3, 1), track(m, 3, 0);                     /* Track 4 tap: the projects view (no FX: the grid) */
    CHECK(m->seq.projects && m->seq.playing);
    track(m, 0, 1), track(m, 0, 0);                   /* a Track 1 tap: out of the view, FM-1 layout, still playing */
    CHECK(!m->seq.projects && m->s.mode == RFM_MOVE_MODE_FM1 && m->seq.playing);
    rfm_move_release_all(m);
    CHECK(stuck() == 0);
    /* 8 the same note twice: off before the second on; 64 sounding at most */
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 50, 100, 24 * 10, 0);
    rfmv_seq_note_put(m, 0, 2, 50, 100, 24 * 10, 0);
    for (t = 0; t < 16; t++) {
        int n;
        for (n = 0; n < 8; n++)
            rfmv_seq_note_put(m, SEQ_CLIP(t, 0), 4, 20 + n * 10, 100, 24 * 100, 0);
    }
    rfm_move_seq_play(m, 1);
    adv(m, 3 * FPS);
    CHECK(sounding[0][50] == 1 && count_midi(0x80, 50) == 1);
    adv(m, 3 * FPS);
    CHECK(m->seq.nsnd == RFM_MOVE_SEQ_SOUNDING && stuck() == RFM_MOVE_SEQ_SOUNDING);   /* (the rest were cut short) */
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
}

/* ================================================================ recording, capture === */
static void test_record(void)
{
    rfm_move_t *m = &M;
    int i, lo, hi;
    fresh(m);
    m->seq.rec_mode = RFM_MOVE_RM_RECORD;               /* (the record settings' Record: Move's own) */
    press(m, MR_CC_REC);                                /* armed: no start (only Play, the owner's) */
    CHECK(m->seq.rec && !m->seq.start_pending && !m->seq.playing);
    press(m, MR_CC_PLAY);                               /* Play, armed: a bar's count-in (Move), then the transport */
    CHECK(m->seq.rec && m->seq.start_pending == 3);
    adv(m, 16 * FPS);
    CHECK(!m->seq.playing && m->seq.start_pending == 3 && m->seq.count_in == 1);
    adv(m, (3 * 24 + 5) * FPT + 1);                    /* tick 77: step 4 + 5 ticks */
    CHECK(rfmv_seq_now_tick(m) == 77);
    pad(m, 1, 90);                                      /* D3 */
    adv(m, 2 * FPS);
    pad(m, 1, 0);
    i = rfmv_seq_find(m, 0, 3, 50);
    CHECK(i >= 0 && m->seq.notes[i].micro == 5 && m->seq.notes[i].len == 48 && m->seq.notes[i].vel == 90);
    adv(m, (4 * 24 + 20 - (77 + 48)) * FPT + 16 * FPS - 0);   /* to tick 116 of the next bar */
    CHECK(rfmv_seq_now_tick(m) % RFM_MOVE_SEQ_BAR == 116);
    pad(m, 3, 100);                                     /* F3: step 6, 4 ticks early */
    adv(m, FPT * 3);
    pad(m, 3, 0);
    i = rfmv_seq_find(m, 0, 5, 53);
    CHECK(i >= 0 && m->seq.notes[i].micro == -4 && m->seq.notes[i].len == 3);
    /* the take is one undo */
    press(m, MR_CC_UNDO);
    CHECK(m->seq.nnotes == 0);
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_UNDO), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.nnotes == 2);
    /* quantize the clip: Shift + step 16 (Move) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 15), button(m, MR_CC_SHIFT, 0);
    hi = rfmv_seq_clip_range(m, 0, &lo);
    for (i = lo; i < hi; i++)
        CHECK(m->seq.notes[i].micro == 0);
    /* a note held over Stop is kept, to the stop */
    pad(m, 5, 100);
    adv(m, FPS);
    press(m, MR_CC_PLAY);
    CHECK(!m->seq.playing && !m->seq.rec && nnotes_clip(m, 0) == 3);
    pad(m, 5, 0);
    CHECK(stuck() == 0);
    /* the Velocity menu (Shift + step 10, Move's Full Velocity): sticky; the jog the option, knob 1 the level;
     * FIXED: steps and recordings at the level */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 9), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_VEL && m->s.vel_mode == RFM_MOVE_VEL_DYNAMIC);
    pad(m, 6, 83), pad(m, 6, 0);                       /* (the last velocity played: 83) */
    jog(m, 1), jog_click(m), jog(m, 1);                 /* Fixed: from the last velocity played (the owner's; 0.13.0:
                                                         * the jog selects the option, knob 2's, its click edits it) */
    CHECK(m->s.vel_mode == RFM_MOVE_VEL_FIXED && m->s.vel_level == 83);
    jog(m, 2);                                          /* (the jog's order: Dynamic Fixed Soft Linear Hard) */
    CHECK(m->s.vel_mode == RFM_MOVE_VEL_LINEAR && rfm_move_vel(&m->s, 40) == 40);
    jog(m, 1), jog(m, 1);
    CHECK(m->s.vel_mode == RFM_MOVE_VEL_HARD);
    jog(m, -3);
    CHECK(m->s.vel_mode == RFM_MOVE_VEL_FIXED && m->s.vel_level == 83);   /* (Soft played nothing new) */
    knob(m, 0, 17);
    CHECK(m->seq.smenu == RFM_MOVE_SM_VEL && m->s.vel_mode == RFM_MOVE_VEL_FIXED && m->s.vel_level == 100);
    {
        uint8_t ic[16];
        button(m, MR_CC_SHIFT, 1), rfmv_shift_icons(m, ic), button(m, MR_CC_SHIFT, 0);
        CHECK(ic[9] == 127);                            /* (its icon full while FIXED) */
        uint8_t vo[MR_SCREEN_BYTES];
        m->seq.msg = 0, rfm_move_screen(m, NULL, vo);
        write_pbm("move_seq_vel.pbm", vo);
    }
    press(m, MR_CC_BACK);
    CHECK(!m->seq.smenu);
    pad(m, 7, 20), pad(m, 7, 0);
    tap_step(m, 12);
    CHECK(m->seq.notes[rfmv_seq_find(m, 0, 12, 60)].vel == 100);
    m->s.vel_mode = RFM_MOVE_VEL_DYNAMIC;
    /* session: an empty clip with Rec armed records into it, growing a bar at a time until pressed again */
    fresh(m);
    m->seq.rec_mode = RFM_MOVE_RM_RECORD;
    press(m, MR_CC_MENU);
    press(m, MR_CC_REC);
    press(m, MR_CC_REC);                                /* (off in the count-in: no start) */
    CHECK(!m->seq.rec && !m->seq.start_pending);
    press(m, MR_CC_REC);
    pad(m, 17, 100), pad(m, 17, 0);                     /* track 2, scene 2: empty */
    CHECK(m->seq.tr[1].grow == 2 && !m->seq.start_pending);   /* (stopped: no start; Play) */
    press(m, MR_CC_PLAY);
    adv(m, 16 * FPS + FPT);                             /* the count-in, then T 0: it starts */
    CHECK(m->seq.tr[1].active == 1 && m->seq.tr[1].grow == 1);
    press(m, MR_CC_MENU);                               /* track view, track 2 (selected by the press) */
    CHECK(m->seq.sel_track == 1);
    adv(m, 20 * FPS);                                   /* bar 2 */
    CHECK(m->seq.len[SEQ_CLIP(1, 1)] == 32);
    pad(m, 0, 100);
    adv(m, FPS);
    pad(m, 0, 0);
    CHECK(rfmv_seq_find(m, SEQ_CLIP(1, 1), 20, 48) >= 0);
    press(m, MR_CC_MENU);
    pad(m, 17, 100), pad(m, 17, 0);                     /* done: at the next bar it is 2 bars long */
    adv(m, 8 * FPS);
    CHECK(m->seq.tr[1].grow == 1 && m->seq.tr[1].grow_stop);
    adv(m, 4 * FPS);
    CHECK(m->seq.tr[1].grow == 0 && m->seq.len[SEQ_CLIP(1, 1)] == 32 && m->seq.tr[1].active == 1);
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);

    /* Capture: stopped, the last pad notes become a clip (first note on step 1) */
    fresh(m);
    adv(m, 10 * FPS + 77);
    pad(m, 7, 100), adv(m, FPS), pad(m, 7, 0);          /* C4 */
    adv(m, FPS);
    pad(m, 8, 80), adv(m, FPS / 2), pad(m, 8, 0);       /* (pad 8 = F3) two steps after */
    press(m, MR_CC_CAPTURE);
    CHECK(m->seq.msg == SEQ_MSG_CAPTURED && m->seq.tr[0].active == 0 && m->seq.len[0] == 16);
    CHECK(!m->seq.start_pending && !m->seq.playing);    /* (no start: only Play, the owner's) */
    CHECK(rfmv_seq_find(m, 0, 0, 60) >= 0 && rfmv_seq_find(m, 0, 2, 53) >= 0 && nnotes_clip(m, 0) == 2);
    CHECK(m->seq.notes[rfmv_seq_find(m, 0, 2, 53)].len == 12);
    press(m, MR_CC_CAPTURE);                            /* nothing new: nothing */
    CHECK(m->seq.msg == SEQ_MSG_NOCLIP && nnotes_clip(m, 1) == 0);
    /* playing: aligned to the song's bars, into the next empty clip, in phase */
    rfm_move_seq_play(m, 1);
    adv(m, 16 * FPS + 4 * FPS);                         /* bar 2, step 5 */
    pad(m, 2, 100), adv(m, FPS), pad(m, 2, 0);
    adv(m, 15 * FPS);                                   /* .. and bar 3, step 5 */
    pad(m, 4, 100), adv(m, FPS), pad(m, 4, 0);
    press(m, MR_CC_CAPTURE);
    CHECK(m->seq.tr[0].active == 1 && m->seq.len[SEQ_CLIP(0, 1)] == 32);
    CHECK(rfmv_seq_find(m, SEQ_CLIP(0, 1), 4, 52) >= 0 && rfmv_seq_find(m, SEQ_CLIP(0, 1), 20, 55) >= 0);
    CHECK(rfmv_seq_clip_pos(m, 0) == (int)((m->seq.T - 16 * 24) % (32 * 24)) / 24);
    /* Shift + Capture (Move): the capture forgotten */
    pad(m, 2, 100), adv(m, FPS), pad(m, 2, 0);
    CHECK(m->seq.ncap > 0);
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_CAPTURE), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.ncap == 0 && m->seq.msg == SEQ_MSG_CAPCLEAR);
    press(m, MR_CC_CAPTURE);
    CHECK(m->seq.msg == SEQ_MSG_NOCLIP);
    /* Shift + Play (Move): every clip again from its start, at once */
    CHECK(m->seq.T > 24 * 16);
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_PLAY), button(m, MR_CC_SHIFT, 0);
    CHECK(!m->seq.playing && m->seq.start_pending == 1 && m->seq.tr[0].active == 1 && stuck() == 0);
    adv(m, 5 * FPS + 1);
    CHECK(m->seq.playing && m->seq.T == 5 * 24 && rfmv_seq_clip_pos(m, 0) == 5);
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
}

/* ================================================================ edits: copy, cut, paste, undo, locks === */
static void test_edits(void)
{
    rfm_move_t *m = &M;
    uint64_t at;
    int lo, hi;
    fresh(m);
    pad(m, 0, 100), pad(m, 2, 90);                      /* a chord, then step 1 */
    tap_step(m, 0);
    pad(m, 0, 0), pad(m, 2, 0);
    CHECK(nnotes_clip(m, 0) == 2);
    /* Copy + step 1, then step 9: pasted */
    button(m, MR_CC_COPY, 1), tap_step(m, 0), tap_step(m, 8), tap_step(m, 12), button(m, MR_CC_COPY, 0);
    hi = rfmv_seq_range(m, 0, 8, &lo);
    CHECK(hi - lo == 2 && rfmv_seq_range(m, 0, 12, &lo) - lo == 2 && nnotes_clip(m, 0) == 6);
    /* the owner's cut: Delete + step 13 (notes) = cut, an X on it; Delete + step 15 (empty) = its paste */
    button(m, MR_CC_DELETE, 1), tap_step(m, 12), button(m, MR_CC_DELETE, 0);
    CHECK(nnotes_clip(m, 0) == 4 && m->seq.cut && rfmv_seq_src_step(m, 0, 12) == 2 && m->seq.msg == SEQ_MSG_NONE);
    button(m, MR_CC_DELETE, 1), tap_step(m, 14), button(m, MR_CC_DELETE, 0);
    CHECK(rfmv_seq_range(m, 0, 14, &lo) - lo == 2 && nnotes_clip(m, 0) == 6 && !m->seq.cut);
    CHECK(rfmv_seq_src_step(m, 0, 12) == 0);
    /* undo: the paste, the cut, the second paste; redo the lot */
    press(m, MR_CC_UNDO);
    CHECK(nnotes_clip(m, 0) == 4 && rfmv_seq_range(m, 0, 14, &lo) == lo);
    press(m, MR_CC_UNDO);
    CHECK(nnotes_clip(m, 0) == 6 && rfmv_seq_range(m, 0, 12, &lo) - lo == 2);
    press(m, MR_CC_UNDO), press(m, MR_CC_UNDO);
    CHECK(nnotes_clip(m, 0) == 2);
    button(m, MR_CC_SHIFT, 1);
    press(m, MR_CC_UNDO), press(m, MR_CC_UNDO), press(m, MR_CC_UNDO), press(m, MR_CC_UNDO), press(m, MR_CC_UNDO);
    button(m, MR_CC_SHIFT, 0);
    CHECK(nnotes_clip(m, 0) == 6 && rfmv_seq_range(m, 0, 14, &lo) - lo == 2);
    /* a new edit after an undo: no redo */
    press(m, MR_CC_UNDO);
    tap_step(m, 3);
    CHECK(m->seq.un == m->seq.utop);
    /* Delete + pad: that note out of the whole clip */
    button(m, MR_CC_DELETE, 1), pad(m, 0, 100), pad(m, 0, 0), button(m, MR_CC_DELETE, 0);
    lo = 0;
    for (hi = 0; hi < m->seq.nnotes; hi++)
        lo += m->seq.notes[hi].note == 48;
    CHECK(lo == 0);
    /* CC locks: hold step 9, turn knob 1 (CC 16): a lock from the knob's value; the ring shows it */
    step(m, 8, 1);
    knob(m, 0, 5);
    CHECK(rfmv_seq_lock_get(m, 0, 8, 16) == 69);
    knob(m, 0, -2);
    CHECK(rfmv_seq_lock_get(m, 0, 8, 16) == 67);
    {
        rfm_move_led_t out[RFM_MOVE_NLEDS];
        int n, i, ok = 0;
        rfm_move_leds_invalidate(m);
        n = rfm_move_leds(m, out, RFM_MOVE_NLEDS);
        for (i = 0; i < n; i++)
            if (out[i].cc && out[i].number == MR_CC_KNOB1)
                ok = out[i].r || out[i].g || out[i].b;
        CHECK(ok);
    }
    step(m, 8, 0);
    CHECK(rfmv_seq_range(m, 0, 8, &lo) - lo == 1);      /* (a lock is an edit: the step kept its notes) */
    m->s.bank = 1;                                      /* bank 2: knob 3 = CC 26 */
    step(m, 2, 1), knob(m, 2, 1), step(m, 2, 0);
    CHECK(rfmv_seq_lock_get(m, 0, 2, 26) == 65);
    clear();
    rfm_move_seq_play(m, 1);
    adv(m, 16 * FPS);
    CHECK(find_midi(0xB0, 16, 67, &at) && at == 8 * FPS && find_midi(0xB0, 26, 65, &at) && at == 2 * FPS);
    rfm_move_seq_play(m, 0);
    step(m, 2, 1), button(m, MR_CC_DELETE, 1), knob(m, 2, 1), button(m, MR_CC_DELETE, 0), step(m, 2, 0);
    CHECK(rfmv_seq_lock_get(m, 0, 2, 26) == -1);
    press(m, MR_CC_UNDO);
    CHECK(rfmv_seq_lock_get(m, 0, 2, 26) == 65);
    /* knobs without a held step: live CCs on the track's channel */
    clear();
    knob(m, 1, 2);
    CHECK(find_midi(0xB0, 25, 66, NULL));
    /* session: Copy + clip, clip = a clip copy (the source dashed while Copy is held); Delete + clip = cut (an X),
     * (0.12.0, the owner's) Delete + an empty slot = nothing (Delete never pastes) */
    press(m, MR_CC_MENU);
    button(m, MR_CC_COPY, 1), pad(m, 24, 100), pad(m, 24, 0);
    CHECK(rfmv_seq_src_clip(m, 0) == 1);
    pad(m, 26, 100), pad(m, 26, 0), button(m, MR_CC_COPY, 0);
    CHECK(nnotes_clip(m, SEQ_CLIP(2, 0)) == nnotes_clip(m, 0) && rfmv_seq_lock_get(m, SEQ_CLIP(2, 0), 8, 16) == 67);
    CHECK(rfmv_seq_src_clip(m, 0) == 0);
    button(m, MR_CC_DELETE, 1), pad(m, 26, 100), pad(m, 26, 0);
    CHECK(!rfmv_seq_clip_has(m, SEQ_CLIP(2, 0)) && rfmv_seq_src_clip(m, SEQ_CLIP(2, 0)) == 2);
    button(m, MR_CC_DELETE, 0);                         /* (0.13.0, the owner's: the X goes when Delete is let go) */
    CHECK(rfmv_seq_src_clip(m, SEQ_CLIP(2, 0)) == 0 && m->seq.cut);
    button(m, MR_CC_DELETE, 1), pad(m, 19, 100), pad(m, 19, 0), button(m, MR_CC_DELETE, 0);   /* track 4, scene 2 */
    CHECK(nnotes_clip(m, SEQ_CLIP(3, 1)) == 0 && !rfmv_seq_clip_has(m, SEQ_CLIP(3, 1)) && m->seq.cut);
    /* Track 1 held (0.9.0: the merged menu): Copy + steps = a track copy; Delete + step = the track cleared */
    track(m, 0, 1);
    button(m, MR_CC_COPY, 1), tap_step(m, 0), tap_step(m, 9), button(m, MR_CC_COPY, 0);
    CHECK(nnotes_clip(m, SEQ_CLIP(9, 0)) == nnotes_clip(m, 0) && rfmv_seq_track_used(m, 9));
    button(m, MR_CC_DELETE, 1), tap_step(m, 9), button(m, MR_CC_DELETE, 0);
    track(m, 0, 0);
    CHECK(!rfmv_seq_track_used(m, 9));
    press(m, MR_CC_UNDO);
    CHECK(rfmv_seq_track_used(m, 9));
    /* the journal keeps going past its size (oldest groups dropped), and a group bigger than it is not undoable */
    {
        int i;
        for (i = 0; i < 3000; i++) {
            rfmv_seq_group(m);
            rfmv_seq_note_put(m, SEQ_CLIP(5, 0), i % 16, 30 + (i / 16) % 8, 1 + i % 127, 24, 0);
        }
        CHECK(m->seq.un >= RFM_MOVE_SEQ_UNDO - 2);
        rfmv_seq_group(m);
        for (i = 0; i < 3000; i++)
            rfmv_seq_lock_set(m, SEQ_CLIP(6, i / 256 % 2), i % 256, 1 + i / 512, i % 100);
        CHECK(m->seq.un <= RFM_MOVE_SEQ_UNDO);
        while (rfmv_seq_undo(m)) {}
        CHECK(m->seq.un == 0);
    }
    /* Move's copy: Copy + step, Copy released, then a step: pasted there (once) */
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    button(m, MR_CC_COPY, 1), tap_step(m, 0), button(m, MR_CC_COPY, 0);
    CHECK(m->seq.paste == 1 && m->seq.clip_kind == 1 && m->seq.msg == SEQ_MSG_NONE && rfmv_seq_src_step(m, 0, 0) == 1);
    tap_step(m, 5);
    CHECK(rfmv_seq_find(m, 0, 5, 60) >= 0 && !m->seq.paste && m->seq.msg == SEQ_MSG_NONE);
    tap_step(m, 6);                                     /* (then step entry again: the root, C3) */
    CHECK(rfmv_seq_find(m, 0, 6, 60) < 0 && rfmv_seq_find(m, 0, 6, 48) >= 0);
    /* (0.12.0, the owner's) Copy alone with a copy waiting: nothing (Back drops it) */
    button(m, MR_CC_COPY, 1), tap_step(m, 0), button(m, MR_CC_COPY, 0);
    press(m, MR_CC_COPY);
    CHECK(m->seq.paste && m->seq.clip_kind == 1 && m->seq.msg == SEQ_MSG_NONE);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.paste && m->seq.clip_kind == 0);
    tap_step(m, 7);
    CHECK(rfmv_seq_find(m, 0, 7, 60) < 0);
    /* (0.12.0, the owner's) Copy alone: nothing (it duplicated the clip into the track's next empty slot; Shift + step
     * 14 / 15 make and double clips) */
    press(m, MR_CC_COPY);
    CHECK(m->seq.msg != SEQ_MSG_DUP && nnotes_clip(m, SEQ_CLIP(0, 1)) == 0 && nnotes_clip(m, 0) == 4 && m->seq.tr[0].sel == 0);
    /* session: Copy + clip, released: nothing waits (a press launches); Copy + an empty slot: pasted */
    press(m, MR_CC_MENU);
    button(m, MR_CC_COPY, 1), pad(m, 24, 100), pad(m, 24, 0), button(m, MR_CC_COPY, 0);
    CHECK(!m->seq.paste && m->seq.clip_kind == 2 && m->seq.sv_armed);
    pad(m, 26, 100), pad(m, 26, 0);
    CHECK(nnotes_clip(m, SEQ_CLIP(2, 0)) == 0 && m->seq.sel_track == 2);
    button(m, MR_CC_COPY, 1), pad(m, 26, 100), pad(m, 26, 0), pad(m, 16, 100), pad(m, 16, 0), button(m, MR_CC_COPY, 0);
    CHECK(nnotes_clip(m, SEQ_CLIP(2, 0)) == 4 && nnotes_clip(m, SEQ_CLIP(0, 1)) == 4 && m->seq.tr[2].queued == SEQ_NONE);
    pad(m, 16, 100), pad(m, 16, 0);                     /* (track 1's clip 2 selected) */
    /* Delete alone (0.6.3, the owner's: Delete is a modifier only): a tap, or a hold let go, changes nothing; a hint */
    press(m, MR_CC_MENU);
    CHECK(m->seq.sel_track == 0 && m->seq.tr[0].sel == 1);
    m->seq.msg = 0;
    press(m, MR_CC_DELETE);
    CHECK(nnotes_clip(m, SEQ_CLIP(0, 1)) == 4 && !m->seq.msg && !m->seq.cut);   /* (0.6.4: no message either) */
    button(m, MR_CC_DELETE, 1), adv(m, RATE), button(m, MR_CC_DELETE, 0);
    CHECK(nnotes_clip(m, SEQ_CLIP(0, 1)) == 4 && rfmv_seq_clip_has(m, SEQ_CLIP(0, 1)));
    step(m, 3, 1), press(m, MR_CC_DELETE), step(m, 3, 0);   /* (with a step held: nothing) */
    CHECK(nnotes_clip(m, SEQ_CLIP(0, 1)) == 4 + 1);
    CHECK(stuck() == 0);
}

/* (2026-11-26, Move's manual 14.2.3 "Deleting Automation": "hold the Delete button and tap the respective encoder")
 * a firmware track: Delete held + a knob touched (no step held): that knob's CC locks on every step of the clip, the
 * notes and the other knobs' locks kept, one undo step ("Cleared" "CC n", said); again: "No Automation"; the TRIG page:
 * the knob's trig; the volume knob: nothing. (the owner's) a step held, a knob touched, then Delete: that step's lock
 * only, the knob's popup tagged "Lock Cleared", its own undo step; a plain Delete with a step held: nothing */
/* (2026-11-26, the owner's "a clear locked / not-locked language") a firmware track's CC knob with a step held: locked
 * there, the value and a padlock; not, the track's own value hollow (no padlock, a part of the locked one's pixels at
 * the same value); no step held: plain; cleared (step + knob + Delete): hollow at once, no tag */
static void test_lock_padlock(void)
{
    static uint8_t a[MR_SCREEN_BYTES], b[MR_SCREEN_BYTES], c[MR_SCREEN_BYTES];
    rfm_move_t *m = &M;
    fresh(m);
    pad(m, 0, 100), tap_step(m, 0), tap_step(m, 4), pad(m, 0, 0);
    raw(m, 0x90, 2, 127), rfm_move_screen(m, NULL, a), raw(m, 0x80, 2, 0), rest(m);
    CHECK(m->pop == POP_CC && !scr_padlock(a));
    step(m, 4, 1), raw(m, 0x90, 2, 127), rfm_move_screen(m, NULL, b);
    CHECK(!scr_padlock(b) && memcmp(a, b, sizeof a));   /* (not locked: hollow) */
    knob(m, 2, 1), knob(m, 2, -1), rfm_move_screen(m, NULL, c);   /* (locked at the track's value) */
    CHECK(rfmv_seq_lock_get(m, 0, 4, m->s.cc[m->s.bank][2]) >= 0 && scr_padlock_at(c) && scr_subset(b, c, MR_SCREEN_BYTES));
    press(m, MR_CC_DELETE), rfm_move_screen(m, NULL, c);
    CHECK(rfmv_seq_lock_get(m, 0, 4, m->s.cc[m->s.bank][2]) < 0 && !scr_padlock(c) && !memcmp(b, c, sizeof b));
    raw(m, 0x80, 2, 0), step(m, 4, 0), rest(m);
}
static void test_auto_clear(void)
{
    static rfm_move_lock_t before[RFM_MOVE_SEQ_LOCKS];
    rfm_move_t *m = &M;
    const char *a, *b;
    int icon, cc, cc3, nb, nn, lo;
    fresh(m);
    rfm_move_set_speech_default(m, RFM_MOVE_SPEECH_ON), rfm_move_set_speech(m, 1);
    cc = m->s.cc[m->s.bank][2], cc3 = m->s.cc[m->s.bank][3];
    pad(m, 0, 100), tap_step(m, 0), tap_step(m, 4), pad(m, 0, 0);
    step(m, 0, 1), knob(m, 2, 5), step(m, 0, 0);
    step(m, 4, 1), knob(m, 2, -5), knob(m, 3, 7), step(m, 4, 0);
    step(m, 9, 1), knob(m, 2, 9), step(m, 9, 0);       /* (a lock on a step without notes too) */
    m->seq.trig = 1;
    step(m, 4, 1), knob(m, 2, -10), step(m, 4, 0);      /* (TRIG: Chance on step 5) */
    m->seq.trig = 0;
    CHECK(rfmv_seq_lock_get(m, 0, 0, cc) >= 0 && rfmv_seq_lock_get(m, 0, 4, cc) >= 0 && rfmv_seq_lock_get(m, 0, 9, cc) >= 0 &&
          rfmv_seq_lock_get(m, 0, 4, cc3) >= 0 && rfmv_seq_lock_get(m, 0, 4, RFM_MOVE_TRIG_CHANCE) >= 0);
    nb = m->seq.nlocks, nn = m->seq.nnotes;
    memcpy(before, m->seq.locks, sizeof before);
    said[0] = 0;
    button(m, MR_CC_DELETE, 1), raw(m, 0x90, 2, 127);  /* Delete held, knob 3 touched */
    CHECK(rfmv_seq_lock_get(m, 0, 0, cc) < 0 && rfmv_seq_lock_get(m, 0, 4, cc) < 0 && rfmv_seq_lock_get(m, 0, 9, cc) < 0);
    CHECK(rfmv_seq_lock_get(m, 0, 4, cc3) >= 0 && rfmv_seq_lock_get(m, 0, 4, RFM_MOVE_TRIG_CHANCE) >= 0 &&
          m->seq.nlocks == nb - 3 && m->seq.nnotes == nn);
    CHECK(rfmv_seq_msg_info(m, &a, &b, &icon) == SEQ_MSG_AUTOCLR && !strcmp(a, "Cleared"));
    {
        char w[24];
        snprintf(w, sizeof w, "CC %d", cc);
        CHECKF(!strcmp(b, w), "msg %s %s", a, b);
        raw(m, 0x80, 2, 0), button(m, MR_CC_DELETE, 0);
        adv(m, 256);
        snprintf(w, sizeof w, "Cleared CC %d", cc);
        CHECKF(strstr(said, w) != NULL && !strstr(said, "Delete:"), "said %s", said);
    }
    rest(m);
    button(m, MR_CC_DELETE, 1), raw(m, 0x90, 2, 127), raw(m, 0x80, 2, 0), button(m, MR_CC_DELETE, 0);
    CHECK(rfmv_seq_msg_info(m, &a, &b, &icon) == SEQ_MSG_NOAUTO && !strcmp(a, "No") && !strcmp(b, "Automation"));
    press(m, MR_CC_UNDO);                               /* one undo step: every lock back */
    CHECK(m->seq.nlocks == nb && !memcmp(m->seq.locks, before, (size_t)nb * sizeof before[0]));
    m->seq.trig = 1;                                    /* the TRIG page: knob 3, Chance */
    button(m, MR_CC_DELETE, 1), raw(m, 0x90, 2, 127), raw(m, 0x80, 2, 0), button(m, MR_CC_DELETE, 0);
    CHECK(rfmv_seq_lock_get(m, 0, 4, RFM_MOVE_TRIG_CHANCE) < 0 && rfmv_seq_lock_get(m, 0, 4, cc) >= 0 &&
          rfmv_seq_msg_info(m, &a, &b, &icon) == SEQ_MSG_AUTOCLR && !strcmp(b, "Chance"));
    press(m, MR_CC_UNDO);
    m->seq.trig = 0;
    CHECK(m->seq.nlocks == nb && !memcmp(m->seq.locks, before, (size_t)nb * sizeof before[0]));
    rest(m), m->seq.msg = 0;
    button(m, MR_CC_DELETE, 1), raw(m, 0x90, 8, 127), raw(m, 0x80, 8, 0), button(m, MR_CC_DELETE, 0);
    CHECK(m->seq.nlocks == nb && m->seq.msg != SEQ_MSG_AUTOCLR && m->seq.msg != SEQ_MSG_NOAUTO);   /* (volume: nothing) */
    /* (the owner's) a step held, a knob touched, Delete: that step's lock only */
    said[0] = 0;
    step(m, 4, 1), raw(m, 0x90, 2, 127), raw(m, 0x80, 2, 0), press(m, MR_CC_DELETE);
    CHECK(rfmv_seq_lock_get(m, 0, 4, cc) < 0 && rfmv_seq_lock_get(m, 0, 0, cc) >= 0 && rfmv_seq_lock_get(m, 0, 9, cc) >= 0 &&
          rfmv_seq_lock_get(m, 0, 4, cc3) >= 0);
    CHECK(m->pop == POP_CC && m->pop_i == 2 && rfmv_seq_lkc_tag(m, 2) && !strcmp(rfmv_seq_lkc_tag(m, 2), "Lock Cleared"));
    step(m, 4, 0), adv(m, 256);
    {
        char w[32];
        snprintf(w, sizeof w, "Lock cleared, CC %d", cc);
        CHECKF(strstr(said, w) != NULL, "said %s", said);
    }
    CHECK(m->seq.nnotes == nn && rfmv_seq_range(m, 0, 4, &lo) > lo);   /* (the step's release: its notes kept) */
    press(m, MR_CC_UNDO);
    CHECK(m->seq.nlocks == nb && !memcmp(m->seq.locks, before, (size_t)nb * sizeof before[0]));
    /* (the owner's 2026-11-26) the other order for the whole clip: the knob touched, then Delete pressed (no step) */
    raw(m, 0x90, 2, 127), press(m, MR_CC_DELETE), raw(m, 0x80, 2, 0), adv(m, 256);
    {
        int s, left = 0;
        for (s = 0; s < 16; s++)
            left += rfmv_seq_lock_get(m, 0, s, cc) >= 0;
        CHECKF(!left && m->seq.nnotes == nn, "knob then Delete: %d locks of cc %d left", left, cc);
    }
    press(m, MR_CC_UNDO);
    CHECK(m->seq.nlocks == nb && !memcmp(m->seq.locks, before, (size_t)nb * sizeof before[0]));
    /* (the owner's 2026-11-26: the knob still touched when Delete is pressed, no turn) */
    step(m, 4, 1), raw(m, 0x90, 2, 127), press(m, MR_CC_DELETE), raw(m, 0x80, 2, 0), step(m, 4, 0), adv(m, 256);
    CHECKF(rfmv_seq_lock_get(m, 0, 4, cc) < 0 && rfmv_seq_lock_get(m, 0, 0, cc) >= 0, "still touched: lock %d",
           rfmv_seq_lock_get(m, 0, 4, cc));
    press(m, MR_CC_UNDO);
    CHECK(m->seq.nlocks == nb && !memcmp(m->seq.locks, before, (size_t)nb * sizeof before[0]));
    step(m, 0, 1), press(m, MR_CC_DELETE), step(m, 0, 0);   /* (no knob touched in the hold: nothing) */
    CHECK(m->seq.nlocks == nb && m->seq.nnotes == nn);
    step(m, 0, 1), button(m, MR_CC_DELETE, 1), knob(m, 2, 1), button(m, MR_CC_DELETE, 0), step(m, 0, 0);
    CHECK(rfmv_seq_lock_get(m, 0, 0, cc) < 0 && m->seq.nnotes == nn);   /* (the other order kept) */
    rfm_move_set_speech(m, 0);
    adv(m, RATE);                                       /* (the held steps' previews end) */
    CHECK(stuck() == 0);
}

/* ================================================================ scale and root on the Move === */
static void test_scale_root(void)
{
    rfm_move_t *m = &M;
    int i;
    fresh(m);
    /* (0.9.0) Track 1 held: the merged menu; pad 24 the FM-1 layout, pad 26 the Scale layout (= the sequencer) */
    track(m, 0, 1);
    pad(m, 24, 100), pad(m, 24, 0);
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1 && m->s.slot[0].lay == RFM_MOVE_LAY_FM1);
    jog(m, 2);                                          /* the FM-1 layout: the project's key (root D) */
    CHECK(m->seq.root == 2);
    jog(m, -2);
    pad(m, 26, 100), pad(m, 26, 0);                     /* top row, pad 3: the Scale layout: the sequencer, track 1 */
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->s.slot[0].lay == RFM_MOVE_LAY_SCALE &&
          m->s.layout == RFM_MOVE_LAYOUT_SCALE && m->seq.tr[0].layout == RFM_MOVE_LAYOUT_SCALE && m->seq.sel_track == 0);
    clear();
    jog(m, 2);                                          /* root D */
    pad(m, 17, 100), pad(m, 17, 0);                     /* row 2, column 2: minor */
    CHECK(m->s.root == 2 && m->s.scale == RFM_MOVE_SCALE_MINOR && count_midi(0x90, -1) == 0);
    CHECK(m->seq.root == 2 && m->seq.scale == RFM_MOVE_SCALE_MINOR);   /* (a GLOBAL track: the project's key too) */
    jog(m, -3);
    CHECK(m->s.root == 11);
    jog(m, 1);
    pad(m, 22, 100), pad(m, 22, 0);                     /* column 7: harmonic minor */
    CHECK(m->s.root == 0 && m->s.scale == RFM_MOVE_SCALE_HARM_MINOR);
    pad(m, 27, 100), pad(m, 27, 0);                     /* row 1 still picks the layout: Chroma */
    CHECK(m->s.layout == RFM_MOVE_LAYOUT_CHROMATIC && m->s.slot[0].lay == RFM_MOVE_LAY_CHROMA &&
          m->seq.tr[0].layout == RFM_MOVE_LAYOUT_CHROMATIC);
    pad(m, 26, 100), pad(m, 26, 0);
    track(m, 0, 0);
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->s.layout == RFM_MOVE_LAYOUT_SCALE);
    CHECK(rfm_move_pad_note(&m->s, 0) == 48 && rfm_move_pad_note(&m->s, 2) == 51 && rfm_move_pad_note(&m->s, 6) == 59);
    for (i = 0; i < RFM_MOVE_NSCALES; i++)
        CHECK(strcmp(rfm_move_scale_name(i), "?") != 0);
    CHECK(!strcmp(rfm_move_scale_name(RFM_MOVE_SCALE_BLUES), "BLUES"));
    /* the pads: the track's channel, in that key */
    clear();
    pad(m, 2, 100), pad(m, 2, 0);
    CHECK(find_midi(0x90, 51, 100, NULL) && stuck() == 0);
    press(m, MR_CC_BACK);                               /* (0.9.0: Back with nothing open: nothing) */
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->s.root == 0 && m->s.scale == RFM_MOVE_SCALE_HARM_MINOR);
    /* (0.9.0) MIDI mode is never entered: the API's MIDI (or CONTROL) is the slot's note layout, the sequencer */
    rfm_move_set_mode(m, RFM_MOVE_MODE_MIDI);
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->s.slot[0].lay == RFM_MOVE_LAY_SCALE);
    rfm_move_set_mode(m, RFM_MOVE_MODE_FM1);
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1 && m->s.slot[0].lay == RFM_MOVE_LAY_FM1);
    rfm_move_set_mode(m, RFM_MOVE_MODE_CONTROL);
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->s.slot[0].lay == RFM_MOVE_LAY_SCALE);
    /* the settings image keeps scales 6 and 7 */
    {
        uint8_t img[RFM_MOVE_SETTINGS_BYTES];
        rfm_move_settings_t s;
        m->s.scale = RFM_MOVE_SCALE_BLUES;
        rfm_move_save(&m->s, img);
        CHECK(rfm_move_load(&s, img, sizeof img) == 0 && s.scale == RFM_MOVE_SCALE_BLUES);
    }
}

/* ================================================================ projects === */
static void rich_project(rfm_move_t *m, uint32_t seed)
{
    int i;
    for (i = 0; i < 600; i++) {
        seed = seed * 1103515245u + 12345u;
        rfmv_seq_note_put(m, (int)(seed >> 8) % 256, (int)(seed >> 3) % 256, (int)(seed >> 16) % 128,
                          1 + (int)(seed >> 20) % 127, 1 + (int)(seed >> 9) % 400, (int)(seed >> 24) % 24 - 12);
        if (i % 3 == 0)
            rfmv_seq_lock_set(m, (int)(seed >> 11) % 256, (int)(seed >> 5) % 256, (int)(seed >> 17) % 128, (int)(seed >> 1) % 128);
    }
    for (i = 0; i < 16; i++) {
        m->seq.tr[i].ch = (uint8_t)(15 - i), m->seq.tr[i].mute = (uint8_t)(i & 1);
        m->seq.tr[i].active = (int8_t)(i % 3 == 0 ? -1 : i), m->seq.tr[i].sel = (int8_t)(i / 2);
        m->seq.len[i * 16 + 3] = (uint16_t)(i * 16 + 7);
    }
    m->seq.bpm10 = 1375, m->seq.clock_mode = RFM_MOVE_CLOCK_EXTERNAL, m->seq.sel_track = 9;
}
static int same_project(const rfm_move_seq_t *a, const rfm_move_seq_t *b)
{
    int i;
    if (a->bpm10 != b->bpm10 || a->clock_mode != b->clock_mode ||
        a->sel_track != b->sel_track || a->nnotes != b->nnotes || a->nlocks != b->nlocks ||
        memcmp(a->len, b->len, sizeof a->len) || memcmp(a->notes, b->notes, a->nnotes * sizeof a->notes[0]) ||
        memcmp(a->locks, b->locks, a->nlocks * sizeof a->locks[0]))
        return 0;
    for (i = 0; i < 16; i++)
        if (a->tr[i].ch != b->tr[i].ch || a->tr[i].mute != b->tr[i].mute || a->tr[i].active != b->tr[i].active ||
            a->tr[i].sel != b->tr[i].sel)
            return 0;
    return 1;
}
/* the invariants a loaded project keeps */
static int sane(const rfm_move_t *m)
{
    const rfm_move_seq_t *q = &m->seq;
    int i;
    if (q->nnotes > RFM_MOVE_SEQ_NOTES || q->nlocks > RFM_MOVE_SEQ_LOCKS || q->bpm10 < RFM_MOVE_SEQ_BPM10_MIN ||
        q->bpm10 > RFM_MOVE_SEQ_BPM10_MAX || q->sel_track > 15)
        return 0;
    for (i = 0; i < q->nnotes; i++) {
        const rfm_move_note_t *n = &q->notes[i];
        if (n->note > 127 || !n->vel || n->vel > 127 || n->micro < -12 || n->micro > 11 || !n->len ||
            n->len > 256 * 24)
            return 0;
        if (i && ((uint32_t)n[-1].clip << 16 | n[-1].step << 8 | n[-1].note) >= ((uint32_t)n->clip << 16 | n->step << 8 | n->note))
            return 0;
    }
    for (i = 0; i < 256; i++)
        if (q->len[i] < 1 || q->len[i] > 256)
            return 0;
    for (i = 0; i < 16; i++)
        if (q->tr[i].ch > 15 || q->tr[i].active < -1 || q->tr[i].active > 15 || q->tr[i].sel < 0 || q->tr[i].sel > 15)
            return 0;
    return 1;
}
static uint32_t fnv32(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u, i;
    for (i = 0; i < n; i++)
        h = (h ^ p[i]) * 16777619u;
    return h;
}
static void refnv(uint8_t *b, uint32_t n)
{
    const uint32_t h = fnv32(b, n - 4);
    b[n - 4] = (uint8_t)h, b[n - 3] = (uint8_t)(h >> 8), b[n - 2] = (uint8_t)(h >> 16), b[n - 1] = (uint8_t)(h >> 24);
}
static uint32_t rng = 2463534242u;
static uint32_t xs(void) { rng ^= rng << 13, rng ^= rng >> 17, rng ^= rng << 5; return rng; }

static void test_blob(void)
{
    static uint8_t a[RFM_MOVE_PROJECT_MAX], b[RFM_MOVE_PROJECT_MAX], junk[RFM_MOVE_PROJECT_MAX + 64];
    rfm_move_t *m = &M, *m2 = &M2;
    int n, n2, i, ok = 0, bad = 0, iter;
    fresh(m);
    CHECK(rfm_move_project_save(m, a, sizeof a) == RFM_MOVE_PROJECT_FIXED);   /* an empty project: 608 bytes */
    rich_project(m, 7);
    n = rfm_move_project_save(m, a, sizeof a);
    CHECK(n == RFM_MOVE_PROJECT_FIXED + m->seq.nnotes * 8 + m->seq.nlocks * 4 && n < 8000 + 720 + RFM_MOVE_KIT_BYTES + RFM_MOVE_LOOP_BYTES + m->seq.nnotes);   /* (0.5.0: 720 more FX values;
                                                         * stage 3a: the kit) */
    printf("blob: empty %d bytes, %d notes + %d locks %d bytes, worst case %d\n", RFM_MOVE_PROJECT_FIXED,
           m->seq.nnotes, m->seq.nlocks, n, RFM_MOVE_PROJECT_MAX);
    CHECK(rfm_move_project_save(m, a, (uint32_t)n - 1) == -1);
    CHECK(memcmp(a, "RMSQ", 4) == 0 && a[4] == RFM_MOVE_PROJECT_VERSION);
    CHECK(rfm_move_project_check(a, (uint32_t)n) == 0);
    rfm_move_init(m2, NULL, on_act, NULL);
    CHECK(rfm_move_project_load(m2, 4, a, (uint32_t)n) == 0 && same_project(&m->seq, &m2->seq) && sane(m2));
    CHECK(rfm_move_project_slot(m2) == 4 && (m2->seq.proj_used >> 4 & 1));
    n2 = rfm_move_project_save(m2, b, sizeof b);
    CHECK(n2 == n && !memcmp(a, b, (size_t)n));
    /* the worst case fits RFM_MOVE_PROJECT_MAX and stays under 64 KB */
    CHECK(RFM_MOVE_PROJECT_MAX < 65536);
    /* invalid blobs: nothing changes */
    CHECK(rfm_move_project_load(m2, 5, a, (uint32_t)n - 1) < 0 && same_project(&m->seq, &m2->seq) &&
          rfm_move_project_slot(m2) == 4);
    memcpy(b, a, (size_t)n), b[4] = RFM_MOVE_PROJECT_VERSION + 1;
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -2);
    memcpy(b, a, (size_t)n), b[100] ^= 1;
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -5);
    memcpy(b, a, (size_t)n), b[OFF_TEST_NOTE0 + 3] = 0, refnv(b, (uint32_t)n);   /* velocity 0 */
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -7);
    memcpy(b, a, (size_t)n), b[24] = 16, refnv(b, (uint32_t)n);                 /* channel 17 */
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -6);
    memcpy(b, a, (size_t)n), b[OFF_TEST_NOTE0 + 8] = b[OFF_TEST_NOTE0], b[OFF_TEST_NOTE0 + 9] = b[OFF_TEST_NOTE0 + 1],
        b[OFF_TEST_NOTE0 + 10] = b[OFF_TEST_NOTE0 + 2], refnv(b, (uint32_t)n);   /* a duplicate key (version 16: 8 bytes a
                                                         * note) */
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -7);
    CHECK(rfm_move_project_check(NULL, 100) < 0 && rfm_move_project_check(a, 0) < 0);
    /* truncated at every length: never valid, never read past n (ASan watches a copy of exactly n bytes) */
    for (i = 0; i < n; i++) {
        uint8_t *t = malloc((size_t)i + 1);
        memcpy(t, a, (size_t)i);
        bad += rfm_move_project_check(t, (uint32_t)i) == 0;
        bad += rfm_move_project_load(m2, 1, t, (uint32_t)i) == 0 && i > 0;
        free(t);
    }
    CHECK(bad == 0);
    /* random bytes, random lengths */
    for (iter = 0; iter < 3000; iter++) {
        const uint32_t len = xs() % (sizeof junk);
        uint8_t *t = malloc(len ? len : 1);
        for (i = 0; i < (int)len; i++)
            t[i] = (uint8_t)xs();
        if (len >= 5 && (iter & 1))
            memcpy(t, "RMSQ\001", 5);
        if (rfm_move_project_load(m2, 2, t, len) == 0)
            ok++;
        free(t);
    }
    CHECK(sane(m2));
    /* mutations of a real blob with the check fixed up: whatever loads is sane and saves back valid */
    for (iter = 0; iter < 20000; iter++) {
        const int k = 1 + (int)(xs() % 4);
        uint32_t len = (uint32_t)n;
        uint8_t *t;
        memcpy(b, a, (size_t)n);
        for (i = 0; i < k; i++) {
            const uint32_t pos = xs() % (uint32_t)n;
            switch (xs() % 4) {
            case 0: b[pos] = (uint8_t)xs(); break;
            case 1: b[pos] ^= (uint8_t)(1u << (xs() % 8)); break;
            case 2: b[pos] = (uint8_t)(b[pos] + 1); break;
            default: len = 600 + xs() % ((uint32_t)n - 600); break;   /* (counts disagree with the length) */
            }
        }
        if (len >= 8)
            refnv(b, len);
        t = malloc(len);
        memcpy(t, b, len);
        if (rfm_move_project_load(m2, 3, t, len) == 0) {
            const int sn = rfm_move_project_save(m2, junk, sizeof junk);
            ok++;
            if (!sane(m2) || sn < 0 || rfm_move_project_check(junk, (uint32_t)sn) != 0)
                bad++;
        }
        free(t);
    }
    printf("fuzz: %d loads accepted, %d bad\n", ok, bad);
    CHECK(bad == 0 && ok > 0);
}

static void test_project_grid(void)
{
    rfm_move_t *m = &M;
    int i;
    fresh(m);
    memset(store_n, 0, sizeof store_n);
    answer_m = m, answer_sync = 1;
    CHECK(rfm_move_project_slot(m) == 0 && m->seq.proj_used == 0);
    /* Shift + step 1: projects mode (a mode of its own: the current one again changes nothing, it stays) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.projects == 1);
    pad(m, 24, 100), pad(m, 24, 0);                     /* top left = project 1 = current */
    CHECK(m->seq.projects == 1 && nsave == 1 && rfm_move_project_slot(m) == 0);   /* (0.14.0: its click saves it) */
    press(m, MR_CC_MENU);                               /* (Menu leaves it, as Back) */
    CHECK(m->seq.projects == 0 && m->seq.view == 0);
    /* some notes; then project 2 (empty): project 1 saved, project 2 new and saved */
    pad(m, 0, 100), pad(m, 0, 0);
    tap_step(m, 0), tap_step(m, 6);
    CHECK(m->seq.dirty);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
    pad(m, 25, 100), pad(m, 25, 0);
    CHECK(nsave == 3 && store_n[0] > 0 && store_n[1] == RFM_MOVE_PROJECT_FIXED && rfm_move_project_slot(m) == 1);
    CHECK(m->seq.nnotes == 0 && m->seq.projects == 1 && m->seq.proj_used == 3 && !m->seq.dirty);
    press(m, MR_CC_BACK);
    /* project 1 again: saved, then a LOAD the host answers at once (inside the callback) */
    rfmv_seq_note_put(m, 0, 3, 70, 100, 24, 0);
    nsave = 0;
    button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
    pad(m, 24, 100), pad(m, 24, 0);
    CHECK(nsave == 1 && nload == 1 && last_slot == 0 && rfm_move_project_slot(m) == 0);
    CHECK(m->seq.nnotes == 2 && rfmv_seq_find(m, 0, 6, 48) >= 0 && m->seq.projects == 1);
    press(m, MR_CC_BACK);
    /* a later answer (async): the pad blinks meanwhile, other pads wait */
    answer_sync = 0;
    button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
    pad(m, 25, 100), pad(m, 25, 0);
    CHECK(m->seq.proj_pending == 1 && rfm_move_project_slot(m) == 0 && nload == 2);
    pad(m, 26, 100), pad(m, 26, 0);
    CHECK(m->seq.proj_pending == 1 && nload == 2);
    CHECK(rfm_move_project_load(m, 1, store[1], store_n[1]) == 0 && rfm_move_project_slot(m) == 1);
    CHECK(rfmv_seq_find(m, 0, 3, 70) >= 0);
    press(m, MR_CC_BACK);
    /* a load that fails: nothing changes, the message says so */
    {
        static uint8_t bogus[700];
        memset(bogus, 0xAB, sizeof bogus);
        CHECK(rfm_move_project_load(m, 5, bogus, sizeof bogus) < 0 && rfm_move_project_slot(m) == 1 &&
              m->seq.msg == SEQ_MSG_LOADFAIL && rfmv_seq_find(m, 0, 3, 70) >= 0);
    }
    /* Delete + a project: cut (into the host's buffer, gone at once: an X); Delete + an empty slot: pasted there */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
    button(m, MR_CC_DELETE, 1);
    pad(m, 24, 100), pad(m, 24, 0);                     /* project 1 */
    CHECK(ncut == 1 && store_n[0] == 0 && !(m->seq.proj_used & 1) && m->seq.pbuf_kind == 2 && m->seq.pbuf_src == 0);
    pad(m, 27, 100), pad(m, 27, 0);                     /* project 4 (empty): pasted */
    CHECK(npaste == 1 && store_n[3] > 0 && (m->seq.proj_used & 8) && m->seq.pbuf_kind == 0);
    button(m, MR_CC_DELETE, 0);
    /* Copy + a project: copied (dashed); Copy + an empty slot: pasted (again and again) */
    button(m, MR_CC_COPY, 1);
    pad(m, 27, 100), pad(m, 27, 0), pad(m, 28, 100), pad(m, 28, 0), pad(m, 29, 100), pad(m, 29, 0);
    CHECK(npaste == 3 && store_n[4] == store_n[3] && store_n[5] == store_n[3] && m->seq.pbuf_kind == 1);
    button(m, MR_CC_COPY, 0);
    /* the open one cut: saved first, then cut; an empty project there */
    button(m, MR_CC_DELETE, 1), pad(m, 25, 100), pad(m, 25, 0), button(m, MR_CC_DELETE, 0);
    CHECK(ncut == 2 && rfm_move_project_slot(m) == 1 && m->seq.nnotes == 0 && !(m->seq.proj_used & 2) && pbuf_n > 0);
    /* a pad held + knob 1: its colour (one every few ticks), to the store's blob too */
    pad(m, 27, 100);
    knob(m, 0, RFM_MOVE_LIST_TICKS * 2);
    CHECK(ncolor == 1 && store[3][18] == 3 * 0 + 4 + 2 && m->seq.info[3].color == 6);   /* (slot 4's own colour 4, +2) */
    pad(m, 27, 0);
    CHECK(rfm_move_project_check(store[3], store_n[3]) == 0);
    /* everything else does nothing here: steps, the jog, the other knobs */
    clear();
    tap_step(m, 3), jog(m, 1), knob(m, 2, 5);
    CHECK(nact == 0 && m->seq.projects);
    press(m, MR_CC_BACK);                               /* Back leaves projects mode */
    CHECK(m->seq.projects == 0 && m->s.mode == RFM_MOVE_MODE_SEQ);
    m->seq.pbuf_kind = 0;
    /* the host's directory */
    rfm_move_project_dir(m, 0x80000001u);
    CHECK(m->seq.proj_used == 0x80000001u);
    /* autosave: 2 s after the last edit, once */
    nsave = 0;
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    adv(m, RATE * 19 / 10);
    CHECK(nsave == 0);
    rfmv_seq_note_put(m, 0, 1, 60, 100, 24, 0);
    adv(m, RATE * 19 / 10);
    CHECK(nsave == 0);
    adv(m, RATE * 2 / 10);
    CHECK(nsave == 1 && last_slot == 1 && !m->seq.dirty);
    adv(m, RATE * 5);
    CHECK(nsave == 1);
    /* flush: now, if changed */
    rfm_move_project_flush(m);
    CHECK(nsave == 1);
    rfm_move_seq_set_bpm(m, 1000);
    rfm_move_project_flush(m);
    CHECK(nsave == 2);
    /* LEDs of the grid: current, used, empty */
    for (i = 0; i < 1; i++) {
        rfm_move_led_t out[RFM_MOVE_NLEDS];
        int n, j, cur = 0, used = 0;
        button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
        rfm_move_leds_invalidate(m);
        n = rfm_move_leds(m, out, RFM_MOVE_NLEDS);
        for (j = 0; j < n; j++) {
            if (!out[j].cc && out[j].number == MR_NOTE_PAD0 + 25)   /* slot 2, the open one: (0.14.0) white */
                cur = out[j].r == out[j].g && out[j].g == out[j].b && out[j].r > 80;
            if (!out[j].cc && out[j].number == MR_NOTE_PAD0 + 7)   /* slot 32 (used, bottom right): its colour, dim */
                used = out[j].r == 59 && out[j].g == 59 && out[j].b == 59;
        }
        CHECK(cur && used);
        press(m, MR_CC_BACK);
    }
    answer_m = NULL;
}

/* ================================================================ LEDs, screens === */
static uint32_t fnv(const uint8_t *p, int n) { return fnv32(p, (uint32_t)n); }
static void write_pbm(const char *path, const uint8_t *packed)
{
    FILE *f = fopen(path, "w");
    int x, y;
    if (!f)
        return;
    fprintf(f, "P1\n128 64\n");
    for (y = 0; y < 64; y++) {
        for (x = 0; x < 128; x++)
            fputc(packed[(y >> 3) * 128 + x] >> (y & 7) & 1 ? '1' : '0', f);
        fputc('\n', f);
    }
    fclose(f);
}

#define GOLD_TRACK 0xa1088f61u
#define GOLD_STEP 0x7923b304u
#define GOLD_SESSION 0x1d49a265u
#define GOLD_PROJECTS 0x5204a535u
#define GOLD_PROJECT 0xb8a42ba8u
#define GOLD_TRACKS 0x24dac365u                     /* (0.9.0: the merged menu, "FM-1" "Track 3" "selected") */
#define GOLD_COUNT 0x8e572804u
#define GOLD_MSG 0x418461a1u
static int px_at(const uint8_t *packed, int x, int y) { return packed[(y >> 3) * 128 + x] >> (y & 7) & 1; }
static void gold(const char *name, const uint8_t *out, uint32_t want)
{
    char path[64];
    const uint32_t h = fnv(out, MR_SCREEN_BYTES);
    snprintf(path, sizeof path, "move_seq_%s.pbm", name);
    write_pbm(path, out);
    printf("screen seq %s: %08x\n", name, h);
    CHECKF(want == 0 || h == want, "%s %08x, golden %08x", name, h, want);
}

/* the pads as the Move shows them (8 x 4, top row first), for a look at the held step's colours */
static void write_ppm_pads(const char *path, int pads[32][3])
{
    FILE *f = fopen(path, "w");
    int x, y;
    if (!f)
        return;
    fprintf(f, "P3\n%d %d\n255\n", 8 * 24, 4 * 24);
    for (y = 0; y < 4 * 24; y++)
        for (x = 0; x < 8 * 24; x++) {
            const int p = (3 - y / 24) * 8 + x / 24, edge = x % 24 < 2 || y % 24 < 2;
            fprintf(f, "%d %d %d\n", edge ? 20 : pads[p][0], edge ? 20 : pads[p][1], edge ? 20 : pads[p][2]);
        }
    fclose(f);
}

static void test_screens_leds(void)
{
    rfm_move_t *m = &M;
    uint8_t out[MR_SCREEN_BYTES];
    rfm_move_led_t leds[RFM_MOVE_NLEDS];
    int n, i, steps_lit = 0;
    fresh(m);
    rfm_move_init(m, NULL, on_act, NULL);
    rfm_move_set_slot_layout(m, 0, RFM_MOVE_LAY_SCALE);   /* (0.9.0: slot 0's note layout, the sequencer) */
    m->seq.trig = 0;                                    /* (the CC page, as the goldens were drawn) */
    /* track view: a C-E-G chord on step 1, notes on 5 and 9, playing at bar 1 step 6, step 1 held */
    pad(m, 0, 100), pad(m, 0, 0);
    tap_step(m, 4), tap_step(m, 8);
    pad(m, 0, 100), pad(m, 2, 100), pad(m, 4, 100);
    tap_step(m, 0);
    pad(m, 0, 0), pad(m, 2, 0), pad(m, 4, 0);
    rfmv_seq_lock_set(m, 0, 0, 16, 99);
    rfm_move_seq_play(m, 1);
    adv(m, 5 * FPS + 10);
    m->pop = POP_NONE;                                  /* (the taps' popups dismissed: the view at rest) */
    rfm_move_screen(m, NULL, out);
    CHECK(px_at(out, 64, 61) && px_at(out, 64, 63) && !px_at(out, 64, 58));  /* the strip: one page, thick */
    CHECK(px_at(out, 40, 7) && px_at(out, 40, 50) && !px_at(out, 41, 7));    /* the playhead: step 6 (+ 10 frames) */
    CHECK(px_at(out, 1, 8) && px_at(out, 1, 17) && px_at(out, 1, 29) && px_at(out, 33, 29));   /* C3 E3 G3 on step 1, C3
                                                         * on step 5 (rows of 4 px, centred) */
    gold("track", out, GOLD_TRACK);
    step(m, 0, 1);
    rfm_move_screen(m, NULL, out);
    CHECK(!rfmv_pop_up(m, POP_STEP) && !px_at(out, 6, 6));   /* (a press alone: no popup) */
    adv(m, RATE * RFM_MOVE_SEQ_HOLD_MS / 1000 + 128);  /* held: its popup */
    rfm_move_screen(m, NULL, out);
    CHECK(m->pop == POP_STEP && m->pop_i == 0 && px_at(out, 0, 52) && px_at(out, 0, 49) && lit(out) > 200);   /* (the
                                                         * names, the steps row, the held step marked) */
    gold("step", out, GOLD_STEP);
    /* the step LEDs (Move's): the held step in the track's colour, the playhead green, notes white, empty steps
     * the track's colour dim */
    rfm_move_leds_invalidate(m);
    n = rfm_move_leds(m, leds, RFM_MOVE_NLEDS);
    for (i = 0; i < n; i++)
        if (!leds[i].cc && leds[i].number >= MR_NOTE_STEP0 && leds[i].number < MR_NOTE_STEP0 + 16) {
            const int s = leds[i].number - MR_NOTE_STEP0;
            if (s == 0)
                CHECK(leds[i].r == 255 && leds[i].g == 42 && leds[i].b == 42);
            if (s == rfmv_seq_clip_pos(m, 0))
                CHECK(leds[i].r == 0 && leds[i].g == 255 && leds[i].b == 0);   /* the playhead */
            if (s == 4 || s == 8)
                CHECK(leds[i].r == 255 && leds[i].g == 255 && leds[i].b == 255);
            if (s == 1)
                CHECK(leds[i].r == 255 * 28 / 256 && leds[i].g == 42 * 28 / 256);
            steps_lit += leds[i].r || leds[i].g || leds[i].b;
        }
    CHECK(steps_lit == 16);
    /* the pads with step 1 held: C3 (the root), E3, G3 bright white; the rest their layout colours, dim (the
     * other roots dim red, in-scale notes dim white) */
    {
        int pads[32][3], k;
        memset(pads, 0, sizeof pads);
        for (i = 0; i < n; i++)
            if (!leds[i].cc && leds[i].number >= MR_NOTE_PAD0 && leds[i].number < MR_NOTE_PAD0 + 32)
                k = leds[i].number - MR_NOTE_PAD0, pads[k][0] = leds[i].r, pads[k][1] = leds[i].g, pads[k][2] = leds[i].b;
        CHECK(pads[0][0] == 255 && pads[0][1] == 255 && pads[0][2] == 255);   /* C3: the root, in the step */
        CHECK(pads[2][0] == 255 && pads[2][1] == 255 && pads[4][2] == 255);
        CHECK(pads[1][0] < 40 && pads[1][0] == pads[1][1]);                   /* D3: dim white */
        CHECK(pads[7][0] > pads[7][1] && pads[7][0] < 110);                    /* C4: a root not in the step, dim red */
        write_ppm_pads("move_seq_held_pads.ppm", pads);
    }
    step(m, 0, 0);
    /* session view: clips on tracks 1-3, one queued, one recording */
    rfmv_seq_note_put(m, SEQ_CLIP(1, 0), 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(1, 1), 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(2, 2), 0, 60, 100, 24, 0);
    rfmv_seq_launch(m, 2, 2);
    rfmv_seq_note_put(m, SEQ_CLIP(4, 5), 0, 60, 100, 24, 0);   /* track 5: muted, a clip in scene 6 */
    rfmv_seq_mute(m, 4, 1);
    m->seq.tr[5].grow = 2, rfmv_seq_launch(m, 5, 1);    /* track 6: to record into scene 2 at the bar */
    press(m, MR_CC_MENU);
    CHECK(rfmv_pop_up(m, POP_VIEW) && m->pop_i == 1);   /* (0.12.0: "Session" named a second) */
    m->pop = POP_NONE;
    rfm_move_screen(m, NULL, out);
    CHECK(px_at(out, 1, 0) && px_at(out, 14, 1) && !px_at(out, 17, 0));      /* track 1 selected */
    CHECK(px_at(out, 65, 1) && px_at(out, 66, 1) && !px_at(out, 67, 1) && !px_at(out, 65, 0));   /* track 5 muted: dashed */
    CHECK(px_at(out, 2, 5) && !px_at(out, 5, 7) && px_at(out, 4, 7));        /* track 1 scene 1: playing, a black triangle */
    CHECK(px_at(out, 0, 3) && px_at(out, 15, 17) && !px_at(out, 1, 4));      /* (0.9.2) .. and selected: framed, clear of it */
    CHECK(!px_at(out, 16, 18));                                              /* (track 2's clips: not framed) */
    CHECK(px_at(out, 17, 19) && !px_at(out, 20, 23));                        /* track 2 scene 2: content, outlined */
    CHECK(px_at(out, 55, 9) && !px_at(out, 54, 9));                          /* track 4 scene 1: empty, a dot */
    gold("session", out, GOLD_SESSION);
    rfm_move_leds_invalidate(m);
    n = rfm_move_leds(m, leds, RFM_MOVE_NLEDS);
    for (i = 0; i < n; i++) {
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 17)       /* track 2 scene 2: has content */
            CHECK(leds[i].r == 255 * 80 / 256 && leds[i].g == 128 * 80 / 256);   /* (0.10.0: its track's colour, dim) */
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 24)       /* track 1 scene 1: playing, selected: green,
                                                                       * white on the beat (0.10.0) */
            CHECK((leds[i].r == 255 && leds[i].g == 255 && leds[i].b == 255) || (leds[i].r == 0 && leds[i].g > 90 && leds[i].b == 0));
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 10)       /* track 3 scene 3: queued: green (blinking) */
            CHECK(leds[i].r == 0 && leds[i].g > 0);
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 25)       /* track 2 scene 1: playing: green (0.10.0) */
            CHECK(leds[i].r == 0 && leds[i].g > 90 && leds[i].b == 0);
        if (leds[i].cc && leds[i].number == MR_CC_PLAY)
            CHECK(leds[i].g == 255 && leds[i].r == 0);
        if (leds[i].cc && leds[i].number == MR_CC_MENU)
            CHECK(!leds[i].rgb && leds[i].r == 127);
    }
    /* the project grid */
    rfm_move_seq_play(m, 0);
    {   /* projects 3 and 14 stored: this one (step 1's chord kept by its hold: 5 notes on track 1, 2 on track 2,
         * 5 clips) and a smaller one; their bars come from the blobs (rfm_move_project_info), the current one's live */
        static uint8_t blob[RFM_MOVE_PROJECT_MAX];
        int nb = rfm_move_project_save(m, blob, sizeof blob);
        CHECK(nb > 0 && rfm_move_project_info(m, 2, blob, (uint32_t)nb) == 0);
        CHECK(m->seq.info[2].ok && m->seq.info[2].notes[0] == 5 && m->seq.info[2].notes[1] == 2 && m->seq.info[2].clips == 5);
        CHECK(m->seq.info[2].bpm10 == 1200);
        rfmv_seq_clip_clear(m, SEQ_CLIP(4, 5));
        nb = rfm_move_project_save(m, blob, sizeof blob);
        blob[nb - 1] ^= 1;
        CHECK(rfm_move_project_info(m, 13, blob, (uint32_t)nb) < 0 && !m->seq.info[13].ok);   /* (a broken blob) */
        blob[nb - 1] ^= 1;
        CHECK(rfm_move_project_info(m, 13, blob, (uint32_t)nb) == 0);
        rfm_move_project_dir(m, 0x0000f00du);
        button(m, MR_CC_SHIFT, 1), tap_step(m, 0), button(m, MR_CC_SHIFT, 0);
        CHECK(m->pop == POP_MODE && m->pop_i == 20);    /* (Move's set icon over "Projects", a second) */
        m->pop = POP_NONE;
        rfm_move_screen(m, NULL, out);
        CHECK(px_at(out, 1, 1) && px_at(out, 7, 7) && !px_at(out, 4, 10));      /* 1: current, filled, black bars */
        CHECK(px_at(out, 23, 7) && px_at(out, 24, 8) && !px_at(out, 25, 7));    /* 2: empty, a dot */
        CHECK(px_at(out, 33, 1) && !px_at(out, 34, 2) && px_at(out, 36, 11));    /* 3: saved, outlined, bars */
        CHECK(px_at(out, 49, 1) && !px_at(out, 52, 11));                        /* 4: saved, not known: no bars */
        gold("projects", out, GOLD_PROJECTS);
        /* project 3's pad held (pad 26: top row, third): its popup while it loads (the host has not answered) */
        pad(m, 26, 100);
        rfm_move_screen(m, NULL, out);
        CHECK(m->pop == POP_PROJ && m->pop_i == 2 && m->seq.proj_pending < 0 && lit(out) > 60);   /* (0.14.0: info, no load) */
        gold("project", out, GOLD_PROJECT);
        CHECK(rfm_move_project_load(m, 2, blob, (uint32_t)nb) == 0);
        adv(m, RATE * 2);
        rfm_move_screen(m, NULL, out);
        CHECK(lit(out) > 60);                        /* held: up */
        pad(m, 26, 0);
        adv(m, RATE * RFM_MOVE_POPUP_MS / 1000);
        rfm_move_screen(m, NULL, out);
        CHECK(!px_at(out, 2, 2) && m->seq.projects);    /* gone a second after; projects mode stays (Back leaves) */
        press(m, MR_CC_BACK);
    }
    /* (0.9.0) Track 1 held: the merged menu; a step: the track selected for slot 0 (FM-1 on top, "Track 3",
     * "selected") */
    if (m->seq.view)
        press(m, MR_CC_MENU);                           /* (0.11.0: in session view a held Track is the routing only) */
    track(m, 0, 1);
    tap_step(m, 2);
    dblgap(m);
    rfm_move_screen(m, NULL, out);
    CHECK(m->menu_what == MENU_LOCK && m->seq.sel_track == 2 && rfm_move_seq_lock(m, 0) == 2 && m->lk_word == LK_LOCKED);
    /* (0.11.0) the firmware, "Track 3", "Selected", and the 16 tracks: routed blocks, the selected one underlined */
    CHECK(lit(out) > 200 && px_at(out, 1, 54) && px_at(out, 2 * 8 + 1, 54) && px_at(out, 2 * 8 + 1, 60) && !px_at(out, 1, 60));
    {                                                   /* a value changed (0.9.0: the jog: the key's root): the keys
                                                         * screen over the menu for a second, then the layout screen */
        uint8_t o2[MR_SCREEN_BYTES], o3[MR_SCREEN_BYTES];
        jog(m, 1);
        rfm_move_screen(m, NULL, o2);
        CHECK(m->menu_what == MENU_ROOT && m->s.root == 1 && m->seq.tr[2].ch == 2 && rfm_move_screen_timed(m));
        CHECKF(memcmp(o2, out, sizeof o2) != 0 && lit(o2) > 100, "the root's popup in the merged menu");
        write_pbm("move_seq_tracks_root.pbm", o2);
        rest(m);
        rfm_move_screen(m, NULL, o3);
        write_pbm("move_seq_tracks_rest.pbm", o3);
        CHECK(memcmp(o3, o2, sizeof o3) != 0 && memcmp(o3, out, sizeof o3) != 0 && lit(o3) > 60);   /* (the layout) */
        jog(m, -1), rest(m);
        CHECK(m->s.root == 0);
    }
    gold("tracks", out, GOLD_TRACKS);
    tap_step(m, 0);
    track(m, 0, 0);
    /* the count-in (Rec from stopped, Record mode): its beats at 4x */
    m->seq.rec_mode = RFM_MOVE_RM_RECORD;
    press(m, MR_CC_REC), press(m, MR_CC_PLAY);
    rfm_move_screen(m, NULL, out);
    CHECK(m->seq.start_pending == 3 && lit(out) > 60);
    gold("count", out, GOLD_COUNT);
    press(m, MR_CC_REC);
    /* a message (Shift + step 6: the metronome) at 2x, a second */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 5), button(m, MR_CC_SHIFT, 0);
    rfm_move_screen(m, NULL, out);
    CHECK((m->seq.msg == SEQ_MSG_METRO_ON || m->seq.msg == SEQ_MSG_METRO_OFF) && lit(out) > 60);
    gold("msg", out, GOLD_MSG);
    adv(m, RATE * RFM_MOVE_POPUP_MS / 1000);
    rfm_move_screen(m, NULL, out);
    CHECK(!px_at(out, 2, 2));
    /* other modes while it plays: a small triangle over the FM-1 drawing */
    rfm_move_seq_play(m, 1);
    adv(m, FPS);
    track(m, 0, 1), pad(m, 24, 100), pad(m, 24, 0), track(m, 0, 0);   /* (0.9.0: Track 1 held + pad 24: the FM-1
                                                         * layout; its name gone after a second) */
    adv(m, RATE * RFM_MOVE_POPUP_MS / 1000 + 256);
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1);
    rfm_move_screen(m, NULL, out);
    CHECK(px_at(out, 3, 3) && px_at(out, 7, 7) && !px_at(out, 8, 7) && !px_at(out, 7, 3));
    CHECK(GOLD_TRACK && GOLD_STEP && GOLD_SESSION && GOLD_PROJECTS && GOLD_PROJECT && GOLD_TRACKS && GOLD_COUNT &&
          GOLD_MSG);
    rfm_move_release_all(m);
}

/* the popups' life: up while their control is held, RFM_MOVE_POPUP_MS after (on the sequencer's clock) */
static void test_popups(void)
{
    rfm_move_t *m = &M;
    uint8_t out[MR_SCREEN_BYTES];
    const uint32_t pop_frames = RATE * RFM_MOVE_POPUP_MS / 1000;
    fresh(m);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_INTERNAL);
    /* a held step: no popup for a tap (not a frame of it, none after), its popup after RFM_MOVE_SEQ_HOLD_MS held and
     * only while held (the owner's); a held empty step stays empty (the owner: no last notes), a held step with
     * notes is kept (never deleted); the steps row always there (no flicker) */
    {
        int lo, t;
        uint8_t rest_scr[MR_SCREEN_BYTES];
        m->pop = POP_NONE, m->seq.msg = 0;
        rfm_move_screen(m, NULL, rest_scr);
        CHECK(px_at(rest_scr, 0, 47) || px_at(rest_scr, 0, 57));   /* (the steps row at rest) */
        for (t = 0; t < 3; t++) {                       /* quick taps, the screen sampled throughout */
            int k, popped = 0;
            step(m, 5, 1);
            for (k = 0; k < 7; k++) {                   /* (280 ms down) */
                adv(m, RATE * 40 / 1000);
                rfm_move_screen(m, NULL, out);
                popped |= rfmv_pop_up(m, POP_STEP) || !(px_at(out, 40, 47) || px_at(out, 40, 57));
            }
            step(m, 5, 0);
            for (k = 0; k < 30; k++) {                  /* (and 1.2 s after) */
                adv(m, RATE * 40 / 1000);
                rfm_move_screen(m, NULL, out);
                popped |= rfmv_pop_up(m, POP_STEP) || lit_in(out, 0, 0, 128, 20) > 40;
            }
            CHECKF(!popped, "a quick tap: no step popup (%d)", t);
        }
        step(m, 2, 1);
        rfm_move_screen(m, NULL, out);
        CHECK(!rfmv_pop_up(m, POP_STEP) && !px_at(out, 6, 6));
        adv(m, RATE * RFM_MOVE_SEQ_HOLD_MS / 1000 + 128);
        rfm_move_screen(m, NULL, out);
        CHECK(rfmv_pop_up(m, POP_STEP) && m->pop_i == 2 && lit(out) > 60 && !px_at(out, 6, 6));   /* (no notes) */
        adv(m, 3 * RATE);
        CHECK(rfmv_pop_up(m, POP_STEP));
        step(m, 2, 0);
        CHECK(rfmv_seq_range(m, 0, 2, &lo) == lo);      /* (held, nothing pressed: still empty) */
        CHECK(!rfmv_pop_up(m, POP_STEP));               /* (released: gone at once) */
        rfm_move_screen(m, NULL, out);
        CHECK(!px_at(out, 2, 30));
        tap_step(m, 2);                                 /* a tap on an empty step: the last notes, no popup */
        CHECK(rfmv_seq_range(m, 0, 2, &lo) > lo && !rfmv_pop_up(m, POP_STEP));
        clear();
        step(m, 2, 1);                                  /* held: heard (a preview), and kept */
        CHECK(find_midi(0x90, 48, -1, NULL));
        adv(m, RATE);
        step(m, 2, 0);
        CHECK(rfmv_seq_range(m, 0, 2, &lo) > lo);
        adv(m, pop_frames);
        tap_step(m, 2);                                 /* a tap on a step with notes: cleared */
        CHECK(rfmv_seq_range(m, 0, 2, &lo) == lo && !rfmv_pop_up(m, POP_STEP));
        adv(m, pop_frames);
    }
    /* a held step and a later one (the notes reach to it): the popup stays the held one's (its length 3) */
    tap_step(m, 4);
    step(m, 4, 1), step(m, 6, 1);
    adv(m, RATE / 2);
    CHECK(m->pop == POP_STEP && m->pop_i == 4 && m->seq.notes[0].len == 3 * RFM_MOVE_SEQ_TPS);
    step(m, 6, 0);
    CHECK(rfmv_pop_up(m, POP_STEP) && m->pop_i == 4);
    step(m, 4, 0);
    adv(m, pop_frames);
    /* Loop held: the clip's length (the jog: a page a detent) */
    button(m, MR_CC_LOOP, 1);
    jog(m, 1);
    CHECK(rfmv_pop_up(m, POP_LOOP) && m->seq.len[0] == 17);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_pop_loop.pbm", out);
    adv(m, 2 * pop_frames);
    CHECK(rfmv_pop_up(m, POP_LOOP));
    button(m, MR_CC_LOOP, 0);
    adv(m, pop_frames);
    CHECK(!rfmv_pop_up(m, POP_LOOP));
    /* Shift + jog: the tempo; a knob: its CC; the bank (jog); each a second */
    button(m, MR_CC_SHIFT, 1), jog(m, 2), button(m, MR_CC_SHIFT, 0);
    CHECK(rfmv_pop_up(m, POP_TEMPO) && m->seq.bpm10 == 1220);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_pop_tempo.pbm", out);
    knob(m, 3, 5);
    CHECK(rfmv_pop_up(m, POP_CC) && !rfmv_pop_up(m, POP_TEMPO) && m->pop_i == 3);
    jog(m, 1);
    CHECK(rfmv_pop_up(m, POP_BANK) && m->s.bank == 1);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_pop_bank.pbm", out);
    adv(m, pop_frames);
    CHECK(!m->pop || !rfmv_pop_up(m, m->pop));
    /* a message over a popup that came first; a popup over an older message */
    knob(m, 3, 1);
    adv(m, 128);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 5), button(m, MR_CC_SHIFT, 0);
    rfm_move_screen(m, NULL, out);
    CHECK(rfmv_seq_msg_text(m) && !px_at(out, 66, 0));  /* the message (no hatching) */
    adv(m, 128);
    knob(m, 3, 1);
    rfm_move_screen(m, NULL, out);
    CHECK(px_at(out, 4, 54) && px_at(out, 123, 54));    /* the knob's popup (its bar) */
    /* a held step and a knob: the step's CC lock */
    adv(m, pop_frames);
    step(m, 4, 1);
    knob(m, 3, 3);
    rfm_move_screen(m, NULL, out);
    CHECK(rfmv_pop_up(m, POP_CC) && rfmv_seq_lock_get(m, 0, 4, m->s.cc[1][3]) >= 0);
    write_pbm("move_seq_pop_lock.pbm", out);
    /* five notes on a step: two chips and "+3" */
    {
        int n;
        for (n = 0; n < 5; n++)
            rfmv_seq_note_put(m, 0, 4, 50 + 2 * n, 90, 36, 0);
    }
    knob(m, 3, 0);
    m->pop = POP_NONE;
    step(m, 4, 0), step(m, 4, 1);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_pop_step5.pbm", out);
    step(m, 4, 0);
    rfm_move_release_all(m);
}

static uint64_t b0;                                     /* (the frame a play started at) */
static void rest(rfm_move_t *m) { adv(m, RATE * RFM_MOVE_POPUP_MS / 1000 + 256); }   /* (popups gone) */
/* (0.11.0) a held Track's step clicked: it acts once the double click's time has passed */
static void dblgap(rfm_move_t *m) { adv(m, RATE * (RFM_MOVE_DOUBLE_MS + 40) / 1000); }

/* ================================================================ the owner's Move test (2026-11-17) === */
static int count_on(int ch, int note)                   /* note ons in acts[] */
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        n += acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.bytes[0] == (0x90 | ch) && acts[i].a.bytes[1] == note &&
             acts[i].a.bytes[2];
    return n;
}
static int count_kind(int kind)
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        n += acts[i].a.kind == kind;
    return n;
}

/* live recording while playing: the note goes in at its press (where it was heard, the host's lead taken off), its
 * length at the release; the take does not double the held note */
static void test_live_record(void)
{
    rfm_move_t *m = &M;
    int i;
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);         /* (a clip playing) */
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 2 * FPS);
    press(m, MR_CC_REC);                                /* Capture mode, playing: records into the existing pages */
    CHECK(m->seq.rec && !m->seq.srec);
    adv(m, 2 * FPS + 7 * FPT);                          /* step 5 + 7 ticks (T 103) */
    pad(m, 1, 90);                                      /* D3 */
    i = rfmv_seq_find(m, 0, 4, 50);
    CHECK(i >= 0 && m->seq.notes[i].micro == 7);        /* (in at the press: visible while held) */
    clear();
    adv(m, 2 * FPS);
    pad(m, 1, 0);
    i = rfmv_seq_find(m, 0, 4, 50);
    CHECK(i >= 0 && m->seq.notes[i].len == 48 && count_on(0, 50) == 0);   /* (not played again while held) */
    /* the host's lead (the web player's 30 ms): what is played lands where it was heard */
    rfm_move_seq_set_lead_us(m, 31250);                 /* 6 ticks at 120 BPM */
    adv(m, 16 * FPS - (m->seq.T % 384) * FPT + 8 * FPS + 10 * FPT);   /* the next bar's step 9 + 10 ticks */
    pad(m, 2, 100), pad(m, 2, 0);                       /* (played at +10 ticks and a little: heard 6 earlier) */
    i = rfmv_seq_find(m, 0, 8, 52);
    CHECK(i >= 0 && m->seq.notes[i].micro >= 4 && m->seq.notes[i].micro <= 5);
    rfm_move_seq_set_lead_us(m, 0);
    /* Replace: the playhead clears what the take passes over (not the take's own notes) */
    press(m, MR_CC_REC);
    CHECK(!m->seq.rec);
    m->seq.rec_style = RFM_MOVE_RS_REPLACE;
    press(m, MR_CC_REC);
    adv(m, 16 * FPS + FPT);
    CHECK(rfmv_seq_find(m, 0, 0, 60) < 0 && rfmv_seq_find(m, 0, 4, 50) < 0);
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
    /* Capture mode, stopped (the owner's intentional capture): Record arms; the first note clears the clip, starts
     * the transport and is the clip's first step; Record again ends it at the nearest bar */
    fresh(m);
    rfmv_seq_note_put(m, 0, 3, 72, 100, 24, 0);         /* (an old note: cleared) */
    press(m, MR_CC_REC);
    CHECK(m->seq.srec == 1 && !m->seq.start_pending);
    adv(m, 3 * FPS);
    pad(m, 0, 100);
    CHECK(m->seq.srec == 2 && m->seq.start_pending == 1 && rfmv_seq_find(m, 0, 0, 48) >= 0 && rfmv_seq_find(m, 0, 3, 72) < 0);
    adv(m, FPS), pad(m, 0, 0);
    adv(m, 16 * FPS + 2 * FPS);                         /* bar 2, step 4 */
    pad(m, 4, 100), adv(m, FPS / 2), pad(m, 4, 0);
    adv(m, 16 * FPS);                                   /* bar 3, step 4.5: */
    press(m, MR_CC_REC);                                /* .. nearest bar line: the 2nd: 2 bars, at once */
    CHECK(!m->seq.srec && !m->seq.rec && m->seq.len[0] == 32 && m->seq.tr[0].grow == 0);
    CHECK(rfmv_seq_find(m, 0, 19, 55) >= 0 && nnotes_clip(m, 0) == 2);
    CHECK(m->seq.notes[rfmv_seq_find(m, 0, 0, 48)].len == 24);
    CHECK(rfmv_seq_clip_pos(m, 0) == 2 || rfmv_seq_clip_pos(m, 0) == 3);   /* (the loop went on, in phase) */
    press(m, MR_CC_UNDO);                               /* (the take is one undo: the old note back) */
    CHECK(rfmv_seq_find(m, 0, 3, 72) >= 0 && nnotes_clip(m, 0) == 1);
    rfm_move_seq_play(m, 0);
    /* Step mode: each note or chord into the cursor's step, then a step on (the track's rate) */
    fresh(m);
    m->seq.rec_mode = RFM_MOVE_RM_STEP;
    press(m, MR_CC_REC);
    CHECK(m->seq.steprec && m->seq.step_cur == 0);
    pad(m, 0, 100), pad(m, 2, 90), pad(m, 0, 0), pad(m, 2, 0);   /* a chord */
    pad(m, 4, 80), pad(m, 4, 0);
    CHECK(rfmv_seq_find(m, 0, 0, 48) >= 0 && rfmv_seq_find(m, 0, 0, 52) >= 0 && rfmv_seq_find(m, 0, 1, 55) >= 0);
    CHECK(m->seq.step_cur == 2);
    press(m, MR_CC_REC);
    CHECK(!m->seq.steprec);
    rfm_move_seq_play(m, 0);
    adv(m, 2 * FPS);
    CHECK(stuck() == 0);
    /* the record settings: Shift + Record, the jog = the mode, knob 2 = the style; saved with the project */
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_REC), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_REC);
    jog_click(m), jog(m, -2), knob(m, 1, RFM_MOVE_LIST_TICKS);   /* (0.13.0: the click edits the mode first) */
    CHECK(m->seq.rec_mode == RFM_MOVE_RM_CAPTURE && m->seq.rec_style == RFM_MOVE_RS_REPLACE);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.smenu && m->s.mode == RFM_MOVE_MODE_SEQ);
}

/* the TRIG page (jog left of bank 1): micro, ratchet, chance, condition, function, its amount, length */
static void test_trig(void)
{
    rfm_move_t *m = &M;
    int i, n1, n2;
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, 0, 4, 62, 100, 24, 0);
    rfmv_seq_note_put(m, 0, 8, 64, 100, 24, 0);
    jog(m, -2);                                         /* (bank 1 -> (0.12.x) FM-1 -> TRIG) */
    CHECK(m->seq.trig && m->pop == POP_BANK);
    step(m, 4, 1);
    knob(m, 1, 3);                                      /* ratchet x4 */
    knob(m, 0, -3);                                     /* micro -3 */
    knob(m, 6, 2);                                      /* length 1 step -> 2 steps (the table: 1, 1.5, 2) */
    step(m, 4, 0);
    i = rfmv_seq_find(m, 0, 4, 62);
    CHECK(rfmv_seq_trig(m, 0, 4, RFM_MOVE_TRIG_RATCHET) == 4 && m->seq.notes[i].micro == -3 && m->seq.notes[i].len == 48);
    CHECK(rfmv_seq_find(m, 0, 4, 62) >= 0);             /* (edited while held: kept) */
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 16 * FPS);
    CHECK(count_on(0, 62) == 4 && count_on(0, 60) == 1);
    {   /* the four hits a quarter step apart, the first 3 ticks early */
        uint64_t at;
        find_midi(0x90, 62, 100, &at);
        CHECK(at - b0 == (uint64_t)(4 * 24 - 3) * FPT);
    }
    rfm_move_seq_play(m, 0);
    adv(m, 2 * FPS);
    /* condition 1:2 on step 9: every other pass; FUNC JUMP on step 1 to step 9 (steps 2..8 skipped) */
    step(m, 8, 1), knob(m, 3, RFM_MOVE_LIST_TICKS), step(m, 8, 0);       /* 1:2 */
    CHECK(rfmv_seq_trig(m, 0, 8, RFM_MOVE_TRIG_COND) == 1);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 4 * 16 * FPS);
    CHECK(count_on(0, 64) == 2 && count_on(0, 60) == 4);
    rfm_move_seq_play(m, 0);
    step(m, 0, 1), knob(m, 4, RFM_MOVE_FN_JUMP * RFM_MOVE_LIST_TICKS), knob(m, 5, 8), step(m, 0, 0);
    CHECK(rfmv_seq_trig(m, 0, 0, RFM_MOVE_TRIG_FUNC) == RFM_MOVE_FN_JUMP && rfmv_seq_trig(m, 0, 0, RFM_MOVE_TRIG_JUMP) == 8);
    step(m, 8, 1), knob(m, 3, -RFM_MOVE_LIST_TICKS), step(m, 8, 0);      /* (no condition) */
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 16 * FPS);
    CHECK(count_on(0, 62) == 0 && count_on(0, 64) >= 1);   /* (step 5 skipped: the jump lands on step 9) */
    {
        uint64_t at;
        find_midi(0x90, 64, 100, &at);
        CHECK(at - b0 == FPS);                           /* (step 9 right after step 1) */
    }
    rfm_move_seq_play(m, 0);
    /* REVERSE on step 1: then 16, 15 .. (the next step after step 1 is step 16) */
    step(m, 0, 1), knob(m, 4, -(RFM_MOVE_FN_JUMP - RFM_MOVE_FN_REVERSE) * RFM_MOVE_LIST_TICKS), step(m, 0, 0);
    rfmv_seq_note_put(m, 0, 15, 67, 100, 24, 0);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 3 * FPS);
    {
        uint64_t at;
        CHECK(find_midi(0x90, 67, 100, &at) && at - b0 == FPS);
    }
    rfm_move_seq_play(m, 0);
    /* chance: about half of 64 passes */
    step(m, 0, 1), knob(m, 4, -RFM_MOVE_FN_REVERSE * RFM_MOVE_LIST_TICKS), knob(m, 2, -50), step(m, 0, 0);
    CHECK(rfmv_seq_trig(m, 0, 0, RFM_MOVE_TRIG_CHANCE) == 50 && rfmv_seq_trig(m, 0, 0, RFM_MOVE_TRIG_FUNC) < 0);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 64 * 16 * FPS);
    n1 = count_on(0, 60);
    CHECKF(n1 > 16 && n1 < 48, "chance 50: %d of 64", n1);
    rfm_move_seq_play(m, 0);
    /* no step held (the owner's): the track's defaults for new steps; the steps there keep theirs */
    knob(m, 1, 1), knob(m, 2, -25), knob(m, 6, -2);    /* ratchet 2, chance 75, length 1/2 step */
    CHECK(rfmv_seq_trig(m, 0, 8, RFM_MOVE_TRIG_RATCHET) < 0 && rfmv_seq_trig(m, 0, 15, RFM_MOVE_TRIG_RATCHET) < 0);
    CHECK(rfmv_seq_tdef_val(m, 1) == 2 && rfmv_seq_tdef_val(m, 2) == 75 && rfmv_seq_tdef_val(m, 6) == 12);
    tap_step(m, 3);                                     /* a new step: the defaults */
    CHECK(rfmv_seq_trig(m, 0, 3, RFM_MOVE_TRIG_RATCHET) == 2 && rfmv_seq_trig(m, 0, 3, RFM_MOVE_TRIG_CHANCE) == 75 &&
          m->seq.notes[rfmv_seq_find(m, 0, 3, m->seq.notes[0].note)].len == 12);
    {                                                   /* kept with the project (version 4) */
        static uint8_t blob[RFM_MOVE_PROJECT_MAX];
        int nb = rfm_move_project_save(m, blob, sizeof blob);
        rfm_move_init(&M2, NULL, on_act, NULL);
        CHECK(rfm_move_project_load(&M2, 1, blob, (uint32_t)nb) == 0 && M2.seq.tr[0].tdef[1] == 2 && M2.seq.tr[0].tdef[2] == 75);
        nb = (int)proj_v15(blob, (uint32_t)nb);         /* (2026-11-26: 7 bytes a note before 16) */
        {                                               /* a version 3 blob (no defaults) still loads: the plain ones */
            const int n3 = nb - RFM_MOVE_SEQ_TRACKS * 8 - RFM_MOVE_FXSET_BYTES - RFM_MOVE_FW_SLOTS - 1 - RFM_MOVE_SEQ_CLIPS - RFM_MOVE_PFW_BYTES -
                           RFM_MOVE_KIT_BYTES_V15;   /* (0.4.0:
                                                         * and no FX setup; 0.6.6: no MIDI routes; 0.12.0: no launch
                                                         * settings) */
            uint32_t h = 2166136261u;
            int k;
            blob[4] = 3;
            for (k = 0; k < n3 - 4; k++)
                h = (h ^ blob[k]) * 16777619u;
            for (k = 0; k < 4; k++)
                blob[n3 - 4 + k] = (uint8_t)(h >> (8 * k));
            CHECK(rfm_move_project_load(&M2, 1, blob, (uint32_t)n3) == 0 && M2.seq.tr[0].tdef[1] == 1 && M2.seq.tr[0].tdef[2] == 100);
        }
    }
    tap_step(m, 3);
    knob(m, 1, -1), knob(m, 2, 25), knob(m, 6, 2);     /* (the defaults back) */
    /* the popup: its picture and words */
    {
        uint8_t out[MR_SCREEN_BYTES];
        m->touched = 1;
        rfmv_pop(m, POP_TRIG, 1);
        rfm_move_screen(m, NULL, out);
        CHECK(lit(out) > 60 && px_at(out, 8, 30));
        write_pbm("move_seq_pop_trig.pbm", out);
        m->touched = -1;
    }
    jog(m, 1);
    CHECK(!m->seq.trig && m->s.bank == 0);
    (void)n2;
    adv(m, 2 * FPS);
    CHECK(stuck() == 0);
}

/* Mute held, Track 4 held (CC numbers, the layout, the rate), FILL, the metronome, groove, the arp, the Shift
 * menus and Shift's lock */
static void test_controls(void)
{
    rfm_move_t *m = &M;
    uint8_t out[MR_SCREEN_BYTES];
    int i, lo;
    fresh(m);
    rfmv_seq_note_put(m, SEQ_CLIP(1, 0), 0, 60, 100, 24, 0);
    button(m, MR_CC_MUTE, 1);
    rfm_move_screen(m, NULL, out);
    CHECK(px_at(out, 8, 28) && !px_at(out, 10, 40) && !m->seq.tr[1].mute);   /* (the tracks: track 2 has notes: outlined) */
    tap_step(m, 1);
    rfm_move_screen(m, NULL, out);
    button(m, MR_CC_MUTE, 0);
    CHECK(m->seq.tr[1].mute && px_at(out, 8, 28) && px_at(out, 9, 37));   /* (crossed out) */
    write_pbm("move_seq_mute.pbm", out);
    /* (0.9.0) Track 1 held (the merged menu; slot 0's selected track 1): knob 3 = its CC number, Up / Down the
     * octave; pad 2 (no takeover) nothing */
    track(m, 0, 1);
    knob(m, 2, 4);
    i = m->s.cc[0][2];
    knob(m, 2, -1);
    CHECK(m->s.cc[0][2] == i - 1 && m->menu_what == MENU_CC);
    clear();
    pad(m, 25, 100), pad(m, 25, 0);
    CHECK(m->s.layout == RFM_MOVE_LAYOUT_SCALE && count_midi(0x90, -1) == 0 && m->s.mode == RFM_MOVE_MODE_SEQ);
    press(m, MR_CC_DOWN);
    CHECK(m->s.octave == -1 && m->menu_what == MENU_OCT && m->seq.tr[0].rate == RFM_MOVE_SEQ_RATE_16);
    press(m, MR_CC_UP);
    track(m, 0, 0);
    CHECK(m->s.octave == 0 && m->s.mode == RFM_MOVE_MODE_SEQ);
    /* the rate: Workflow (Shift + step 3), knob 2: 1/16 -> 1/8 */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 2), button(m, MR_CC_SHIFT, 0);
    knob(m, 1, RFM_MOVE_LIST_TICKS);                    /* (0.14.0: the base rates, a feel apart: 1/16 -> 1/8 an item) */
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_trackmenu_rate.pbm", out);
    press(m, MR_CC_BACK);
    CHECK(m->seq.tr[0].rate == 2 && m->seq.tr[0].feel == RFM_MOVE_FEEL_STRAIGHT && !m->seq.smenu && m->s.mode == RFM_MOVE_MODE_SEQ);
    m->s.layout = RFM_MOVE_LAYOUT_SCALE;
    rfmv_seq_note_put(m, 0, 1, 64, 100, 24, 0);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 3 * FPS);
    {
        uint64_t at;
        CHECK(find_midi(0x90, 64, 100, &at) && at - b0 == 2 * FPS);   /* (step 2 at 1/8: two 16ths in) */
    }
    rfm_move_seq_play(m, 0);
    m->seq.tr[0].rate = RFM_MOVE_SEQ_RATE_16;
    /* FILL (Shift + Loop held, the owner's; not the jog wheel): a FILL step plays only then */
    rfmv_seq_lock_set(m, 0, 1, RFM_MOVE_TRIG_COND, RFM_MOVE_COND_FILL);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 16 * FPS);
    CHECK(count_on(0, 64) == 0);
    raw(m, 0xB0, MR_CC_JOG_CLICK, 127);
    CHECK(!m->seq.fill);                                /* (the jog held: nothing) */
    raw(m, 0xB0, MR_CC_JOG_CLICK, 0);
    button(m, MR_CC_SHIFT, 1), button(m, MR_CC_LOOP, 1), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.fill && !m->seq.loop_latch && !(m->seq.mods & SEQ_M_LOOP));
    adv(m, 16 * FPS);
    button(m, MR_CC_LOOP, 0);
    CHECK(count_on(0, 64) == 1 && !m->seq.fill && !m->seq.loop_latch && !(m->seq.mods & SEQ_M_LOOP));
    rfm_move_seq_play(m, 0);
    /* Shift + step 6: the metronome (a click a beat, the bar's first marked) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 5), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.metro);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 16 * FPS + 1);
    CHECK(count_kind(RFM_MOVE_ACT_CLICK) == 5);
    for (i = 0; i < nact && acts[i].a.kind != RFM_MOVE_ACT_CLICK; i++) {}
    CHECK(i < nact && acts[i].a.value == 1 && acts[i].at == b0);
    rfm_move_seq_play(m, 0);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 5), button(m, MR_CC_SHIFT, 0);
    CHECK(!m->seq.metro);
    /* Shift + step 7: groove (the jog): an off 16th late */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 6), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_GROOVE);
    jog_click(m), jog(m, 15);                           /* (5 % a detent: 75 %; GLOBAL at first: the project's.
                                                         * 0.13.0: the jog's click edits the amount first) */
    CHECK(m->seq.groove == 75 && !(m->seq.tr[0].own & 1) && rfmv_seq_groove_of(m, 5) == 75);
    knob(m, 1, RFM_MOVE_LIST_TICKS);                                      /* knob 2: TRACK (its own, from the global one) */
    jog(m, -1), jog_click(m), jog(m, 2);                /* (knob 2 took the jog's cursor: back on the amount, edit) */
    CHECK((m->seq.tr[0].own & 1) && m->seq.tr[0].groove == 85 && m->seq.groove == 75 && rfmv_seq_groove_of(m, 0) == 85);
    jog(m, -2), knob(m, 1, -RFM_MOVE_LIST_TICKS);                         /* (GLOBAL again) */
    CHECK(!(m->seq.tr[0].own & 1) && rfmv_seq_groove_of(m, 0) == 75);
    rest(m);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_groove.pbm", out);
    press(m, MR_CC_BACK);
    rfmv_seq_lock_set(m, 0, 1, RFM_MOVE_TRIG_COND, -1);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 3 * FPS);
    {
        uint64_t at;
        CHECK(find_midi(0x90, 64, 100, &at) && at - b0 == FPS + 6 * FPT);   /* (step 2: 75 % of a third of a step late) */
    }
    rfm_move_seq_play(m, 0);
    m->seq.groove = 0;
    /* Shift + step 3: Workflow Settings: the jog the channel, knob 2 the rate, (0.14.0) knob 3 the feel, knob 4
     * Quantize's amount */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 2), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_WORKFLOW);
    jog_click(m), jog(m, 2), knob(m, 1, -RFM_MOVE_LIST_TICKS), knob(m, 3, -10);
    CHECK(m->seq.tr[0].ch == 2 && m->seq.tr[0].rate == 0 && m->seq.qstrength == 50);
    rest(m);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_workflow.pbm", out);
    press(m, MR_CC_BACK);
    m->seq.tr[0].ch = 0, m->seq.tr[0].rate = RFM_MOVE_SEQ_RATE_16;
    rfmv_seq_note_put(m, 0, 2, 66, 100, 24, 10);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 15), button(m, MR_CC_SHIFT, 0);   /* Shift + 16: quantize, 50 % */
    CHECK(m->seq.notes[rfmv_seq_find(m, 0, 2, 66)].micro == 5);
    /* Shift + step 5: the tempo (the jog); following the firmware's clock: locked */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 4), button(m, MR_CC_SHIFT, 0);
    jog_click(m), jog(m, 3);
    CHECK(m->seq.smenu == RFM_MOVE_SM_TEMPO && m->seq.bpm10 == 1230);
    rest(m);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_tempo.pbm", out);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    jog(m, 3);
    CHECK(m->seq.bpm10 == 1230);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
    m->seq.following = 0;
    press(m, MR_CC_BACK);
    /* Shift + step 8 / 9: Layout, Keys & Scales (knobs and the jog; the pads play on, the owner's) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 7), button(m, MR_CC_SHIFT, 0);
    clear();
    knob(m, 0, 3 * RFM_MOVE_LIST_TICKS);
    pad(m, 27, 100), pad(m, 27, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_LAYOUT && m->s.layout == RFM_MOVE_LAYOUT_OCTAVE && count_kind(RFM_MOVE_ACT_MIDI) == 2);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 8), button(m, MR_CC_SHIFT, 0);
    knob(m, 1, RFM_MOVE_LIST_TICKS), knob(m, 3, -3 * RFM_MOVE_LIST_TICKS), jog(m, -3), jog_click(m), jog(m, 2);
    CHECK(m->seq.smenu == RFM_MOVE_SM_KEYS && m->s.scale == 1 && m->s.root == 2 && m->s.layout == RFM_MOVE_LAYOUT_SCALE);
    rest(m);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_keys.pbm", out);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 8), button(m, MR_CC_SHIFT, 0);   /* (again: closed) */
    CHECK(!m->seq.smenu);
    rfm_move_set_scale(m, 0, 0), m->s.layout = RFM_MOVE_LAYOUT_SCALE;
    /* Shift + step 11: the arp (FIZZ's): MODE ON, UP over two octaves at 1/16: C3 E3, C4 E4, C3 .. */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 10), button(m, MR_CC_SHIFT, 0);
    knob(m, 4, RFM_MOVE_LIST_TICKS), knob(m, 1, 3 * RFM_MOVE_LIST_TICKS);                       /* MODE ON, RATE 1/16 (FIZZ's defaults: RANGE 2, 1/8) */
    CHECK(m->seq.smenu == RFM_MOVE_SM_ARP && m->seq.tr[0].arp.mode == RFM_MOVE_AM_ON && m->seq.tr[0].arp.range == 2);
    rest(m);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_arp.pbm", out);
    press(m, MR_CC_BACK);
    clear();
    pad(m, 0, 100), pad(m, 2, 90);
    CHECK(count_on(0, 48) == 0);                        /* (the arp plays them, on the next 16th) */
    adv(m, 4 * FPS + FPT);
    pad(m, 0, 0), pad(m, 2, 0);
    CHECK(count_on(0, 48) == 1 && count_on(0, 52) == 1 && count_on(0, 60) == 1 && count_on(0, 64) == 1);
    adv(m, 4 * FPS);
    CHECK(count_on(0, 48) == 1 && !m->seq.arps[m->seq.sel_track].run && stuck() == 0);   /* (released: it stops) */
    m->seq.tr[0].arp.mode = RFM_MOVE_AM_OFF;
    /* Shift + step 14: a new clip in the track's next empty slot, selected */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 13), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.tr[0].sel == 1 && rfmv_seq_clip_has(m, SEQ_CLIP(0, 1)) && !rfmv_seq_clip_used(m, SEQ_CLIP(0, 1)));
    /* Loop tapped: latched, the jog sets the length (a step a detent, growing into new pages); Loop again ends it */
    m->seq.len[clip_of(m)] = 16;
    press(m, MR_CC_LOOP);
    CHECK(m->seq.loop_latch && (m->seq.mods & SEQ_M_LOOP));
    jog(m, 5);
    CHECK(m->seq.len[clip_of(m)] == 21 && rfmv_pop_up(m, POP_LOOP));
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_loop_latch.pbm", out);
    button(m, MR_CC_SHIFT, 1), jog(m, 1), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.len[clip_of(m)] == 37);
    tap_step(m, 3);                                     /* (the steps: still the pages) */
    CHECK(m->seq.page == 3);
    press(m, MR_CC_LOOP);
    CHECK(!m->seq.loop_latch && !(m->seq.mods & SEQ_M_LOOP));
    jog(m, 1);
    CHECK(m->seq.len[clip_of(m)] == 37);                         /* (the jog: the bank again) */
    press(m, MR_CC_LOOP), press(m, MR_CC_BACK);         /* (Back ends it too) */
    CHECK(!m->seq.loop_latch && !(m->seq.mods & SEQ_M_LOOP) && m->s.mode == RFM_MOVE_MODE_SEQ);
    m->seq.page = 0, m->s.bank = 0;
    /* Right past the clip's last page: pending pages (+1, +2: the clip unchanged), Left back; a step on one grows the
     * clip to it */
    {
        const int c = clip_of(m);
        rfmv_seq_loop_set(m, c, 0, 16);
        m->seq.page = 0, m->seq.msg = 0;
        /* outside page edit (the owner's): Right past the last bar adds ghost bars ("Bar n"), real once a step
         * goes in */
        press(m, MR_CC_RIGHT), press(m, MR_CC_RIGHT), press(m, MR_CC_RIGHT);
        CHECK(m->seq.page == 3 && m->seq.len[c] == 16 && m->pop == POP_BAR && m->pop_i == 3);
        rfm_move_screen(m, NULL, out);
        write_pbm("move_seq_pending.pbm", out);
        CHECK(px_at(out, 0, 63) && px_at(out, 124, 59) && px_at(out, 122, 61));   /* ("Bar 4" over the ghost strip: the
                                                         * real page a line, a + at the far end) */
        rest(m);
        rfm_move_screen(m, NULL, out);
        write_pbm("move_seq_pending_rest.pbm", out);
        CHECK(!rfmv_pop_up(m, POP_BAR) && px_at(out, 124, 59));   /* (at rest: the ghost strip stays) */
        press(m, MR_CC_LEFT);
        CHECK(m->seq.page == 2 && m->seq.len[c] == 16);
        tap_step(m, 4);                                 /* page 3, step 5: the clip is 3 pages now */
        {
            int lo2;
            CHECK(m->seq.len[c] == 48 && rfmv_seq_range(m, c, 36, &lo2) > lo2);   /* (the last notes played) */
        }
        press(m, MR_CC_RIGHT);
        CHECK(m->seq.page == 3 && m->seq.len[c] == 48);   /* (a ghost again, past the 3) */
        /* in page edit: the same arrows; a ghost page's step key confirms the new bars */
        press(m, MR_CC_LOOP), press(m, MR_CC_RIGHT);
        CHECK(m->seq.page == 4 && m->seq.len[c] == 48);
        rfm_move_screen(m, NULL, out);
        rest(m), rfm_move_screen(m, NULL, out);
        CHECK(px_at(out, 24 + 3, 35) && px_at(out, 32 + 1, 37) && px_at(out, 32, 49));   /* (ghost pages: a +; the shown
                                                         * one underlined) */
        tap_step(m, 4);                                 /* page 5's key: the clip to page 5 */
        CHECK(m->seq.len[c] == 80 && m->seq.page == 4);
        press(m, MR_CC_LOOP);
        press(m, MR_CC_LEFT), press(m, MR_CC_LEFT), press(m, MR_CC_LEFT), press(m, MR_CC_LEFT), press(m, MR_CC_LEFT);
        CHECK(m->seq.page == 0);
        adv(m, 2 * FPS);
    }
    /* Shift's lock: a double tap latches it (step 2 = the clock without holding); a press unlatches it */
    press(m, MR_CC_SHIFT), press(m, MR_CC_SHIFT);
    CHECK(m->seq.shift_lock && (m->seq.mods & SEQ_M_SHIFT));
    i = m->seq.clock_mode;
    tap_step(m, 1);
    CHECK(m->seq.smenu == RFM_MOVE_SM_GLOBAL);
    press(m, MR_CC_SHIFT);
    CHECK(!m->seq.shift_lock && !(m->seq.mods & SEQ_M_SHIFT));
    now_ms += 1000;
    tap_step(m, 1);
    CHECK(m->seq.clock_mode == i && m->seq.smenu == RFM_MOVE_SM_GLOBAL);   /* (a step again) */
    press(m, MR_CC_BACK);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
    (void)lo;
}

/* Capture: the last phrase (a silence of more than 2 bars ends it), its own tempo in an empty project */
static void test_capture2(void)
{
    rfm_move_t *m = &M;
    int i;
    fresh(m);
    /* an old phrase, 3 bars of silence, then the one to keep */
    pad(m, 6, 100), adv(m, FPS), pad(m, 6, 0);
    adv(m, 3 * 16 * FPS);
    /* played at 100 BPM (7200 frames a 16th at 48 kHz), 8ths: C D E F G A B C (a bar) */
    for (i = 0; i < 8; i++) {
        pad(m, i, 100), adv(m, 7200), pad(m, i, 0), adv(m, 7200);
    }
    adv(m, 7200 * 2);
    press(m, MR_CC_CAPTURE);
    CHECKF(abs(m->seq.bpm10 - 1000) <= 5, "the tempo found: %d", m->seq.bpm10);
    CHECK(m->seq.len[0] == 16 && nnotes_clip(m, 0) == 8 && rfmv_seq_find(m, 0, 6, 9 + 48) < 0);
    CHECK(rfmv_seq_find(m, 0, 0, 48) >= 0 && rfmv_seq_find(m, 0, 2, 50) >= 0 && rfmv_seq_find(m, 0, 14, 60) >= 0);
    CHECK(abs(m->seq.notes[rfmv_seq_find(m, 0, 14, 60)].micro) <= 1);
    rfm_move_seq_play(m, 0);
}

/* Sample: the audio loop, from a bar line to a bar line (whole bars) */
static void test_audio_loop(void)
{
    rfm_move_t *m = &M;
    int i, a = -1, b = -1;
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    press(m, MR_CC_SAMPLE);
    CHECK(m->seq.arec == 1 && !m->seq.start_pending);
    adv(m, FPS);
    clear();
    pad(m, 0, 100), pad(m, 0, 0);                       /* stopped: a note starts nothing (only Play, the owner's) */
    CHECK(!m->seq.start_pending && !m->seq.playing);
    press(m, MR_CC_PLAY);
    CHECK(m->seq.start_pending == 1);
    adv(m, 16 * FPS + 5 * FPS);
    CHECK(m->seq.arec == 2);
    {
        uint8_t out[MR_SCREEN_BYTES];
        rfm_move_screen(m, NULL, out);
        CHECK(px_at(out, 5, 2) && lit(out) > 100);       /* (the wave icon, "Sampling") */
    }
    press(m, MR_CC_SAMPLE);                             /* done at the next bar line: 2 bars */
    CHECK(m->seq.arec == 3);
    adv(m, 16 * FPS);
    for (i = 0; i < nact; i++)
        if (acts[i].a.kind == RFM_MOVE_ACT_AUDIO_REC)
            *(acts[i].a.value ? &a : &b) = (int)acts[i].at;
    CHECKF(b - a == 2 * 16 * (int)FPS && m->seq.arec == 0, "loop %d..%d", a, b);
    for (i = 0; i < nact; i++)
        if (acts[i].a.kind == RFM_MOVE_ACT_AUDIO_REC && !acts[i].a.value)
            CHECK(acts[i].a.index == 2);
    rfm_move_seq_play(m, 0);
}

/* the project blob, version 2's fields; a version 1 blob still loads */
static void test_blob_v2(void)
{
    static uint8_t a[RFM_MOVE_PROJECT_MAX], b[RFM_MOVE_PROJECT_MAX];
    rfm_move_t *m = &M, *m2 = &M2;
    int n, n1;
    fresh(m);
    rfmv_seq_note_put(m, 0, 20, 60, 100, 24, 0);
    rfmv_seq_loop_set(m, 0, 16, 32);
    rfmv_seq_clip_make(m, SEQ_CLIP(2, 3), 1);
    rfmv_seq_lock_set(m, 0, 20, RFM_MOVE_TRIG_COND, RFM_MOVE_COND_NFILL);
    rfmv_seq_lock_set(m, 0, 20, RFM_MOVE_TRIG_JUMP, 200);
    m->seq.tr[3].rate = 7, m->seq.tr[3].groove = 33, m->seq.tr[3].arp.pat = RFM_MOVE_AP_CONDIV, m->seq.tr[3].arp.odist = -7;
    m->seq.rec_mode = RFM_MOVE_RM_STEP, m->seq.rec_style = RFM_MOVE_RS_REPLACE;
    n = rfm_move_project_save(m, a, sizeof a);
    CHECK(n == RFM_MOVE_PROJECT_FIXED + 8 + 2 * 4 && a[4] == RFM_MOVE_PROJECT_VERSION);
    rfm_move_init(m2, NULL, on_act, NULL);
    CHECK(rfm_move_project_load(m2, 1, a, (uint32_t)n) == 0);
    CHECK(m2->seq.lstart[0] == 16 && m2->seq.len[0] == 32 && rfmv_seq_clip_has(m2, 0));
    CHECK(!rfmv_seq_clip_has(m2, SEQ_CLIP(2, 3)));      /* (0.10.0: a clip with no notes or locks: an empty slot again) */
    CHECK(rfmv_seq_trig(m2, 0, 20, RFM_MOVE_TRIG_JUMP) == 200 && m2->seq.tr[3].rate == 7 && m2->seq.tr[3].groove == 33);
    CHECK(m2->seq.tr[3].arp.pat == RFM_MOVE_AP_CONDIV && m2->seq.tr[3].arp.odist == -7);
    CHECK(m2->seq.rec_mode == RFM_MOVE_RM_STEP && m2->seq.rec_style == RFM_MOVE_RS_REPLACE);
    /* a bad trig value, a loop past the end: refused */
    memcpy(b, a, (size_t)n), b[n - 4 - RFM_MOVE_PROJECT_EXT + 0] = 250, refnv(b, (uint32_t)n);
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -9);
    /* version 1: no extension, plain CC locks only */
    fresh(m);
    rfmv_seq_note_put(m, SEQ_CLIP(1, 2), 3, 60, 100, 24, 0);
    n = (int)proj_v15(a, (uint32_t)rfm_move_project_save(m, a, sizeof a));   /* (7 bytes a note before 16) */
    n1 = n - RFM_MOVE_PROJECT_EXT_V15;
    memcpy(b, a, (size_t)n1 - 4), b[4] = 1;
    refnv(b, (uint32_t)n1);
    rfm_move_init(m2, NULL, on_act, NULL);
    CHECK(rfm_move_project_check(b, (uint32_t)n1) == 0 && rfm_move_project_load(m2, 1, b, (uint32_t)n1) == 0);
    CHECK(rfmv_seq_find(m2, SEQ_CLIP(1, 2), 3, 60) >= 0 && rfmv_seq_clip_has(m2, SEQ_CLIP(1, 2)) && m2->seq.tr[0].rate == RFM_MOVE_SEQ_RATE_16);
    CHECK(!rfmv_seq_clip_has(m2, SEQ_CLIP(1, 3)) && m2->seq.lstart[SEQ_CLIP(1, 2)] == 0);
}

/* (0.9.0) a firmware Track held (the merged menu): the steps are the 16 tracks (a tap selects the track for that slot
 * and routes it there, a double tap solos it on that slot only, a hold toggles its route to the slot; Mute + step
 * mutes), each track its own layout and CC numbers; the sequencer's own solo in the engine; Back closes the latest
 * layer, then nothing; a held step's jog, Left / Right and volume knob with their popups */
static void test_tracks16(void)
{
    rfm_move_t *m = &M, *m2 = &M2;
    static uint8_t blob[RFM_MOVE_PROJECT_MAX];
    uint8_t out[MR_SCREEN_BYTES];
    int n, i;
    fresh(m);
    CHECK(m->seq.fx.ffilt[0] >> 2 & 1);                 /* (every track routed to slot 0 at first) */
    track(m, 0, 1);
    tap_step(m, 12);                                    /* a tap: track 13, locked to slot 0 */
    dblgap(m);
    CHECK(m->seq.sel_track == 12 && m->s.mode == RFM_MOVE_MODE_SEQ && rfm_move_seq_lock(m, 0) == 12);
    rfm_move_screen(m, NULL, out);
    write_pbm("move_seq_tracks_held.pbm", out);
    now_ms += 1000;
    tap_step(m, 13), tap_step(m, 13);                   /* (0.9.0) a double tap: track 14 soloed on slot 0 only;
                                                         * (0.12.x) its first press selected track 14; the sequencer's
                                                         * own solo untouched */
    CHECK(m->fsolo[0] == 14 && m->seq.fx.ffilt[0] == 1u << 13 && m->fsolo_save[0] == 0xFFFF && !m->seq.tr[13].solo &&
          m->seq.sel_track == 13 && m->lk_word == LK_SOLO);
    step(m, 2, 1), adv(m, RATE * RFM_MOVE_SEQ_HOLD_MS / 1000 + 256), step(m, 2, 0);   /* a hold: the solo ends, track 3
                                                         * not routed */
    CHECK(!m->fsolo[0] && m->seq.fx.ffilt[0] == (0xFFFF & ~(1u << 2)) && !m->seq.tr[2].mute && m->seq.sel_track == 2);
                                                        /* (0.12.x: its press selected it; un-routed, it stays so) */
    button(m, MR_CC_MUTE, 1), tap_step(m, 2), button(m, MR_CC_MUTE, 0);   /* Mute + step: track 3 muted */
    CHECK(m->seq.tr[2].mute && m->seq.sel_track == 2);
    now_ms += 1000;
    tap_step(m, 13), tap_step(m, 13);                   /* soloed again (the filter without track 3 kept aside) */
    CHECK(m->fsolo[0] == 14 && m->fsolo_save[0] == (0xFFFF & ~(1u << 2)));
    {   /* the LEDs (the merged menu): soloed blue, (0.11.0, the owner's) not routed dark */
        rfm_move_led_t leds[RFM_MOVE_NLEDS];
        int k;
        rfm_move_leds_invalidate(m);
        k = rfm_move_leds(m, leds, RFM_MOVE_NLEDS);
        for (i = 0; i < k; i++) {
            if (!leds[i].cc && leds[i].number == MR_NOTE_STEP0 + 13)
                CHECK(leds[i].b > leds[i].r);
            if (!leds[i].cc && leds[i].number == MR_NOTE_STEP0 + 2)
                CHECK(!leds[i].r && !leds[i].g && !leds[i].b);
        }
    }
    now_ms += 1000;
    tap_step(m, 13), tap_step(m, 13);                   /* on the soloed one: off, the filter back */
    CHECK(!m->fsolo[0] && m->seq.fx.ffilt[0] == (0xFFFF & ~(1u << 2)) && m->lk_word == LK_UNSOLO);
    now_ms += 1000;
    tap_step(m, 12);                                    /* track 13 selected again */
    CHECK(m->seq.sel_track == 12 && rfm_move_seq_lock(m, 0) == 12);
    step(m, 2, 1), adv(m, RATE * RFM_MOVE_SEQ_HOLD_MS / 1000 + 256), step(m, 2, 0);   /* held again: routed */
    CHECK(m->seq.fx.ffilt[0] == 0xFFFF);
    track(m, 0, 0);
    CHECK(m->seq.sel_track == 2 && m->s.mode == RFM_MOVE_MODE_SEQ);   /* (0.12.x: the hold's press selected it) */
    now_ms += 1000;
    track(m, 0, 1), tap_step(m, 12), track(m, 0, 0);    /* track 13 again, for what follows */
    CHECK(m->seq.sel_track == 12 && rfm_move_seq_lock(m, 0) == 12);
    /* the sequencer's own solo (the engine; 0.9.0: no gesture in the merged menu, the API): only the soloed tracks
     * sound */
    rfmv_seq_solo(m, 13, 1);
    rfmv_seq_note_put(m, SEQ_CLIP(0, 0), 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(13, 0), 0, 62, 100, 24, 0);
    clear();
    rfm_move_seq_play(m, 1);
    adv(m, 2 * FPS);
    CHECK(count_on(13, 62) == 1 && count_on(0, 60) == 0);
    rfmv_seq_solo(m, 13, 0);
    adv(m, 16 * FPS);
    CHECK(count_on(0, 60) == 1);
    rfm_move_seq_play(m, 0);
    adv(m, 2 * FPS);
    m->seq.tr[2].mute = 0;
    clear();
    pad(m, 0, 100), pad(m, 0, 0);
    CHECK(find_midi(0x9C, 48, 100, NULL));              /* (track 13 plays channel 13) */
    /* each track its own layout and CC numbers (Shift + step 8, the Layout menu; Track 1 held: the knobs, the steps) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 7), button(m, MR_CC_SHIFT, 0);
    CHECK(m->seq.smenu == RFM_MOVE_SM_LAYOUT);
    jog_click(m), jog(m, 2);                            /* Scale -> Drum (0.13.0: the click edits it) */
    press(m, MR_CC_BACK);
    CHECK(!m->seq.smenu && m->s.mode == RFM_MOVE_MODE_SEQ);
    track(m, 0, 1), knob(m, 0, 5);
    CHECK(m->s.layout == RFM_MOVE_LAYOUT_DRUM && m->s.cc[0][0] == 21);
    now_ms += 1000;
    tap_step(m, 14);                                    /* track 15: its own (the defaults) */
    dblgap(m);
    CHECK(m->seq.sel_track == 14 && m->s.layout == RFM_MOVE_LAYOUT_SCALE && m->s.cc[0][0] == 16);
    now_ms += 1000;
    tap_step(m, 12);
    track(m, 0, 0);
    CHECK(m->s.layout == RFM_MOVE_LAYOUT_DRUM && m->s.cc[0][0] == 21);
    press(m, MR_CC_BACK);                               /* (0.9.0) Back with nothing open: nothing (no flip) */
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && m->s.layout == RFM_MOVE_LAYOUT_DRUM && m->s.cc[0][0] == 21);
    /* the key: GLOBAL (the project's) or TRACK (Keys & Scales, knob 3) */
    button(m, MR_CC_SHIFT, 1), tap_step(m, 8), button(m, MR_CC_SHIFT, 0);
    jog_click(m), jog(m, 2);                            /* D, the project's */
    CHECK(m->seq.root == 2 && m->s.root == 2 && !(m->seq.tr[12].own & 2));
    knob(m, 2, RFM_MOVE_LIST_TICKS), jog(m, -2), jog_click(m), jog(m, 2);   /* TRACK: its own, E (0.13.0: the jog
                                                         * back on the root, edited) */
    CHECK((m->seq.tr[12].own & 2) && m->seq.tr[12].root == 4 && m->seq.root == 2 && m->s.root == 4);
    press(m, MR_CC_BACK);
    track(m, 0, 1), now_ms += 1000, tap_step(m, 0), track(m, 0, 0);   /* track 1: GLOBAL: D */
    CHECK(m->s.root == 2);
    track(m, 0, 1), now_ms += 1000, tap_step(m, 12), track(m, 0, 0);
    CHECK(m->s.root == 4);
    n = rfm_move_project_save(m, blob, sizeof blob);
    rfm_move_init(m2, NULL, on_act, NULL);
    rfm_move_set_mode(m2, RFM_MOVE_MODE_SEQ);
    CHECK(rfm_move_project_load(m2, 2, blob, (uint32_t)n) == 0);
    CHECK(m2->seq.sel_track == 12 && m2->s.layout == RFM_MOVE_LAYOUT_DRUM && m2->s.cc[0][0] == 21 && m2->s.root == 4);
    CHECK(m2->seq.tr[14].layout == RFM_MOVE_LAYOUT_SCALE && m2->seq.root == 2 && (m2->seq.tr[12].own & 2));
    /* Back: the latest layer first (Shift locked, then a Shift menu: Back closes the menu, then the lock) */
    m->s.layout = RFM_MOVE_LAYOUT_SCALE;
    now_ms += 1000;
    press(m, MR_CC_LOOP);                               /* Loop latched (with Shift locked, Loop is FILL) */
    CHECK(m->seq.loop_latch);
    press(m, MR_CC_SHIFT), press(m, MR_CC_SHIFT);
    CHECK(m->seq.shift_lock);
    tap_step(m, 8);                                     /* (Shift locked: Keys & Scales) */
    CHECK(m->seq.smenu == RFM_MOVE_SM_KEYS);
    press(m, MR_CC_BACK);
    CHECK(m->seq.loop_latch && !m->seq.smenu && m->seq.shift_lock);
    press(m, MR_CC_BACK);
    CHECK(m->seq.loop_latch && !m->seq.shift_lock && !(m->seq.mods & SEQ_M_SHIFT));
    press(m, MR_CC_BACK);
    CHECK(!m->seq.loop_latch && m->s.mode == RFM_MOVE_MODE_SEQ);
    rfmv_seq_note_put(m, clip_of(m), 3, 60, 100, 24, 0);
    button(m, MR_CC_COPY, 1), tap_step(m, 3), button(m, MR_CC_COPY, 0);   /* the clipboard's mark */
    CHECK(rfmv_seq_src_step(m, clip_of(m), 3) == 1);
    press(m, MR_CC_BACK);
    CHECK(rfmv_seq_src_step(m, clip_of(m), 3) == 0 && m->s.mode == RFM_MOVE_MODE_SEQ);
    press(m, MR_CC_BACK);                               /* (0.9.0) nothing on: nothing (no flip) */
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ && !m->seq.projects && !m->seq.view);
    /* a held step: the jog the length (LENGTH's popup), Left / Right the micro timing (MICRO's), the volume knob the
     * velocity (VELO's; MASTER untouched) */
    {
        const int c = clip_of(m), mst = m->master;
        int k;
        m->seq.page = 0;
        step(m, 3, 1);
        jog(m, 6);
        k = rfmv_seq_find(m, c, 3, 60);
        CHECK(m->seq.notes[k].len == 36 && m->pop == POP_TRIG && m->pop_i == 6);
        press(m, MR_CC_RIGHT);
        CHECK(m->seq.notes[k].micro == 2 && m->seq.page == 0 && m->pop == POP_TRIG && m->pop_i == 0);
        raw(m, 0x90, 8, 127);                          /* (2026-11-26) the volume knob touched: the held step's
                                                         * velocity shows at once, not MASTER's level */
        CHECK(m->pop == POP_TRIG && m->pop_i == 7 && m->master == mst);
        knob(m, 8, -20);
        CHECK(m->seq.notes[k].vel == 80 && m->master == mst && m->pop == POP_TRIG && m->pop_i == 7);
        raw(m, 0x80, 8, 0);
        rfm_move_screen(m, NULL, out);
        write_pbm("move_seq_pop_velo.pbm", out);
        step(m, 3, 0);
        knob(m, 8, -2);
        CHECK(m->master == mst - 32);                   /* (released: MASTER again) */
        CHECK(rfmv_seq_find(m, c, 3, 60) >= 0);
        adv(m, 4 * FPS);
    }
    CHECK(stuck() == 0);
}

/* the owner's second round: Shift + Tempo taps, the arp's lanes, RESET, QUANT and its recording, Loop's pages cut /
 * copied / pasted, a version 2 project */
static void test_round2(void)
{
    rfm_move_t *m = &M, *m2 = &M2;
    static uint8_t a[RFM_MOVE_PROJECT_MAX], b[RFM_MOVE_PROJECT_MAX];
    int i, n, c;
    fresh(m);
    /* Shift + step 5 (Tempo): a tap each press (and the tempo menu); Shift + Sample: nothing */
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_INTERNAL);
    button(m, MR_CC_SHIFT, 1);
    tap_step(m, 4), now_ms += 500 - 10, tap_step(m, 4), now_ms += 500 - 10, tap_step(m, 4);
    button(m, MR_CC_SHIFT, 0);
    CHECKF(abs(m->seq.bpm10 - 1200) <= 3 && m->seq.smenu == RFM_MOVE_SM_TEMPO, "tapped %d", m->seq.bpm10);
    press(m, MR_CC_BACK);
    button(m, MR_CC_SHIFT, 1), press(m, MR_CC_SAMPLE), button(m, MR_CC_SHIFT, 0);
    CHECK(!m->seq.arec && !m->seq.smenu);
    /* the arp's MOD lane (jog: page 2): step 2 a rest, step 3 the chord; length 3; at 1/16 */
    {
        rfm_move_arp_t *ap = &m->seq.tr[0].arp;
        button(m, MR_CC_SHIFT, 1), tap_step(m, 10), button(m, MR_CC_SHIFT, 0);
        knob(m, 4, RFM_MOVE_LIST_TICKS), knob(m, 1, 3 * RFM_MOVE_LIST_TICKS), knob(m, 2, -RFM_MOVE_LIST_TICKS), knob(m, 7, -10 * RFM_MOVE_LIST_TICKS);   /* ON, 1/16, RANGE 1, QUANT off */
        jog(m, 1);
        CHECK(m->seq.arp_page == 1);
        tap_step(m, 1), knob(m, 0, RFM_MOVE_AL_REST * RFM_MOVE_LIST_TICKS);   /* (0.11.0: a step key: the lane's step) */
        tap_step(m, 2), knob(m, 0, RFM_MOVE_AL_CHORD * RFM_MOVE_LIST_TICKS);
        knob(m, 1, -7 * RFM_MOVE_LIST_TICKS), knob(m, 1, -6 * RFM_MOVE_LIST_TICKS);   /* (knob 2: the lane's length: 3) */
        CHECK(ap->lane[0][1] == RFM_MOVE_AL_REST && ap->lane[0][2] == RFM_MOVE_AL_CHORD && ap->mlen == 3 && ap->quant == 0);
        rest(m);
        rfm_move_screen(m, NULL, (uint8_t[MR_SCREEN_BYTES]){ 0 });
        jog(m, 1);                                      /* the TRANSPOSE lane: step 1 +12 */
        tap_step(m, 0), knob(m, 0, 12);
        CHECK(m->seq.arp_page == 2 && ap->lane[1][0] == 12);
        knob(m, 0, -12);
        press(m, MR_CC_BACK);
        clear();
        pad(m, 0, 100), pad(m, 2, 90);                  /* C3 E3: C3, rest, C3+E3, E3, rest, .. */
        adv(m, 5 * FPS + FPT);
        CHECK(count_on(0, 48) == 3 && count_on(0, 52) == 3);   /* (C, rest, C+E, E, rest, C+E) */
        pad(m, 0, 0), pad(m, 2, 0);
        adv(m, 2 * FPS);
        /* RESET MPAT: the pattern starts again as the MOD lane comes round */
        ap->reset = RFM_MOVE_AR_MPAT, ap->mlen = 2;
        memset(ap->lane[0], 0, sizeof ap->lane[0]);
        clear();
        pad(m, 0, 100), pad(m, 2, 90), pad(m, 4, 80);   /* C E G, UP, a lane of 2: C E C E .. (G never) */
        adv(m, 6 * FPS + FPT);
        CHECK(count_on(0, 48) == 4 && count_on(0, 52) == 3 && count_on(0, 55) == 0);
        pad(m, 0, 0), pad(m, 2, 0), pad(m, 4, 0);
        adv(m, 2 * FPS);
        /* QUANT 1/4 (index 4: 4 a bar): a run starts on the beat */
        ap->reset = RFM_MOVE_AR_NORM, ap->quant = 4;
        adv(m, FPS);                                    /* (off the beat) */
        clear();
        pad(m, 0, 100);
        {
            const uint64_t t0 = base;
            uint64_t at;
            adv(m, 8 * FPS);
            CHECK(find_midi(0x90, 48, 100, &at) && at > t0 && (at - FPT) % (4 * FPS) == 0);   /* (tick n: frame (n + 1) x 250) */
        }
        pad(m, 0, 0);
        adv(m, 2 * FPS);
        /* recording: (0.14.0, the owner's 2026-11-24) the notes played go into the clip, with their real lengths (the
         * clip then feeds the arp: arpeggiated once); before 0.14.0 the arp's notes were recorded */
        ap->quant = 10, ap->mlen = 16;                  /* (QUANT 1/16: on the steps) */
        rfmv_seq_clip_clear(m, 0);
        m->seq.rec_mode = RFM_MOVE_RM_RECORD;
        rfm_move_seq_play(m, 1);
        adv(m, FPS / 2);
        press(m, MR_CC_REC);
        adv(m, 2 * FPS);
        pad(m, 0, 100), pad(m, 2, 90);
        adv(m, 4 * FPS + FPT);
        pad(m, 0, 0), pad(m, 2, 0);
        press(m, MR_CC_REC);
        c = nnotes_clip(m, 0);
        CHECKF(c == 2, "the notes played recorded: %d notes", c);
        for (i = 0; i < m->seq.nnotes; i++)
            CHECKF(m->seq.notes[i].len >= 4 * 24 - 2 && m->seq.notes[i].len <= 5 * 24 && m->seq.notes[i].vel >= 90,
                   "len %d", m->seq.notes[i].len);     /* (held four steps and a tick) */
        rfm_move_seq_play(m, 0);
        ap->mode = RFM_MOVE_AM_OFF;
        adv(m, 2 * FPS);
        CHECK(stuck() == 0);
    }
    /* Loop on: Delete / Copy + a page work as on steps (a page clipboard of their own) */
    fresh(m);
    rfmv_seq_note_put(m, 0, 2, 60, 100, 24, 0);
    rfmv_seq_note_put(m, 0, 16 + 5, 62, 100, 24, 0);
    rfmv_seq_lock_set(m, 0, 16 + 5, 20, 99);
    rfmv_seq_loop_set(m, 0, 0, 64);
    press(m, MR_CC_LOOP);                               /* (latched) */
    button(m, MR_CC_DELETE, 1), tap_step(m, 1), button(m, MR_CC_DELETE, 0);   /* page 2: cut (an X) */
    CHECK(rfmv_seq_find(m, 0, 21, 62) < 0 && rfmv_seq_lock_get(m, 0, 21, 20) < 0 && rfmv_seq_src_page(m, 0, 1) == 2);
    {
        uint8_t out[MR_SCREEN_BYTES];
        rfm_move_screen(m, NULL, out);
        write_pbm("move_seq_page_cut.pbm", out);
    }
    button(m, MR_CC_DELETE, 1), tap_step(m, 3), button(m, MR_CC_DELETE, 0);   /* page 4 (empty): pasted */
    CHECK(rfmv_seq_find(m, 0, 48 + 5, 62) >= 0 && rfmv_seq_lock_get(m, 0, 53, 20) == 99 && !rfmv_seq_src_page(m, 0, 1));
    button(m, MR_CC_COPY, 1), tap_step(m, 0), button(m, MR_CC_COPY, 0);       /* page 1: copied (dashed) */
    CHECK(rfmv_seq_src_page(m, 0, 0) == 1 && rfmv_seq_find(m, 0, 2, 60) >= 0);
    button(m, MR_CC_COPY, 1), tap_step(m, 3), button(m, MR_CC_COPY, 0);       /* (a full page: copied again) */
    CHECK(rfmv_seq_src_page(m, 0, 3) == 1);
    button(m, MR_CC_COPY, 1), tap_step(m, 0), tap_step(m, 1), tap_step(m, 2), button(m, MR_CC_COPY, 0);
    CHECK(rfmv_seq_src_page(m, 0, 0) == 1);             /* (page 1 again, then pages 2, 3: pasted) */
    CHECK(rfmv_seq_find(m, 0, 16 + 2, 60) >= 0 && rfmv_seq_find(m, 0, 32 + 2, 60) >= 0);
    CHECK(m->seq.clip_kind == 0 && m->seq.page == 0);   /* (the step clipboard untouched) */
    press(m, MR_CC_BACK);                               /* the page clipboard's mark, then the latch */
    CHECK(!rfmv_seq_src_page(m, 0, 0) && m->seq.loop_latch);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.loop_latch);
    press(m, MR_CC_UNDO);
    CHECK(rfmv_seq_find(m, 0, 32 + 2, 60) < 0);
    /* a version 2 project (the shorter arp, no per-track key) still loads */
    fresh(m);
    rfmv_seq_note_put(m, 0, 1, 60, 100, 24, 0);
    m->seq.tr[2].arp.pat = RFM_MOVE_AP_DIV, m->seq.tr[2].groove = 40;
    n = (int)proj_v15(a, (uint32_t)rfm_move_project_save(m, a, sizeof a));   /* (7 bytes a note before 16) */
    {
        const int body = n - 4 - RFM_MOVE_PROJECT_EXT_V15, x = body;   /* (as proj_v15 made it) */
        const int pre = RFM_MOVE_SEQ_CLIPS + RFM_MOVE_SEQ_CLIPS / 8 + 2 * RFM_MOVE_SEQ_TRACKS;
        int o = 0, t;
        memcpy(b, a, (size_t)body + pre), o = body + pre;
        for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++, o += RFM_MOVE_ARP_BYTES_V2)
            memcpy(b + o, a + x + pre + t * RFM_MOVE_ARP_BYTES, RFM_MOVE_ARP_BYTES_V2);
        memcpy(b + o, a + x + pre + RFM_MOVE_SEQ_TRACKS * RFM_MOVE_ARP_BYTES, RFM_MOVE_SEQ_TRACKS * 33);
        o += RFM_MOVE_SEQ_TRACKS * 33;
        b[4] = 2, b[15] = b[16] = b[17] = 0;
        refnv(b, (uint32_t)o + 4);
        rfm_move_init(m2, NULL, on_act, NULL);
        CHECK(o + 4 == n - (RFM_MOVE_PROJECT_EXT_V15 - RFM_MOVE_PROJECT_EXT_V2));
        CHECK(rfm_move_project_check(b, (uint32_t)o + 4) == 0 && rfm_move_project_load(m2, 1, b, (uint32_t)o + 4) == 0);
        CHECK(rfmv_seq_find(m2, 0, 1, 60) >= 0 && m2->seq.tr[2].arp.pat == RFM_MOVE_AP_DIV && m2->seq.tr[2].arp.mlen == 16);
        CHECK(m2->seq.tr[2].groove == 40 && (m2->seq.tr[2].own & 1) && rfmv_seq_groove_of(m2, 2) == 40);   /* (its own) */
    }
}

/* the owner's session view: a column a track; the 2 steps under a column stop / mute its track; a knob touched
 * selects its column's track (turning does nothing); step 16 stops every clip (0.10.0; it was Shift + Play) */
static void test_session2(void)
{
    rfm_move_t *m = &M;
    rfm_move_led_t leds[RFM_MOVE_NLEDS];
    int i, n;
    fresh(m);
    rfmv_seq_note_put(m, SEQ_CLIP(0, 0), 0, 60, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(0, 1), 0, 62, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(2, 0), 0, 64, 100, 24, 0);
    press(m, MR_CC_MENU);
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 4 * FPS);
    /* (0.10.0, Control Live's) steps 5 / 6 (column 3): select track 3, stop it (at the bar) */
    tap_step(m, 4);
    CHECK(m->seq.sel_track == 2 && m->seq.tr[2].queued == SEQ_NONE);
    tap_step(m, 5);
    CHECK(m->seq.tr[2].queued == SEQ_STOP && !m->seq.tr[2].mute);
    rfm_move_leds_invalidate(m);
    n = rfm_move_leds(m, leds, RFM_MOVE_NLEDS);
    for (i = 0; i < n; i++) {
        if (!leds[i].cc && leds[i].number == MR_NOTE_STEP0 + 4)
            CHECK(leds[i].r == 255 && leds[i].g == 208 && leds[i].b == 0);   /* (the selected track: its colour, full) */
        if (!leds[i].cc && leds[i].number == MR_NOTE_STEP0 + 1)
            CHECK(leds[i].r == 255 && leds[i].g == 255);       /* (track 1 plays: its stop lit) */
        if (!leds[i].cc && leds[i].number == MR_NOTE_STEP0 + 3)
            CHECK(leds[i].r < 20);                             /* (track 2: nothing to stop) */
    }
    /* a knob touched: its column's track; turning: nothing */
    clear();
    raw(m, 0x90, 2, 127);                               /* (knob 3 touched) */
    CHECK(m->seq.sel_track == 2);
    knob(m, 2, 5);
    CHECK(count_midi(0xB2, -1) == 0 && count_midi(0xB0, -1) == 0);
    raw(m, 0x80, 2, 0);
    /* a tap: at the next bar (queued); a double tap on a clip not playing: the same (the owner's: everything
     * launches at the next bar) */
    adv(m, FPS);
    now_ms += 1000;
    pad(m, 16, 100), pad(m, 16, 0);                     /* track 1, scene 2 */
    CHECK(m->seq.tr[0].queued == 1 && m->seq.tr[0].active == 0);
    pad(m, 16, 100), pad(m, 16, 0);                     /* (again, at once: a double click: 0.11.0, the owner's: it
                                                         * plays now, not at the bar) */
    CHECK(m->seq.tr[0].queued == SEQ_NONE && m->seq.tr[0].active == 1);
    clear();
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].active == 1 && find_midi(0x90, 62, 100, NULL) && !find_midi(0x90, 60, -1, NULL));
    /* (0.13.0, the owner's: "While a clip is playing if you double click on it it should stop") a double click on
     * the playing clip: it stops now (0.11.0 played it on); a click launches it again at the bar; its stop step
     * stops it at the next bar */
    now_ms += 1000;
    pad(m, 16, 100), pad(m, 16, 0);
    CHECK(m->seq.tr[0].queued == SEQ_NONE && m->seq.tr[0].active == 1);   /* (the first click: it plays on) */
    pad(m, 16, 100), pad(m, 16, 0);
    CHECK(m->seq.tr[0].queued == SEQ_NONE && m->seq.tr[0].active == -1);
    now_ms += 1000;
    pad(m, 16, 100), pad(m, 16, 0);
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].queued == SEQ_NONE && m->seq.tr[0].active == 1);
    now_ms += 1000;
    tap_step(m, 1);
    CHECK(m->seq.tr[0].queued == SEQ_STOP && m->seq.tr[0].active == 1);
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].active == -1);
    pad(m, 16, 100), pad(m, 16, 0);                     /* (again: playing at the next bar, for what follows) */
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].active == 1);
    /* (0.10.0) step 16 (session): every clip stops at the bar (before: Shift + Play, which restarts the clips now) */
    tap_step(m, 15);
    CHECK(m->seq.playing && m->seq.tr[0].queued == SEQ_STOP);
    adv(m, 16 * FPS);
    CHECK(m->seq.tr[0].active == -1 && m->seq.tr[2].active == -1);
    rfm_move_seq_play(m, 0);
    adv(m, 2 * FPS);
    CHECK(stuck() == 0);
}

/* list-type menu knobs: one item every RFM_MOVE_LIST_TICKS ticks (the rest kept; a turn back or a release forgets
 * it); projects mode from FM-1 mode (Track 4 + step 1): its own LEDs, Play plays the selected project */
static void test_round4(void)
{
    rfm_move_t *m = &M;
    rfm_move_led_t leds[RFM_MOVE_NLEDS];
    int i, n, k;
    fresh(m);
    button(m, MR_CC_SHIFT, 1), tap_step(m, 8), button(m, MR_CC_SHIFT, 0);   /* Keys & Scales */
    knob(m, 1, RFM_MOVE_LIST_TICKS - 1);
    CHECK(m->s.scale == 0);                             /* (not yet a whole item) */
    knob(m, 1, 1);
    CHECK(m->s.scale == 1);
    knob(m, 1, 3), knob(m, 1, -1);                      /* (a turn back forgets the 3) */
    CHECK(m->s.scale == 1 && m->list_acc[1] == -1);
    raw(m, 0x90, 1, 127), raw(m, 0x80, 1, 0);           /* (a touch released forgets the -1) */
    CHECK(m->list_acc[1] == 0);
    knob(m, 0, 2 * RFM_MOVE_LIST_TICKS);                /* the root: two items */
    CHECK(m->s.root == 2);
    jog_click(m), jog(m, 1);                            /* (the jog stays 1:1; 0.13.0: knob 1 took the jog's cursor,
                                                         * its click edits the root) */
    CHECK(m->s.root == 3);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.smenu && m->s.mode == RFM_MOVE_MODE_SEQ);
    /* FM-1 layout (0.9.0: Track 1 held + pad 24), Track 4 held + step 1 (Shift + step 1): the projects grid; the
     * pads are the projects (no FM-1 key), their LEDs */
    answer_m = m, answer_sync = 1;
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    rfm_move_project_flush(m);
    track(m, 0, 1), pad(m, 24, 100), pad(m, 24, 0), track(m, 0, 0);
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1);
    track(m, 3, 1), tap_step(m, 0), track(m, 3, 0);
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1 && m->seq.projects);
    clear();
    pad(m, 16, 100), pad(m, 16, 0);                     /* (slot 9: a new, empty project; no FM-1 key) */
    CHECK(count_kind(RFM_MOVE_ACT_KEY) == 0 && rfm_move_project_slot(m) == 8);
    rfm_move_leds_invalidate(m);
    n = rfm_move_leds(m, leds, RFM_MOVE_NLEDS);
    for (i = 0, k = 0; i < n; i++) {
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 16)
            k += leds[i].r == leds[i].g && leds[i].g == leds[i].b && leds[i].r > 80;   /* (slot 9, the open one: 0.14.0 white) */
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 24)
            k += leds[i].r == 59 && leds[i].g == 8;     /* (slot 1: its colour, dim) */
        if (!leds[i].cc && leds[i].number == MR_NOTE_PAD0 + 5)
            k += 10 * (leds[i].r || leds[i].g || leds[i].b);   /* (an empty slot: off) */
    }
    CHECK(k == 2);
    /* Play: the selected project plays; again: stops */
    pad(m, 24, 100), pad(m, 24, 0);                     /* slot 1 (stored): it loads */
    press(m, MR_CC_PLAY);
    CHECK(m->seq.start_pending == 1 || m->seq.play_after_load);
    clear();
    adv(m, 2 * FPS);
    CHECK(m->seq.playing && find_midi(0x90, 60, 100, NULL));
    press(m, MR_CC_PLAY);
    CHECK(!m->seq.playing);
    press(m, MR_CC_BACK);
    CHECK(!m->seq.projects && m->s.mode == RFM_MOVE_MODE_FM1);
    adv(m, 2 * FPS);
    answer_m = NULL, answer_sync = 0;
}

/* the owner's: only Play starts or stops the transport. Every other input, stopped, leaves it stopped (the one
 * exception, Rec armed in Capture mode's first note, is not swept here) */
static void stopped_chk(rfm_move_t *m, const char *what, int i, int *ok)
{
    if (m->seq.playing || m->seq.start_pending) {
        CHECKF(0, "started by %s %d", what, i);
        *ok = 0;
        rfm_move_seq_play(m, 0);
    }
}
static void test_only_play_starts(void)
{
    rfm_move_t *m = &M;
    int i, k, v, ok = 1;
#define STOPPED(what) stopped_chk(m, what, i, &ok)
    for (v = 0; v < 2; v++) {                           /* track view, session view */
        fresh(m);
        m->seq.rec_mode = RFM_MOVE_RM_RECORD;
        if (v)
            press(m, MR_CC_MENU);
        for (i = 0; i < 16; i++) {
            tap_step(m, i), STOPPED("step tap");
            tap_step(m, i), tap_step(m, i), STOPPED("step double tap");
            step(m, i, 1), adv(m, FPS * 4), step(m, i, 0), STOPPED("step hold");
        }
        for (i = 0; i < RFM_MOVE_NPADS; i++) {
            if (v && i % 8 == 7) {                      /* (0.11.0, the owner's) session view's scene pads: the one
                                                         * exception: a scene plays from stopped */
                pad(m, i, 100), pad(m, i, 0);
                CHECKF(m->seq.playing || m->seq.start_pending, "scene pad %d starts", i);
                rfm_move_seq_play(m, 0);
                now_ms += 1000;
                button(m, MR_CC_SHIFT, 1), pad(m, i, 100), pad(m, i, 0), button(m, MR_CC_SHIFT, 0), STOPPED("Shift + scene pad");
                now_ms += 1000;
                continue;
            }
            pad(m, i, 100), pad(m, i, 0), STOPPED("pad");
            pad(m, i, 100), pad(m, i, 0), STOPPED("pad double tap");
            pad(m, i, 90), adv(m, FPS * 4), pad(m, i, 0), STOPPED("pad hold");
            button(m, MR_CC_SHIFT, 1), pad(m, i, 100), pad(m, i, 0), button(m, MR_CC_SHIFT, 0), STOPPED("Shift + pad");
        }
        for (i = 0; i < 16; i++) {                      /* the Shift shortcuts and their menus */
            if (i == 0)
                continue;                               /* (projects: their own test) */
            button(m, MR_CC_SHIFT, 1), tap_step(m, i), button(m, MR_CC_SHIFT, 0), STOPPED("Shift + step");
            jog(m, 1), STOPPED("menu jog");
            for (k = 0; k < 8; k++)
                knob(m, k, 3);
            STOPPED("menu knobs");
            pad(m, 3, 100), pad(m, 3, 0), STOPPED("menu pad");
            press(m, MR_CC_BACK), STOPPED("Back");       /* (0.9.0: the menu closed, or nothing: no flip) */
            CHECK(m->s.mode == RFM_MOVE_MODE_SEQ);
        }
        press(m, MR_CC_CAPTURE), STOPPED("Capture");
        press(m, MR_CC_SAMPLE), pad(m, 0, 100), pad(m, 0, 0), press(m, MR_CC_SAMPLE), STOPPED("Sample");
        press(m, MR_CC_REC), pad(m, 2, 100), pad(m, 2, 0), STOPPED("Rec armed (Record)");
        press(m, MR_CC_REC);
        i = 0;
        for (k = 0; k < 4; k++) {                       /* (0.9.0) the merged menu: Track 1 + step (a tap, a double
                                                         * tap: the firmware's solo, twice: off; a hold) */
            now_ms += 1000;
            track(m, 0, 1), tap_step(m, k), track(m, 0, 0), STOPPED("Track 1 + step");
            now_ms += 1000;
            track(m, 0, 1), tap_step(m, k), tap_step(m, k), STOPPED("Track 1 + step double tap");
            now_ms += 1000;
            tap_step(m, k), tap_step(m, k), track(m, 0, 0), STOPPED("Track 1 + step double tap again");
            CHECK(!m->fsolo[0]);
            track(m, 0, 1), step(m, k, 1), adv(m, FPS * 4), step(m, k, 0), track(m, 0, 0), STOPPED("Track 1 + step hold");
        }
        rfm_move_seq_play(m, 0);
    }
    CHECK(ok);
#undef STOPPED
}

/* Loop's pages on the step LEDs (the owner's bug: page 1 always lit): loop 3..6, page 4 shown, page 5 playing, a
 * note on page 7: 3 and 6 the track's colour, 4 white, 5 the playhead's (pulsing), 1 2 and 7 dim, 8..16 off */
static void test_loop_page_leds(void)
{
    rfm_move_t *m = &M;
    rfmv_rgb_t c[L_WHITE0];
    uint8_t w[13];
    int i, pos;
    fresh(m);
    rfmv_seq_note_put(m, 0, 100, 60, 100, RFM_MOVE_SEQ_TPS, 0);   /* (page 7) */
    rfmv_seq_note_put(m, 0, 40, 60, 100, RFM_MOVE_SEQ_TPS, 0);
    rfmv_seq_loop_set(m, 0, 32, 64);                    /* pages 3..6 */
    m->seq.page = 3;
    press(m, MR_CC_PLAY);
    adv(m, 33 * FPS + FPS / 2);
    pos = rfmv_seq_clip_pos(m, 0);
    CHECKF(pos / 16 == 4, "pos %d", pos);
    press(m, MR_CC_LOOP);                               /* (latched: the pages) */
    rfmv_seq_leds(m, c, w);
    CHECK(c[L_STEP0 + 2].r == c[L_STEP0 + 5].r && c[L_STEP0 + 2].g == c[L_STEP0 + 5].g && c[L_STEP0 + 2].b == c[L_STEP0 + 5].b &&
          (c[L_STEP0 + 2].r | c[L_STEP0 + 2].g | c[L_STEP0 + 2].b) && !(c[L_STEP0 + 2].r == c[L_STEP0 + 2].g && c[L_STEP0 + 2].g == c[L_STEP0 + 2].b));
    CHECK(c[L_STEP0 + 3].r == 255 && c[L_STEP0 + 3].g == 255 && c[L_STEP0 + 3].b == 255);   /* (shown) */
    CHECK((c[L_STEP0 + 4].r | c[L_STEP0 + 4].g | c[L_STEP0 + 4].b) &&
          memcmp(&c[L_STEP0 + 4], &c[L_STEP0 + 3], sizeof c[0]));   /* (playing: its own) */
    for (i = 0; i < 16; i++) {
        const rfmv_rgb_t v = c[L_STEP0 + i];
        if (i == 0 || i == 1 || i == 6)
            CHECKF(v.r && v.r == v.g && v.g == v.b && v.r <= 60, "page %d dim (%d)", i + 1, v.r);
        else if (i >= 7)
            CHECKF(!v.r && !v.g && !v.b, "page %d off", i + 1);
    }
    press(m, MR_CC_LOOP);
    rfm_move_seq_play(m, 0);
}

/* the owner's: Capture mode, playing, the clip empty: Rec records at once from the bar line at or before it (notes
 * keep their place); Rec again ends it at the nearest bar line, the clip that long. A clip with steps: as before */
static void test_capture_playing(void)
{
    rfm_move_t *m = &M;
    int lo, i;
    fresh(m);
    CHECK(m->seq.rec_mode == RFM_MOVE_RM_CAPTURE);
    press(m, MR_CC_PLAY);
    adv(m, 16 * FPS + 5 * FPS + FPS / 2);              /* bar 2, step 6 */
    press(m, MR_CC_REC);
    CHECK(m->seq.srec == 2 && m->seq.rec && m->seq.tr[0].t0 == RFM_MOVE_SEQ_BAR && m->seq.tr[0].grow == 1);
    adv(m, 2 * FPS + FPS / 2);                         /* step 9 of the take's first bar */
    pad(m, 0, 100), adv(m, FPS / 2), pad(m, 0, 0);
    i = rfmv_seq_find(m, 0, 8, 48);
    CHECKF(i >= 0, "the note at step 9 (where it was played in the bar)");
    adv(m, 2 * 16 * FPS + 2 * FPS);                    /* the take's 3rd bar, step 4: the nearest bar line ends 3 bars */
    press(m, MR_CC_REC);
    adv(m, FPS);
    CHECKF(!m->seq.srec && m->seq.len[0] == 48 && rfmv_seq_find(m, 0, 8, 48) >= 0, "len %d", m->seq.len[0]);
    rfm_move_seq_play(m, 0);
    /* a clip with steps, playing: Rec records into it as before */
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    press(m, MR_CC_PLAY), adv(m, 4 * FPS);
    press(m, MR_CC_REC);
    CHECK(!m->seq.srec && m->seq.len[0] == 16 && rfmv_seq_range(m, 0, 0, &lo) > lo);
    rfm_move_seq_play(m, 0);
    /* a step held: its notes heard when stopped; playing, nothing extra (the owner's) */
    fresh(m);
    rfmv_seq_note_put(m, 0, 9, 70, 100, 24, 0);
    clear();
    step(m, 9, 1), step(m, 9, 0);
    CHECK(count_midi(0x90, 70) == 1);                   /* (stopped: previewed) */
    rfmv_seq_note_put(m, 0, 9, 70, 100, 24, 0);        /* (the tap cleared it: again) */
    rfmv_seq_loop_set(m, 0, 0, 32), m->seq.page = 1;    /* (playing page 1: step 9 of page 2 does not sound) */
    rfmv_seq_note_del(m, 0, 9, 70), rfmv_seq_note_put(m, 0, 25, 70, 100, 24, 0);
    press(m, MR_CC_PLAY);
    clear();
    step(m, 9, 1);
    CHECK(rfmv_seq_range(m, 0, 25, &lo) > lo && count_midi(0x90, 70) == 0);   /* (playing: no preview) */
    step(m, 9, 0);
    rfm_move_seq_play(m, 0);
    /* (0.12.0, q2) Delete held + Play: the clip cleared (steps, locks; the length kept), "Clip Cleared", one undo;
     * the transport as it was. Shift + step 13: nothing (its icon dark) */
    fresh(m);
    rfmv_seq_loop_set(m, 0, 0, 32);
    rfmv_seq_note_put(m, 0, 3, 60, 100, 24, 0), rfmv_seq_note_put(m, 0, 20, 62, 100, 24, 0);
    rfmv_seq_lock_set(m, 0, 3, RFM_MOVE_TRIG_CHANCE, 50);
    {
        uint8_t ic[16];
        button(m, MR_CC_SHIFT, 1), rfmv_shift_icons(m, ic), tap_step(m, 12), button(m, MR_CC_SHIFT, 0);
        CHECK(ic[12] == 0 && nnotes_clip(m, 0) == 2);  /* (no shortcut: dark, dead) */
    }
    button(m, MR_CC_DELETE, 1), press(m, MR_CC_PLAY), button(m, MR_CC_DELETE, 0);
    CHECK(!m->seq.playing && !m->seq.start_pending);
    CHECK(nnotes_clip(m, 0) == 0 && rfmv_seq_trig(m, 0, 3, RFM_MOVE_TRIG_CHANCE) < 0 && m->seq.len[0] == 16 &&
          m->seq.lstart[0] == 0);                       /* (0.14.0, the owner's: one bar again) */
    CHECK(m->seq.msg == SEQ_MSG_CLIPCLEAR && !strcmp(rfmv_seq_msg_text(m), "Clip"));
    press(m, MR_CC_UNDO);
    CHECK(nnotes_clip(m, 0) == 2 && rfmv_seq_trig(m, 0, 3, RFM_MOVE_TRIG_CHANCE) == 50 && m->seq.len[0] == 32);
}

/* REPEAT (the owner's): a step plays again on its next n steps, as if copied there (the steps under them skipped),
 * its condition and chance decided once for all of them; it stops at the loop's end */
static int on_at(int note, uint64_t t0, int step)      /* a note on of `note` at that step's frame */
{
    int i;
    for (i = 0; i < nact; i++)
        if (acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.bytes[0] == 0x90 && acts[i].a.bytes[1] == note &&
            acts[i].at == t0 + (uint64_t)step * FPS)
            return 1;
    return 0;
}
static void test_repeat(void)
{
    rfm_move_t *m = &M;
    int s;
    uint64_t b0;
    fresh(m);
    rfmv_seq_note_put(m, 0, 2, 60, 100, 12, 0);
    for (s = 3; s <= 5; s++)
        rfmv_seq_note_put(m, 0, s, 62, 100, 12, 0);   /* (under the repeats: skipped) */
    rfmv_seq_note_put(m, 0, 6, 64, 100, 12, 0);
    rfmv_seq_note_put(m, 0, 0, 65, 100, 12, 0);
    rfmv_seq_note_put(m, 0, 14, 67, 100, 12, 0);
    rfmv_seq_lock_set(m, 0, 2, RFM_MOVE_TRIG_FUNC, RFM_MOVE_FN_REPEAT);
    rfmv_seq_lock_set(m, 0, 2, RFM_MOVE_TRIG_REPEAT, 3);
    rfmv_seq_lock_set(m, 0, 14, RFM_MOVE_TRIG_FUNC, RFM_MOVE_FN_REPEAT);
    rfmv_seq_lock_set(m, 0, 14, RFM_MOVE_TRIG_REPEAT, 5);   /* (past the loop's end: it stops there) */
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 16 * FPS + FPS / 2);
    CHECK(on_at(60, b0, 2) && on_at(60, b0, 3) && on_at(60, b0, 4) && on_at(60, b0, 5) && !on_at(60, b0, 6));
    CHECK(count_midi(0x90, 62) == 0 && on_at(64, b0, 6));
    CHECK(on_at(67, b0, 14) && on_at(67, b0, 15) && on_at(65, b0, 16));   /* (14, 15, then the loop's start) */
    rfm_move_seq_play(m, 0);
    /* its condition: 1:2 (the first of two passes): the second pass plays neither it nor its copies, nor the steps
     * under them */
    rfmv_seq_lock_set(m, 0, 2, RFM_MOVE_TRIG_COND, 1);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 2 * 16 * FPS);
    CHECK(on_at(60, b0, 2) && on_at(60, b0, 5) && !on_at(60, b0, 18) && !on_at(60, b0, 21) && count_midi(0x90, 62) == 0);
    rfm_move_seq_play(m, 0);
    /* the TRIG page: Function "Repeat", the amount its n (1..16), in the defaults too */
    fresh(m);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    while (!m->seq.trig)
        jog(m, -1);
    step(m, 0, 1);
    knob(m, 4, RFM_MOVE_FN_REPEAT * RFM_MOVE_LIST_TICKS), knob(m, 5, 2);
    step(m, 0, 0);
    CHECK(rfmv_seq_trig(m, 0, 0, RFM_MOVE_TRIG_FUNC) == RFM_MOVE_FN_REPEAT && rfmv_seq_trig(m, 0, 0, RFM_MOVE_TRIG_REPEAT) == 3);
    knob(m, 4, RFM_MOVE_FN_REPEAT * RFM_MOVE_LIST_TICKS), knob(m, 5, 3);   /* (no step held: the defaults) */
    CHECK(rfmv_seq_tdef_val(m, 4) == RFM_MOVE_FN_REPEAT && rfmv_seq_tdef_val(m, 5) == 4);
    jog(m, 1);
    tap_step(m, 7);
    CHECK(rfmv_seq_trig(m, 0, 7, RFM_MOVE_TRIG_FUNC) == RFM_MOVE_FN_REPEAT && rfmv_seq_trig(m, 0, 7, RFM_MOVE_TRIG_REPEAT) == 4);
    {                                                   /* (a project keeps it) */
        static uint8_t blob[RFM_MOVE_PROJECT_MAX];
        const int nb = rfm_move_project_save(m, blob, sizeof blob);
        CHECK(rfm_move_project_check(blob, (uint32_t)nb) == 0);
    }
}

/* (0.5.1, the owner's bug: "8 bars played, 2 bars recorded") 8 bars played in real time (120 BPM, 48 kHz blocks of
 * 128): a note a beat (4 pads in turn), or a 4-note chord a step. fw_period: a firmware's F8 every that many frames
 * meanwhile (0 none); fa: its transport started (FA) first */
static void play_bars(rfm_move_t *m, int bars, int chords, uint32_t fw_period, int fa)
{
    const uint32_t every = chords ? FPS : 4 * FPS, total = (uint32_t)bars * 16 * FPS;
    uint32_t t = 0, next_clk = 0;
    int held = 0;
    if (fa)
        clock_in(m, 0xFA);
    while (t < total) {
        const uint32_t n = 128;
        if (t % every < n) {                            /* (a block holding the beat or step: the pads at its start) */
            int p;
            for (p = 0; p < (chords ? 4 : 1); p++)
                pad(m, chords ? p : (int)(t / every) % 4, 100);
            held = 1;
        } else if (held && t % every >= every / 2) {
            int p;
            for (p = 0; p < 4; p++)
                pad(m, p, 0);
            held = 0;
        }
        rfm_move_seq_advance(m, n, RATE);
        base += n, t += n;
        while (fw_period && next_clk < t)
            clock_in(m, 0xF8), next_clk += fw_period;
        if (nact > 6000)
            clear();
    }
    if (held) {
        int p;
        for (p = 0; p < 4; p++)
            pad(m, p, 0);
    }
}
static void test_record_8_bars(void)
{
    rfm_move_t *m = &M;
    int run;
    for (run = 0; run < 3; run++) {                     /* the internal clock; a firmware's F8 at a quarter of the
                                                         * tempo, not started (no FA); the same with FA in EXT */
        fresh(m);
        CHECK(m->seq.clock_mode == RFM_MOVE_CLOCK_INTERNAL);   /* (0.5.5: the default) */
        if (run)
            rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
        press(m, MR_CC_PLAY), adv(m, 128);
        press(m, MR_CC_REC);                            /* (Capture mode, playing, the clip empty: at once) */
        CHECK(m->seq.srec == 2 && m->seq.tr[0].t0 == 0);
        play_bars(m, 8, 0, run ? 4 * FPT * 4 : 0, 0);  /* (a clock is 4 ticks: FPT * 4; a quarter as often) */
        CHECKF(!m->seq.following, "run %d: a firmware's F8 alone (no FA) is not followed in AUTO", run);
        press(m, MR_CC_REC);
        adv(m, FPS);
        CHECKF(m->seq.len[0] == 128 && nnotes_clip(m, 0) == 32, "run %d: len %d, %d notes", run, m->seq.len[0],
               nnotes_clip(m, 0));
        rfm_move_seq_play(m, 0);
    }
    /* EXT (the user's choice): the firmware's clock is followed, a quarter as fast: what was played over 8 bars of
     * real time lands in 2 bars of its clock (as the owner saw: the sequencer was following) */
    fresh(m);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    press(m, MR_CC_PLAY);
    play_bars(m, 1, 0, 4 * FPT * 4, 0);
    CHECK(m->seq.following && rfm_move_seq_bpm10(m) < 400);
    rfm_move_seq_play(m, 0);
    /* AUTO, the firmware's transport started (FA) with a steady clock: followed (0.5.5: from its next bar); its stop
     * (FC): ours again */
    fresh(m);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
    play_bars(m, 2, 0, 4 * FPT, 1);
    CHECK(m->seq.following && m->seq.playing && rfm_move_seq_bpm10(m) > 1150 && rfm_move_seq_bpm10(m) < 1250);
    clock_in(m, 0xFC);
    CHECK(!m->seq.following && !m->seq.playing);
    clock_in(m, 0xF8), clock_in(m, 0xF8);               /* (clocks after its stop: not followed) */
    CHECK(!m->seq.following);
    /* Capture: 8 bars of 4-note chords a step (1024 pad events), stopped: all of it; 12 bars (1536, past 0.5.0's
     * 1024-event buffer, which kept the last 8): all of it */
    fresh(m);
    play_bars(m, 8, 1, 0, 0);
    adv(m, 4 * FPS);
    CHECK(m->seq.ncap == 8 * 16 * 4 * 2);
    press(m, MR_CC_CAPTURE);
    CHECKF(m->seq.len[0] == 128 && nnotes_clip(m, 0) == 8 * 16 * 4, "len %d, %d notes", m->seq.len[0], nnotes_clip(m, 0));
    fresh(m);
    play_bars(m, 12, 1, 0, 0);
    adv(m, 4 * FPS);
    CHECK(m->seq.ncap == 12 * 16 * 4 * 2);
    press(m, MR_CC_CAPTURE);
    CHECKF(m->seq.len[0] == 192 && nnotes_clip(m, 0) == 12 * 16 * 4, "len %d, %d notes", m->seq.len[0], nnotes_clip(m, 0));
}

/* (0.5.5) the sequencer's own clock: INT by default; AUTO follows a master only (a start and 24 steady clocks); EXT
 * lets go of what sounds when the clock stops, and a burst of clocks skips ahead without sounding */
static uint8_t g_pj[RFM_MOVE_PROJECT_MAX];
static void test_clock_055(void)
{
    rfm_move_t *m = &M;
    int i, n;
    /* AUTO, a looper's FA and FC with no clock: the transport stays ours, on its own clock */
    fresh(m);
    CHECK(m->seq.clock_mode == RFM_MOVE_CLOCK_INTERNAL);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
    for (i = 0; i < 16; i++)
        rfmv_seq_note_put(m, 0, i, 60, 100, 12, 0);
    rfm_move_seq_play(m, 1), adv(m, 128);
    clock_in(m, 0xFA);
    CHECK(!rfm_move_seq_following(m) && m->seq.playing && m->seq.ext_arm == 1);
    {
        const int32_t T = m->seq.T;
        clear(), adv(m, 16 * FPS);
        CHECKF(m->seq.T >= T + 383 && m->seq.T <= T + 385, "AUTO, FA alone: a bar on our clock (%d)", m->seq.T - T);
        CHECK(count_midi(0x90, 60) == 16 && stuck() <= 1);
    }
    clock_in(m, 0xFC);
    CHECK(!rfm_move_seq_following(m) && m->seq.playing && !m->seq.ext_arm);   /* (its stop: not ours to stop) */
    clock_in(m, 0xFA);
    for (i = 0; i < 23; i++)                            /* a start and 23 clocks: not yet a master */
        clock_in(m, 0xF8), adv(m, 1000);
    CHECK(!rfm_move_seq_following(m) && m->seq.playing);
    clock_in(m, 0xF8), adv(m, 1000);                    /* the 24th: a master, from its next bar */
    CHECK(rfm_move_seq_following(m) && m->seq.start_pending == 2 && !m->seq.playing && stuck() == 0);
    CHECKF(abs(rfm_move_seq_bpm10(m) - 1200) <= 2, "its tempo at once: %d", rfm_move_seq_bpm10(m));
    for (i = 24; i < 96; i++)
        clock_in(m, 0xF8), adv(m, 1000);
    CHECK(!m->seq.playing);
    clock_in(m, 0xF8);                                  /* clock 96: its bar 2 */
    CHECK(m->seq.playing && m->seq.T == 0);
    adv(m, RATE);                                       /* the master's clock goes: ours again, still playing */
    CHECK(!rfm_move_seq_following(m) && m->seq.playing);
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
    /* AUTO, a burst after a start (48 clocks in one block): not a tempo, not followed */
    clock_in(m, 0xFA);
    for (i = 0; i < 48; i++)
        clock_in(m, 0xF8);
    adv(m, 128);
    CHECK(!rfm_move_seq_following(m) && !m->seq.playing);
    clock_in(m, 0xFC);
    /* AUTO, clocks with gaps over 125 ms (under 20 BPM): the count starts again */
    clock_in(m, 0xFA);
    for (i = 0; i < 30; i++)
        clock_in(m, 0xF8), adv(m, 7000);
    CHECK(!rfm_move_seq_following(m));
    clock_in(m, 0xFC);

    /* EXT, a looper's FA and FC with no clock: it waits; after 500 ms nothing sounds; FC stops it */
    fresh(m);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24 * 8, 0);     /* a long note */
    clock_in(m, 0xFA);
    for (i = 0; i < 6; i++)                             /* (a step of clocks: the long note sounds) */
        clock_in(m, 0xF8), adv(m, 1000);
    CHECK(m->seq.playing && stuck() == 1);
    {
        const int32_t T = m->seq.T;
        adv(m, RATE / 4);
        CHECK(stuck() == 1 && !m->seq.ext_stall);       /* (250 ms: a slow clock may still come) */
        adv(m, RATE / 2);
        CHECK(stuck() == 0 && m->seq.ext_stall && m->seq.playing && m->seq.T <= T + 3);
        /* the clock stopped mid-bar comes back: on from where it held, one clock = 4 ticks */
        for (i = 0; i < 6; i++)
            clock_in(m, 0xF8), adv(m, 1000);
        CHECKF(!m->seq.ext_stall && m->seq.T >= T + 24 - 3 && m->seq.T <= T + 24 + 3, "resumed: %d", m->seq.T - T);
    }
    clock_in(m, 0xFC);
    CHECK(!m->seq.playing && stuck() == 0);
    /* EXT, a looper's FA then FC with nothing between: waits, then stopped; nothing sounds */
    clock_in(m, 0xFA), adv(m, RATE), clock_in(m, 0xFC), adv(m, 128);
    CHECK(!m->seq.playing && !m->seq.start_pending && stuck() == 0);

    /* EXT, a burst of 48 clocks in one block: the position jumps 48 clocks; at most 3 clocks of it sound */
    fresh(m);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_EXTERNAL);
    for (i = 0; i < 16; i++)
        rfmv_seq_note_put(m, 0, i, 60 + i, 100, 6, 0);
    clock_in(m, 0xFA);
    for (i = 0; i < 12; i++)                            /* steps 1 and 2 */
        clock_in(m, 0xF8), adv(m, 1000);
    {
        const int32_t T = m->seq.T;
        clear();
        for (i = 0; i < 48; i++)
            clock_in(m, 0xF8);
        n = count_midi(0x90, -1);
        CHECKF(m->seq.T >= T + 48 * 4 - 3 && m->seq.T <= T + 48 * 4 + 3, "the burst: T +%d", m->seq.T - T);
        CHECKF(n <= 1, "the burst: %d notes sounded (8 steps skipped)", n);
        adv(m, 1000);
        clear();
        for (i = 0; i < 6; i++)                         /* the next step sounds as usual */
            clock_in(m, 0xF8), adv(m, 1000);
        CHECK(count_midi(0x90, -1) == 1);
    }
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);

    /* a project saved before 0.5.5 with AUTO (then only the default) loads as INT; one saved since keeps AUTO */
    fresh(m);
    rfm_move_seq_set_clock(m, RFM_MOVE_CLOCK_AUTO);
    n = rfm_move_project_save(m, g_pj, sizeof g_pj);
    CHECK(n > 0 && g_pj[5] == 1 && g_pj[8] == RFM_MOVE_CLOCK_AUTO);
    CHECK(rfm_move_project_load(m, 1, g_pj, (uint32_t)n) == 0 && m->seq.clock_mode == RFM_MOVE_CLOCK_AUTO);
    {
        uint32_t h = 2166136261u, k;
        g_pj[5] = 0;
        for (k = 0; k < (uint32_t)n - 4; k++)
            h = (h ^ g_pj[k]) * 16777619u;
        for (k = 0; k < 4; k++)
            g_pj[n - 4 + k] = (uint8_t)(h >> (8 * k));
    }
    CHECK(rfm_move_project_load(m, 1, g_pj, (uint32_t)n) == 0 && m->seq.clock_mode == RFM_MOVE_CLOCK_INTERNAL);
}

/* (0.9.0) the API's SEQ on a slot in the FM-1 layout: the sequencer is the slot's note layout, so the held menu's
 * FM-1 pad must leave it again */
static void test_api_seq(void)
{
    rfm_move_t *m = &M2;
    rfm_move_init(m, NULL, on_act, NULL);
    CHECK(m->s.mode == RFM_MOVE_MODE_FM1 && m->s.slot[0].lay == RFM_MOVE_LAY_FM1);
    rfm_move_set_mode(m, RFM_MOVE_MODE_SEQ);
    CHECK(m->s.mode == RFM_MOVE_MODE_SEQ);
    now_ms += 1000;
    track(m, 0, 1), pad(m, 24, 100), pad(m, 24, 0), track(m, 0, 0);
    /* CORE? src/move.c rfm_move_set_mode (SEQ: set_mode only, s.slot[0].lay stays FM1) + set_slot_lay (lay unchanged:
     * returns before slot_mode): the sequencer stays, pad 24 does nothing; the held menu names the layout "FM-1" */
    CHECKF(m->s.mode == RFM_MOVE_MODE_FM1 || m->s.slot[0].lay >= RFM_MOVE_LAY_SCALE,
           "set_mode(SEQ) with slot 0 in the FM-1 layout: mode %d, lay %d after Track 1 + pad 24", m->s.mode, m->s.slot[0].lay);
    rfm_move_release_all(m);
}

/* (0.14.0, the owner's: "Track settings needs more rates. Look at the rates we have available in Elasticat. I'd add a
 * separate parameter for doing straight, dotted, or triplet rates") the base rates and the feel: the ticks a step,
 * the names, playback at exact ticks, the blob (version 10: a base rate and a feel in the rate byte; versions 2..9:
 * the ten old rates read as the same timing) */
#define RATE_BYTE(n, tr) ((n) - 4 - RFM_MOVE_PROJECT_EXT + RFM_MOVE_SEQ_CLIPS + RFM_MOVE_SEQ_CLIPS / 8 + (tr))
#define RATE_BYTE15(n, tr) ((n) - 4 - RFM_MOVE_PROJECT_EXT_V15 + RFM_MOVE_SEQ_CLIPS + RFM_MOVE_SEQ_CLIPS / 8 + (tr))   /* (after proj_v15) */
static void test_rates_feel(void)
{
    static const int BASE[RFM_MOVE_SEQ_RATES] = { 12, 24, 48, 96, 192, 384, 768, 1536 };
    static const int OLD[10] = { 8, 12, 16, 24, 32, 48, 64, 96, 128, 192 };   /* (1/32T 1/32 1/16T .. 1/2T 1/2) */
    static uint8_t a[RFM_MOVE_PROJECT_MAX], b[RFM_MOVE_PROJECT_MAX];
    rfm_move_t *m = &M, *m2 = &M2;
    char l[16];
    uint64_t at;
    int r, n, i;
    for (r = 0; r < RFM_MOVE_SEQ_RATES; r++)
        CHECKF(rfmv_seq_tps(r, RFM_MOVE_FEEL_STRAIGHT) == BASE[r] && rfmv_seq_tps(r, RFM_MOVE_FEEL_DOTTED) == BASE[r] * 3 / 2 &&
               rfmv_seq_tps(r, RFM_MOVE_FEEL_TRIPLET) == BASE[r] * 2 / 3, "rate %d", r);
    CHECK(!strcmp(rfm_move_seq_rate_name(0), "1/32") && !strcmp(rfm_move_seq_rate_name(RFM_MOVE_SEQ_RATE_16), "1/16") &&
          !strcmp(rfm_move_seq_rate_name(7), "4 Bars") && !strcmp(rfm_move_seq_feel_name(RFM_MOVE_FEEL_DOTTED), "Dotted"));
    rfmv_seq_rate_label(2, RFM_MOVE_FEEL_DOTTED, l, sizeof l);
    CHECK(!strcmp(l, "1/8D"));
    rfmv_seq_rate_label(5, RFM_MOVE_FEEL_TRIPLET, l, sizeof l);
    CHECK(!strcmp(l, "1 Bar T"));
    rfmv_seq_rate_label(1, RFM_MOVE_FEEL_STRAIGHT, l, sizeof l);
    CHECK(!strcmp(l, "1/16"));
    /* playback: step 2 of a 1/8 dotted track at tick 72; of a 1 Bar track at tick 384; the second loop of a 4 Bars
     * one-step loop at 1536 */
    fresh(m);
    m->seq.tr[0].rate = 2, m->seq.tr[0].feel = RFM_MOVE_FEEL_DOTTED;
    m->seq.tr[1].rate = 5;
    m->seq.tr[2].rate = 7;
    rfmv_seq_note_put(m, SEQ_CLIP(0, 0), 1, 60, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(1, 0), 1, 61, 100, 24, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(2, 0), 0, 62, 100, 12, 0);
    rfmv_seq_loop_set(m, SEQ_CLIP(2, 0), 0, 1);
    clear();
    rfm_move_seq_play(m, 1);
    adv(m, 2000 * FPT);
    CHECK(find_midi(0x90, 60, 100, &at) && at == 72 * FPT);
    CHECK(find_midi(0x91, 61, 100, &at) && at == 384 * FPT);
    CHECK(find_midi(0x82, 62, 0, &at) && at == 768 * FPT && count_midi(0x92, 62) == 2);   /* (half a 4 Bars step long) */
    rfm_move_seq_play(m, 0);
    /* the blob: version 10 keeps the base rate and the feel */
    n = rfm_move_project_save(m, a, sizeof a);
    CHECK(a[4] == RFM_MOVE_PROJECT_VERSION && a[RATE_BYTE(n, 0)] == (2 | RFM_MOVE_FEEL_DOTTED << 4) && a[RATE_BYTE(n, 2)] == 7);
    rfm_move_init(m2, NULL, on_act, NULL);
    CHECK(rfm_move_project_load(m2, 1, a, (uint32_t)n) == 0 && m2->seq.tr[0].rate == 2 &&
          m2->seq.tr[0].feel == RFM_MOVE_FEEL_DOTTED && m2->seq.tr[2].rate == 7 && m2->seq.tr[3].rate == RFM_MOVE_SEQ_RATE_16 &&
          m2->seq.tr[3].feel == RFM_MOVE_FEEL_STRAIGHT);
    memcpy(b, a, (size_t)n), b[RATE_BYTE(n, 0)] = 8, refnv(b, (uint32_t)n);   /* (no such base rate) */
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -9);
    memcpy(b, a, (size_t)n), b[RATE_BYTE(n, 0)] = 3 << 4, refnv(b, (uint32_t)n);   /* (no such feel) */
    CHECK(rfm_move_project_check(b, (uint32_t)n) == -9);
    /* version 9 (0.13.0, the same bytes but the kit's): tracks 1..10 with the ten old rates load with their timing */
    n = (int)proj_v15(a, (uint32_t)n);                  /* (2026-11-26: 7 bytes a note before 16) */
    memcpy(b, a, (size_t)n), b[4] = 9;
    for (i = 0; i < 10; i++)
        b[RATE_BYTE15(n, i)] = (uint8_t)i;
    refnv(b, (uint32_t)(n - RFM_MOVE_KIT_BYTES_V15));
    rfm_move_init(m2, NULL, on_act, NULL);
    CHECK(rfm_move_project_load(m2, 1, b, (uint32_t)(n - RFM_MOVE_KIT_BYTES_V15)) == 0);
    for (i = 0; i < 10; i++)
        CHECKF(rfmv_seq_tps(m2->seq.tr[i].rate, m2->seq.tr[i].feel) == OLD[i] &&
               m2->seq.tr[i].feel == (i & 1 ? RFM_MOVE_FEEL_STRAIGHT : RFM_MOVE_FEEL_TRIPLET), "old rate %d", i);
    b[RATE_BYTE15(n, 0)] = 10, refnv(b, (uint32_t)(n - RFM_MOVE_KIT_BYTES_V15));     /* (version 9 had ten) */
    CHECK(rfm_move_project_check(b, (uint32_t)(n - RFM_MOVE_KIT_BYTES_V15)) == -9);
}

/* (0.14.0, the owner's: "add a layout for triplets which disables to 4th step in each group of 4 steps, So each group
 * is the 3 notes of a triplet") a Triplet track's fourth steps take no time and never play; the 12 live steps of a
 * page span 4 groups (1/8T: a bar, in phase with a straight track bar after bar); what is on a fourth step stays and
 * plays again when the feel is changed back; ratchets and micro timing on its steps; loops and the launch quantization
 * CLIP; recording lands on a live step; an old 1/16T track (version 9) keeps its timing in the layout */
static int on_ticks(int ch, int note, uint64_t *t, int max)   /* the note's ons, in ticks from b0 */
{
    int i, n = 0;
    for (i = 0; i < nact; i++)
        if (acts[i].a.kind == RFM_MOVE_ACT_MIDI && acts[i].a.bytes[0] == (0x90 | ch) && acts[i].a.bytes[1] == note &&
            acts[i].a.bytes[2] && n < max)
            t[n++] = (acts[i].at - b0) / FPT;
    return n;
}
static void test_triplet_layout(void)
{
    static uint8_t a[RFM_MOVE_PROJECT_MAX];
    rfm_move_t *m = &M, *m2 = &M2;
    uint64_t t[64];
    int i, k, n, ok, lo;
    /* track 1: 1/8 Triplet (32 ticks a step), a note on every live step of page 1 and one on step 4 (dead); track 2
     * straight 1/16, a note on step 1 */
    fresh(m);
    m->seq.tr[0].rate = 2, m->seq.tr[0].feel = RFM_MOVE_FEEL_TRIPLET;
    for (k = 0; k < 16; k++)
        rfmv_seq_note_put(m, 0, k, (k & 3) == 3 ? 70 : 60, 100, 12, 0);
    rfmv_seq_note_put(m, SEQ_CLIP(1, 0), 0, 62, 100, 24, 0);
    CHECK(rfmv_seq_dead(m, 0, 3) && rfmv_seq_dead(m, 0, 15) && !rfmv_seq_dead(m, 0, 4) && !rfmv_seq_dead(m, 1, 3));
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 3 * 384 * FPT);                              /* three bars */
    n = on_ticks(0, 60, t, 64);
    for (i = 0, ok = n == 36; i < n && ok; i++)
        ok = t[i] == (uint64_t)i * 32;                  /* (each live step 32 ticks on: 12 a bar) */
    CHECKF(ok, "triplet ons %d", n);
    CHECK(count_on(0, 70) == 0);                        /* (the dead steps: never) */
    n = on_ticks(1, 62, t, 64);
    CHECK(n == 3 && t[0] == 0 && t[1] == 384 && t[2] == 768);   /* (in phase: bar after bar) */
    CHECK(rfmv_seq_clip_pos(m, 0) >= 0 && !rfmv_seq_dead(m, 0, rfmv_seq_clip_pos(m, 0)));
    rfm_move_seq_play(m, 0);
    /* the feel back to Straight: step 4's note plays again (at 1/8: 48 ticks a step); Triplet again: gone again */
    rfmv_seq_feel_set(m, 0, RFM_MOVE_FEEL_STRAIGHT);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 384 * FPT);
    n = on_ticks(0, 70, t, 64);
    CHECK(n == 2 && t[0] == 3 * 48 && t[1] == 7 * 48);
    rfm_move_seq_play(m, 0);
    rfmv_seq_feel_set(m, 0, RFM_MOVE_FEEL_TRIPLET);
    /* switched while playing: from the next step, a dead step never reached */
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 70 * FPT);
    rfmv_seq_feel_set(m, 0, RFM_MOVE_FEEL_STRAIGHT);
    adv(m, 150 * FPT);
    CHECK(count_on(0, 70) == 1);                        /* (step 4 at 1/8 straight, at 96) */
    rfmv_seq_feel_set(m, 0, RFM_MOVE_FEEL_TRIPLET);
    clear();
    adv(m, 2 * 384 * FPT);
    CHECK(count_on(0, 70) == 0 && count_on(0, 60) > 0);
    rfm_move_seq_play(m, 0);
    /* 1/16T: a page of 16 keys is 12 x 16 = 192 ticks (half a bar); a loop of one group (4 keys) 3 steps; the launch
     * quantization CLIP counts live steps (a 6-key loop: 5 live steps, 80 ticks) */
    fresh(m);
    m->seq.tr[0].rate = 1, m->seq.tr[0].feel = RFM_MOVE_FEEL_TRIPLET;
    rfmv_seq_note_put(m, 0, 0, 60, 100, 12, 0);
    rfmv_seq_note_put(m, 0, 4, 61, 100, 12, 0);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 450 * FPT);
    n = on_ticks(0, 61, t, 64);
    CHECK(n == 3 && t[0] == 48 && t[1] == 240 && t[2] == 432);
    rfm_move_seq_play(m, 0);
    rfmv_seq_loop_set(m, 0, 0, 4);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 200 * FPT);
    n = on_ticks(0, 60, t, 64);
    CHECK(n == 5 && t[1] == 48 && t[4] == 192);
    rfm_move_seq_play(m, 0);
    rfmv_seq_loop_set(m, 0, 0, 6);                      /* (steps 1..6: 5 live) */
    rfmv_seq_note_put(m, SEQ_CLIP(0, 1), 0, 63, 100, 12, 0);
    m->seq.cset[SEQ_CLIP(0, 1)] = (uint8_t)(RFM_MOVE_LQ_CLIP + 1);
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 30 * FPT);
    rfmv_seq_launch(m, 0, 1);
    adv(m, 200 * FPT);
    n = on_ticks(0, 63, t, 64);
    CHECK(n >= 1 && t[0] == 80);
    rfm_move_seq_play(m, 0);
    /* ratchets and micro timing on live steps (1/8T: 32 ticks): step 7 (live 5) a ratchet of 2 at 160 and 176; step 6
     * (live 4) a quarter step late: 128 + 8 */
    fresh(m);
    m->seq.tr[0].rate = 2, m->seq.tr[0].feel = RFM_MOVE_FEEL_TRIPLET;
    rfmv_seq_note_put(m, 0, 6, 64, 100, 6, 0);
    rfmv_seq_lock_set(m, 0, 6, RFM_MOVE_TRIG_RATCHET, 2);
    rfmv_seq_note_put(m, 0, 5, 65, 100, 6, 6);
    rfmv_seq_note_put(m, 0, 8, 66, 100, 6, -6);         /* (step 9, live 6: 192, a quarter early: 184) */
    clear();
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 300 * FPT);
    n = on_ticks(0, 64, t, 64);
    CHECK(n == 2 && t[0] == 160 && t[1] == 176);
    n = on_ticks(0, 65, t, 64);
    CHECK(n == 1 && t[0] == 136);
    n = on_ticks(0, 66, t, 64);
    CHECK(n == 1 && t[0] == 184);
    rfm_move_seq_play(m, 0);
    /* recording: a played note lands on the nearest live step, early or late (its micro in 24ths of a step): tick 94
     * on step 5 (live 3, at 96), never the dead step 4; tick 148 on step 7 (live 5, 160); tick 220 on step 10 (live 7,
     * 224) past the dead step 8 */
    fresh(m);
    m->seq.tr[0].rate = 2, m->seq.tr[0].feel = RFM_MOVE_FEEL_TRIPLET;
    rfmv_seq_note_put(m, 0, 0, 60, 100, 24, 0);
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 2 * FPT);
    press(m, MR_CC_REC);
    CHECK(m->seq.rec);
    adv(m, 92 * FPT);
    pad(m, 1, 90), pad(m, 1, 0);                        /* (D3 at tick 94) */
    i = rfmv_seq_find(m, 0, 4, 50);
    CHECK(i >= 0 && m->seq.notes[i].micro < 0 && rfmv_seq_find(m, 0, 3, 50) < 0);
    adv(m, 54 * FPT);                                   /* (tick 148: live step 4 (step 6) + 20, nearer live 5: step 7) */
    pad(m, 2, 90), pad(m, 2, 0);
    i = rfmv_seq_find(m, 0, 6, 52);
    CHECK(i >= 0 && m->seq.notes[i].micro == -9 && rfmv_seq_find(m, 0, 5, 52) < 0 && rfmv_seq_find(m, 0, 7, 52) < 0);
    adv(m, 72 * FPT);                                   /* (tick 220: live 6 (step 9) + 28: step 10, -4 ticks) */
    pad(m, 4, 90), pad(m, 4, 0);
    CHECK(rfmv_seq_find(m, 0, 9, 55) >= 0 && rfmv_seq_find(m, 0, 7, 55) < 0 && rfmv_seq_find(m, 0, 8, 55) < 0);
    press(m, MR_CC_REC);
    rfm_move_seq_play(m, 0);
    CHECK(stuck() == 0);
    /* recording into an empty clip (Capture mode, playing): it grows a page (a bar at 1/8T: 12 live steps) at a time;
     * Record at the start of bar 3: two pages, the notes of bar 2 on page 2's live steps */
    fresh(m);
    m->seq.tr[0].rate = 2, m->seq.tr[0].feel = RFM_MOVE_FEEL_TRIPLET;
    press(m, MR_CC_PLAY), adv(m, 128);
    press(m, MR_CC_REC);
    CHECK(m->seq.srec == 2);
    adv(m, 480 * FPT - 128);                            /* (bar 2, live step 4 (step 5): tick 480) */
    pad(m, 0, 100), pad(m, 0, 0);
    adv(m, 384 * FPT - 96 * FPT + 2 * FPT);             /* (bar 3, just past its line) */
    CHECK(m->seq.len[0] == 48);                         /* (a third page while it records) */
    press(m, MR_CC_REC);
    CHECKF(m->seq.len[0] == 32 && rfmv_seq_find(m, 0, 20, 48) >= 0 && nnotes_clip(m, 0) == 1, "len %d", m->seq.len[0]);
    rfm_move_seq_play(m, 0);
    /* Capture onto a triplet track: the phrase's times onto live steps */
    fresh(m);
    m->seq.tr[0].rate = 2, m->seq.tr[0].feel = RFM_MOVE_FEEL_TRIPLET;
    rfm_move_seq_play(m, 1), b0 = base;
    adv(m, 4 * 384 * FPT);
    for (k = 0; k < 4; k++)                             /* (bar 5: a note every 32 ticks) */
        pad(m, k, 100), adv(m, 16 * FPT), pad(m, k, 0), adv(m, 16 * FPT);
    press(m, MR_CC_CAPTURE);
    CHECK(rfmv_seq_find(m, 0, 0, 48) >= 0 && rfmv_seq_find(m, 0, 1, 50) >= 0 && rfmv_seq_find(m, 0, 2, 52) >= 0 &&
          rfmv_seq_find(m, 0, 4, 53) >= 0 && m->seq.len[0] == 16);
    rfm_move_seq_play(m, 0);
    /* an old project (version 9): track 1 at 1/16T (old rate 2), notes on steps 1..6, a loop of 6 steps from step 2,
     * a JUMP to step 4: the layout keeps their time: steps 1 2 3 5 6 7, the loop steps 2..7 (5 live), JUMP to 5 */
    fresh(m);
    for (k = 0; k < 6; k++)
        rfmv_seq_note_put(m, 0, k, 60 + k, 100, 12, 0);
    rfmv_seq_lock_set(m, 0, 2, RFM_MOVE_TRIG_FUNC, RFM_MOVE_FN_JUMP);
    rfmv_seq_lock_set(m, 0, 2, RFM_MOVE_TRIG_JUMP, 3);
    rfmv_seq_loop_set(m, 0, 1, 5);
    n = rfm_move_project_save(m, a, sizeof a);
    n = (int)proj_v15(a, (uint32_t)n);                  /* (2026-11-26: 7 bytes a note before 16) */
    a[4] = 9, a[RATE_BYTE15(n, 0)] = 2, n -= RFM_MOVE_KIT_BYTES_V15, refnv(a, (uint32_t)n);   /* (stage 3a: no kit) */
    rfm_move_init(m2, NULL, on_act, NULL);
    CHECK(rfm_move_project_load(m2, 1, a, (uint32_t)n) == 0);
    CHECK(m2->seq.tr[0].rate == 1 && m2->seq.tr[0].feel == RFM_MOVE_FEEL_TRIPLET);
    for (k = 0, ok = 1; k < 6; k++)
        ok &= rfmv_seq_find(m2, 0, k + k / 3, 60 + k) >= 0;
    CHECK(ok && rfmv_seq_range(m2, 0, 3, &lo) == lo);
    CHECK(m2->seq.lstart[0] == 1 && m2->seq.len[0] == 6);
    CHECK(rfmv_seq_trig(m2, 0, 2, RFM_MOVE_TRIG_JUMP) == 4 && rfmv_seq_trig(m2, 0, 2, RFM_MOVE_TRIG_FUNC) == RFM_MOVE_FN_JUMP);
    /* .. and plays as before: step 2's note at 0, step 3's at 16, step 3 jumps to (old) step 4 at 32, step 5 at 48 */
    clear();
    rfm_move_set_slot_layout(m2, 0, RFM_MOVE_LAY_SCALE);
    rfm_move_seq_play(m2, 1), b0 = base;
    adv(m2, 100 * FPT);
    CHECK(on_ticks(0, 61, t, 64) >= 1 && t[0] == 0);
    CHECK(on_ticks(0, 62, t, 64) >= 1 && t[0] == 16);
    CHECK(on_ticks(0, 63, t, 64) >= 1 && t[0] == 32);
    CHECK(on_ticks(0, 64, t, 64) >= 1 && t[0] == 48);
    rfm_move_seq_play(m2, 0);
}

/* (0.15.0) rfm_move_seq_pos: the song's position at the next call's first frame, to a fraction of a tick; each
 * call's first frame (the position less frames * per_frame) is where the call before left it; Play again: tick 0 */
static void test_seq_pos(void)
{
    rfm_move_t *m = &M;
    double pf = 0, p, prev = -1, worst = 0;
    int i;
    fresh(m);
    CHECK(rfm_move_seq_pos(m, &pf) == -1.0);
    press(m, MR_CC_PLAY);
    rfm_move_seq_advance(m, 128, RATE);
    p = rfm_move_seq_pos(m, &pf);
    CHECKF(fabs(pf - 1.0 / FPT) < 1e-12 && fabs(p - 128.0 / FPT) < 1e-9, "the first block: %f ticks, %f a frame", p, pf);
    CHECKF(fabs(p - 128 * pf) < 1e-9, "the first block's first frame: tick 0 (%f)", p - 128 * pf);
    for (i = 0; i < 2000; i++) {                        /* (odd block sizes: the fraction carried) */
        const uint32_t n = 61 + (uint32_t)(i * 37 % 200);
        prev = rfm_move_seq_pos(m, NULL);
        rfm_move_seq_advance(m, n, RATE);
        p = rfm_move_seq_pos(m, &pf);
        if (fabs(p - n * pf - prev) > worst)
            worst = fabs(p - n * pf - prev);
    }
    CHECKF(worst < 1e-6 && p > 2000 * 61 / (double)FPT, "continuous to a frame over 2000 blocks (worst %g ticks)", worst);
    rfm_move_seq_set_bpm(m, 900);
    prev = rfm_move_seq_pos(m, NULL);
    rfm_move_seq_advance(m, 128, RATE);
    p = rfm_move_seq_pos(m, &pf);
    CHECKF(fabs(pf - 0.75 / FPT) < 1e-12 && fabs(p - 128 * pf - prev) < 1e-6, "a new tempo: per_frame %f", pf);
    press(m, MR_CC_PLAY);                               /* stop */
    rfm_move_seq_advance(m, 128, RATE);
    CHECK(rfm_move_seq_pos(m, NULL) == -1.0);
    press(m, MR_CC_PLAY);                               /* from the start again */
    rfm_move_seq_advance(m, 128, RATE);
    p = rfm_move_seq_pos(m, &pf);
    CHECKF(fabs(p - 128 * pf) < 1e-9, "Play again: the block's first frame is tick 0 (%f)", p - 128 * pf);
}

int main(void)
{
    test_seq_pos();
    test_rates_feel();
    test_triplet_layout();
    test_record_8_bars();
    test_model();
    test_playback();
    test_external();
    test_clock_055();
    test_launch();
    test_note_offs();
    test_record();
    test_only_play_starts();
    test_loop_page_leds();
    test_capture_playing();
    test_repeat();
    test_edits();
    test_auto_clear();
    test_lock_padlock();
    test_scale_root();
    test_blob();
    test_project_grid();
    test_screens_leds();
    test_popups();
    test_live_record();
    test_trig();
    test_controls();
    test_capture2();
    test_audio_loop();
    test_blob_v2();
    test_tracks16();
    test_round2();
    test_session2();
    test_round4();
    test_api_seq();
    return check_done("move_seq");
}
