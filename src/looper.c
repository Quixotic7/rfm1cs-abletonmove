/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 RemoteFM1 contributors */
/* (looper stage 1, the owner's 2026-11-26 round: every card lp_* approved as its option a, and lp_scene "A and b and
 * c"; README "The looper (stage 1)"; remoteFM14Move docs/design/LOOPER-SPEC.md, mock_looper_v1.c) the audio looper,
 * Track 4's fourth view. Only with RFM_MOVE_CAP_LOOPER.
 *
 * The grid is Move's own Session Mode: the pads' rows are 4 lanes (lane 1 the top row, beside Track 1), the columns 8
 * scenes; a lane plays one loop at a time. A tap on an empty slot records into it from the next bar (stopped: armed,
 * from Play); a tap on the red pad (or Sample) ends it at the next bar (a lane's Length 1..16 bars: it ends by itself);
 * it plays at once from that bar. A tap on a loop plays it at the launch quantization (the project's Launch setting),
 * a tap on a playing one stops it; a double click: now (UX-RULES R2's "same thing sooner"). Scenes three ways (the
 * owner's "A and b and c"): the left step under a column, Shift + any pad of the column, a slide down the column;
 * step 16 stops all. Choosing a slot without playing it (the owner's: Shift + a pad launches the column now): Loop
 * held + a pad, or the arrows (Left / Right a scene, Up / Down a lane). Copy held + a loop, then slots; Delete held + a
 * loop (or a scene's step); one Undo. Mute held + a loop: muted. The jog turns five pages (Loops, Loop, Record, Loop
 * Mix, Looper Mix) as the kit's, a knob says its name on touch and its value on turn. A slot held + the volume knob:
 * that loop's level; Track 4 held + the volume knob: the Loops strip's.
 *
 * The host owns the audio (LOOP_REC, LOOP_LAUNCH, LOOP_SET, LOOP_LOAD, LOOP_COPY; the status ~30 a second); the core
 * the slots' settings (the project's, version 19) and what is asked; what the host has not confirmed yet is drawn as
 * asked (a launch: waiting), so every press shows at once (R1). The sampler app's Loops tab (looper_tab_*) is the same
 * looper with the jog, for the pads to stay the firmware's. */
#include <stdio.h>
#include <string.h>

#include "move_int.h"
#include "v2.h"

#define clampi rfmv_clampi
#define sc rfmv_sc
#define LP(m) (&(m)->loop)
typedef rfmv_rgb_t rgb_t;

static const rgb_t LOOPC = { 0, 210, 190 };             /* the looper's colour (card lp_colour: teal) */
static const rgb_t LGREEN = { 0, 255, 60 };             /* (the scenes' steps: playing green) */
/* (2026-11-27, the musician's review hf_cross_5; 2026-11-28, vertical lanes, variant A, the owner's pick) a lane's
 * colour, everywhere a lane shows (the grid's columns, the step looper's groups, the lane knobs): the step looper's
 * Okabe-Ito (blue, orange, bluish green, reddish purple: neighbours far apart for colour-blind players). The lanes are
 * columns now, not beside the Track buttons, so batch 2's "the Track beside the row" gave way to the design's */
static const rgb_t LANE_RGB[RFM_MOVE_LOOP_LANES] = { { 0, 114, 178 }, { 230, 159, 0 }, { 0, 158, 115 }, { 204, 121, 167 } };
static rgb_t lane_rgb(int l) { return LANE_RGB[l & (RFM_MOVE_LOOP_LANES - 1)]; }
#define LANES RFM_MOVE_LOOP_LANES
#define SCENES RFM_MOVE_LOOP_SCENES
#define NSLOT RFM_MOVE_LOOP_SLOTS
#define STOP SCENES                                     /* a lane's next: a stop */
/* (hf_steplooper_12, _11, _15) the step looper's overlay icons and its keys' flashes (looper.c's step looper) */
enum { TI_NONE, TI_REC, TI_LOOP, TI_DUBON, TI_DUBOFF, TI_RPL, TI_STOP, TI_PLAY, TI_NEXT, TI_FULL, TI_BLOCK, TI_LONG,
       TI_CANCEL, TI_NOTHING, TI_UNDO, TI_REDO, TI_CLEAR };
enum { TF_NONE, TF_FULL, TF_BLOCK, TF_LONG, TF_NOTHING };   /* a lane's keys flash once */

/* ---- the icons (mock_looper_v1.c's, 11 x 11) */
typedef const char *const icon_t[11];
static icon_t I_SRC = { "........##.", "....#...##.", ".....#..##.", "......#.##.", "#######.##.", "#######.##.",
                        "......#.##.", ".....#..##.", "....#...##.", "........##.", "..........." };
static icon_t I_LEN = { "...........", "...........", "#.........#", "#.........#", "#.........#", "###########",
                        "#.........#", "#.........#", "#.........#", "...........", "..........." };
static icon_t I_DOT = { "...........", "...#####...", "..#######..", ".#########.", ".#########.", ".#########.",
                        ".#########.", ".#########.", "..#######..", "...#####...", "..........." };
static icon_t I_LOOP = { "...#####...", "..#.....#..", ".#.......#.", ".#.......#.", ".#.......#.", ".#.....####",
                         ".#......###", "..#......#.", "...###.....", "...........", "..........." };
static icon_t I_PLAY = { "...........", "..##.......", "..####.....", "..######...", "..########.", "..########.",
                         "..######...", "..####.....", "..##.......", "...........", "..........." };
static icon_t I_STOP = { "...........", "...........", "..#######..", "..#######..", "..#######..", "..#######..",
                         "..#######..", "..#######..", "..#######..", "...........", "..........." };
static icon_t I_CIN = { "....###....", "....#.#....", "...#...#...", "...#..##...", "..#..#..#..", "..#.#...#..",
                        ".#.......#.", ".#.......#.", "#.........#", "###########", "..........." };
static icon_t I_IN = { "....###....", "....###....", "....###....", "....###....", "..#.###.#..", "..#.###.#..",
                       "...#...#...", "....###....", ".....#.....", "...#####...", "..........." };
static icon_t PI_MIX = { ".....#.....", ".....#.....", ".....#.....", "...#####...", "...#####...", ".....#.....",
                         ".....#.....", ".....#.....", ".....#.....", ".....#.....", ".....#....." };
static icon_t PI_MIXES = { ".#...#...#.", ".#...#...#.", "###..#...#.", "###..#...#.", ".#...#..###", ".#..###.###",
                           ".#..###..#.", ".#...#...#.", ".#...#...#.", ".#...#...#.", ".#...#...#." };
static icon_t PI_LANES = { "...........", "#######....", "#######....", "...........", "##########.", "##########.",
                           "...........", "####.......", "####.......", "...........", "..........." };
static icon_t PI_REC = { "...........", "...###.....", "..#####....", "..#####....", "...###.....", "...........",
                         "#.........#", "#.........#", "###########", "#.........#", "#.........#" };
static void ic(mr_canvas_t *cv, icon_t i, int x, int y, int v)
{
    int r, c;
    for (r = 0; r < 11; r++)
        for (c = 0; c < 11 && i[r][c]; c++)
            if (i[r][c] == '#')
                v2_px(cv, x + c, y + r, v);
}
static void ic2(mr_canvas_t *cv, icon_t i, int x, int y, int v)
{
    int r, c;
    for (r = 0; r < 11; r++)
        for (c = 0; c < 11 && i[r][c]; c++)
            if (i[r][c] == '#')
                v2_R(cv, x + 2 * c, y + 2 * r, 2, 2, v);
}
static void rowi(mr_canvas_t *cv, int y, icon_t i, const char *val, int chosen)
{
    if (chosen)
        v2_R(cv, 0, y, 128, 15, 1);
    ic(cv, i, 3, y + 2, !chosen);
    v2_T(cv, 20, y + 1, val, 2, !chosen);
}

/* ---- the pages (card lp_pages a) */
/* (2026-11-27, the musician's review hf_cross_6) "stretch to N steps" the kit's way: a Warp page after Loop, its knobs
 * in the kit's Warp page's order: 1 Warp, 2 Steps (the kit's Sync), 3 Pitch (dark for Repitch, as the kit's) */
static icon_t PI_WARP = { "...........", "...........", "...........", ".#.......#.", "##.......##", "###########",
                          "##.......##", ".#.......#.", "...........", "...........", "..........." };
enum { PG_LOOPS, PG_LOOP, PG_WARP, PG_RECORD, PG_LOOPMIX, PG_LOOPERMIX, PG_N };
static icon_t *const PG_ICON[PG_N] = { &PI_LANES, &I_LOOP, &PI_WARP, &PI_REC, &PI_MIX, &PI_MIXES };
static const char *const PG_NAME[PG_N] = { "Loops", "Loop", "Warp", "Record", "Loop Mix", "Looper Mix" };
/* a knob's job on a page: a slot's setting (0..), a lane's (KL_SOURCE.. of the chosen slot's lane), the lanes' levels
 * (KL_LVL0 + lane), the strip's (KS_*), -1 dark and dead */
/* (round 2) KG_*: the looper's own (Count-in, the step keys' takeover) and the sampler's input settings (its In Level,
 * Monitor: one setting, shown in both places) */
enum { KL_SOURCE = 100, KL_LENGTH, KG_CIN, KG_INLVL, KG_MON, KG_STEPS, KL_LVL0 = 110, KS_LEVEL = 120, KS_PAN, KS_SEND1,
       KS_SEND2, KS_SEND3 };
static const int16_t PAGE_K[PG_N][8] = {
    { KL_LVL0, KL_LVL0 + 1, KL_LVL0 + 2, KL_LVL0 + 3, -1, -1, -1, -1 },
    { RFM_MOVE_LOOP_P_MSTART, RFM_MOVE_LOOP_P_MEND, RFM_MOVE_LOOP_P_REVERSE, -1, -1, -1, -1, -1 },   /* (round 2: the
                                                         * markers; hf_cross_6: Steps, Pitch, Warp on the Warp page) */
    { RFM_MOVE_LOOP_P_WARP, RFM_MOVE_LOOP_P_LENGTH, RFM_MOVE_LOOP_P_PITCH, -1, -1, -1, -1, -1 },
    { KL_SOURCE, KL_LENGTH, KG_CIN, KG_INLVL, KG_MON, KG_STEPS, -1, -1 },
    { RFM_MOVE_LOOP_P_LEVEL, RFM_MOVE_LOOP_P_PAN, RFM_MOVE_LOOP_P_SEND1, RFM_MOVE_LOOP_P_SEND2, RFM_MOVE_LOOP_P_SEND3,
      RFM_MOVE_LOOP_P_MUTE, -1, -1 },
    { KL_LVL0, KL_LVL0 + 1, KL_LVL0 + 2, KL_LVL0 + 3, KS_LEVEL, KS_PAN, KS_SEND1, KS_SEND2 },
};
static const char *const P_NAME[RFM_MOVE_LOOP_P_N] = { "Offset", "Steps", "Pitch", "Reverse", "Warp", "Level", "Pan",
                                                       "Send 1", "Send 2", "Send 3", "Mute", "Start", "End" };
/* (round 2) Warp's values in the knob's order (Off, Repitch, then the stretch engines) */
static const uint8_t WARP_ORDER[RFM_MOVE_LOOP_W_N] = { RFM_MOVE_LOOP_W_OFF, RFM_MOVE_LOOP_W_REPITCH, RFM_MOVE_LOOP_W_GRAINS,
                                                       RFM_MOVE_LOOP_W_BEATS };
static const char *const WARP_NAME[RFM_MOVE_LOOP_W_N] = { "Repitch", "Off", "Grains", "Beats" };
static const char *const SRC_NAME[RFM_MOVE_LOOP_SRC_N] = { "Played", "Track 1", "Track 2", "Track 3", "Kit", "Input",
                                                           "Mix", "Loops", "Pads" };
static const uint8_t LEN_BARS[RFM_MOVE_LOOP_LENGTHS] = { 0, 1, 2, 4, 8, 16 };
#define PG_CELL 28
#define PG_SLIDE_MS 150
#define DEAD_TICKS 3                                    /* a list value: detents a step */

/* ================================================================ basics === */
int rfmv_loop_cap(const rfm_move_t *m) { return (m->fw.caps & RFM_MOVE_CAP_LOOPER) != 0; }
static uint32_t now(const rfm_move_t *m) { return rfmv_now_ms(m); }
static rfm_move_loop_slot_t *SL(rfm_move_t *m, int s) { return &m->loop.slot[s & (NSLOT - 1)]; }
static const rfm_move_loop_slot_t *CSL(const rfm_move_t *m, int s) { return &m->loop.slot[s & (NSLOT - 1)]; }
static int lane_of(int s) { return s / SCENES; }
static int scene_of(int s) { return s % SCENES; }
/* (2026-11-28, the owner's pick: vertical lanes, variant A, as session view) the pads' columns 1-4 are lanes 1-4 (lane
 * 1 left), 5-7 dark and dead, 8 the scene pads; the rows scenes, four in view (bank: 1-4 or 5-8; Up / Down), the top
 * row the first. A pad's row from the top: 3 - p / 8 (the Move's pad 0 bottom left) */
#define BANK 4
#define SCOL 7                                          /* the scene pads' column */
static int pad_row(int p) { return 3 - p / 8; }
static int pad_of_b(int s, int bank)                    /* a slot's pad, -1 out of view */
{
    return scene_of(s) / BANK != bank ? -1 : (3 - scene_of(s) % BANK) * 8 + lane_of(s);
}
static int slot_of_pad_b(int p, int bank) { return p % 8 < LANES ? (p % 8) * SCENES + bank * BANK + pad_row(p) : -1; }
#define pad_of(s) pad_of_b((s), m->loop.bank)
#define slot_of_pad(p) slot_of_pad_b((p), m->loop.bank)
static int has_loop(const rfm_move_loop_slot_t *d) { return d->path[0] != 0; }
static void touched(rfm_move_t *m) { LP(m)->chg_ms = now(m); }
int rfmv_loop_active(const rfm_move_t *m)
{
    return rfmv_loop_cap(m) && m->loop.on && m->s.mode == RFM_MOVE_MODE_SEQ && !m->seq.view && !m->seq.projects;
}
int rfmv_loop_shown(const rfm_move_t *m)
{
    return rfmv_loop_active(m) && !m->seq.smenu && !rfmv_st_on(m) && !rfmv_smp_shown(m);
}
int rfm_move_loop_shown(const rfm_move_t *m) { return rfmv_loop_shown(m) && !m->track_held && !m->seq.fill; }
static int running(const rfm_move_t *m) { return m->seq.playing || m->seq.start_pending; }
/* (hf_looper_6, tried; easy to take out) a lane's Source as the host gets it: Pads is what the pads played last, the
 * kit (Kit) or a firmware (Played) */
static int src_res(const rfm_move_t *m, int src)
{
    if (src == RFM_MOVE_LOOP_SRC_PADS)
        return m->loop.pads_kit ? RFM_MOVE_LOOP_SRC_KIT : RFM_MOVE_LOOP_SRC_PLAYED;
    return src;
}
void rfmv_loop_pads(rfm_move_t *m, int kit) { m->loop.pads_kit = (uint8_t)(kit != 0); }
static void slot_name(int s, char *o, int cap) { snprintf(o, (size_t)cap, "%d-%d", lane_of(s) + 1, scene_of(s) + 1); }
static int loop_steps(const rfm_move_loop_slot_t *d) { return d->bars ? d->bars * RFM_MOVE_LOOP_STEPS : RFM_MOVE_LOOP_STEPS; }
static void defaults(int32_t v[RFM_MOVE_LOOP_P_N], int bars)
{
    memset(v, 0, sizeof(int32_t) * RFM_MOVE_LOOP_P_N);
    v[RFM_MOVE_LOOP_P_LENGTH] = (bars > 0 ? bars : 1) * RFM_MOVE_LOOP_STEPS;
    v[RFM_MOVE_LOOP_P_LEVEL] = 100, v[RFM_MOVE_LOOP_P_PAN] = 64;
    v[RFM_MOVE_LOOP_P_MEND] = RFM_MOVE_LOOP_MK_ONE;     /* (round 2: the whole sound) */
}
static int p_min(int p) { return p == RFM_MOVE_LOOP_P_PITCH ? -2400 : p == RFM_MOVE_LOOP_P_LENGTH || p == RFM_MOVE_LOOP_P_MEND ? 1 : 0; }
static int p_max(const rfm_move_loop_slot_t *d, int p)
{
    switch (p) {
    case RFM_MOVE_LOOP_P_START: return loop_steps(d) - 1;
    case RFM_MOVE_LOOP_P_LENGTH: return RFM_MOVE_LOOP_MAX_STEPS;
    case RFM_MOVE_LOOP_P_MSTART: return RFM_MOVE_LOOP_MK_ONE - 1;
    case RFM_MOVE_LOOP_P_MEND: return RFM_MOVE_LOOP_MK_ONE;
    case RFM_MOVE_LOOP_P_PITCH: return 2400;
    case RFM_MOVE_LOOP_P_REVERSE:
    case RFM_MOVE_LOOP_P_MUTE: return 1;
    case RFM_MOVE_LOOP_P_WARP: return RFM_MOVE_LOOP_W_N - 1;
    default: return 127;
    }
}
static void empty_slot(rfm_move_loop_slot_t *d)
{
    memset(d, 0, sizeof *d);
    d->st = RFM_MOVE_LOOP_EMPTY;
    defaults(d->v, 1);
}

/* ================================================================ the host's actions === */
static void act(rfm_move_t *m, int kind, int index, int down, int vel, int value, int param, uint32_t take, const char *data)
{
    rfm_move_act_t a;
    memset(&a, 0, sizeof a);
    a.frame = m->seq.frame;
    a.kind = (uint8_t)kind, a.index = (uint8_t)index, a.down = (uint8_t)down, a.vel = (uint8_t)vel;
    a.value = (int16_t)value, a.param = (uint8_t)param, a.take = take;
    a.slot = m->fw.active < RFM_MOVE_FW_SLOTS ? m->fw.active : 0;
    a.ago_ms = m->loop.act_ago;                         /* (the step looper: its key's press, acted at its release) */
    if (data) {
        a.data = (const uint8_t *)data;
        a.len = (uint32_t)strlen(data);
    }
    if (m->fn)
        m->fn(m->ctx, &a);
}
static void send_set(rfm_move_t *m, int s, int p)
{
    if (p >= RFM_MOVE_LOOP_P_MSTART)                    /* (round 2: a marker in take) */
        act(m, RFM_MOVE_ACT_LOOP_SET, s, 0, 0, 0, p, (uint32_t)CSL(m, s)->v[p], NULL);
    else
        act(m, RFM_MOVE_ACT_LOOP_SET, s, 0, 0, CSL(m, s)->v[p], p, 0, NULL);
}
static int src_res(const rfm_move_t *m, int src);
static void send_lane(rfm_move_t *m, int l, int p)
{
    const int v = p == RFM_MOVE_LOOP_L_SOURCE ? src_res(m, m->loop.lane[l][p]) : m->loop.lane[l][p];
    act(m, RFM_MOVE_ACT_LOOP_SET, RFM_MOVE_LOOP_LANE0 + l, 0, 0, v, p, 0, NULL);
}
static void send_mix(rfm_move_t *m)
{
    rfm_move_act_t a;
    int j;
    memset(&a, 0, sizeof a);
    a.frame = m->seq.frame;
    a.kind = RFM_MOVE_ACT_MIX, a.slot = RFM_MOVE_LOOP_SLOT;
    for (j = 0; j < RFM_MOVE_KIT_MIX_N; j++)
        a.mix[j] = m->loop.mix[j];
    if (m->fn)
        m->fn(m->ctx, &a);
}
static void send_slot(rfm_move_t *m, int s)             /* its sound and settings */
{
    const rfm_move_loop_slot_t *d = CSL(m, s);
    int p;
    act(m, RFM_MOVE_ACT_LOOP_LOAD, s, 0, 0, has_loop(d) ? d->bars : 0, 0, has_loop(d) ? d->bpm10 : 0u, has_loop(d) ? d->path : NULL);
    for (p = 0; p < RFM_MOVE_LOOP_P_N; p++)
        send_set(m, s, p);
}
void rfm_move_loop_sync(rfm_move_t *m)
{
    int s, l, p;
    if (!rfmv_loop_cap(m))
        return;
    for (s = 0; s < NSLOT; s++) {
        if (has_loop(CSL(m, s)))
            SL(m, s)->st = RFM_MOVE_LOOP_LOADING;
        send_slot(m, s);
    }
    for (l = 0; l < LANES; l++)
        for (p = 0; p < RFM_MOVE_LOOP_L_N; p++)
            send_lane(m, l, p);
    send_mix(m);
}
static int lq(const rfm_move_t *m) { return m->seq.launch_q < RFM_MOVE_LQ_N ? m->seq.launch_q : RFM_MOVE_LQ_BAR; }
static void msg(rfm_move_t *m, const char *a, const char *b)
{
    rfm_move_loop_t *t = LP(m);
    snprintf(t->msg, sizeof t->msg, "%s", a);
    snprintf(t->msg2, sizeof t->msg2, "%s", b ? b : "");
    t->msg_ms = now(m) ? now(m) : 1;
    t->kpop = -1, t->lvl = 0;
    touched(m);
}
static int msg_up(const rfm_move_t *m) { return m->loop.msg_ms && now(m) - m->loop.msg_ms < RFM_MOVE_POPUP_MS; }

/* ================================================================ the host's status === */
static int lane_play(const rfm_move_t *m, int l) { return m->loop.st_ok ? m->loop.st.lane[l].play : -1; }
/* what waits for its launch time in lane l: a scene, STOP, -1 nothing (asked and not confirmed: as asked) */
static int lane_next(const rfm_move_t *m, int l)
{
    if (m->loop.ask[l] >= 0)
        return m->loop.ask[l];
    return m->loop.st_ok ? m->loop.st.lane[l].next : -1;
}
/* a slot's recording: RFM_MOVE_LOOP_RS_* (the host's when it lists it, else as asked) */
static int rec_state(const rfm_move_t *m, int s)
{
    const rfm_move_loop_t *t = &m->loop;
    int i;
    if (t->st_ok)
        for (i = 0; i < 2; i++)
            if (t->st.rec[i].slot == s && t->st.rec[i].state) {
                if (t->rs[s] == RFM_MOVE_LOOP_RS_ENDING && t->st.rec[i].state == RFM_MOVE_LOOP_RS_RECORDING)
                    return RFM_MOVE_LOOP_RS_ENDING;
                return t->st.rec[i].state;
            }
    return t->rs[s];
}
static int rec_any(const rfm_move_t *m)                 /* the slot recording or armed (the first), -1 */
{
    int s;
    for (s = 0; s < NSLOT; s++)
        if (rec_state(m, s) == RFM_MOVE_LOOP_RS_RECORDING || rec_state(m, s) == RFM_MOVE_LOOP_RS_ENDING)
            return s;
    for (s = 0; s < NSLOT; s++)
        if (rec_state(m, s) == RFM_MOVE_LOOP_RS_ARMED)
            return s;
    return -1;
}
int rfmv_loop_recording(const rfm_move_t *m) { return rfmv_loop_cap(m) && rec_any(m) >= 0; }
static void to_say(rfm_move_t *m, int l, const char *what);
static void to_ic(rfm_move_t *m, int l, int ic_, int kept);
static int lane_next(const rfm_move_t *m, int l);
int rfm_move_loop_status(rfm_move_t *m, const rfm_move_loop_status_t *st)
{
    rfm_move_loop_t *t = LP(m);
    int l, changed;
    if (!rfmv_loop_cap(m) || !st)
        return 0;
    changed = !t->st_ok || memcmp(&t->st, st, sizeof *st) != 0;
    t->st = *st, t->st_ok = 1;
    for (l = 0; l < LANES; l++)                         /* (the step looper's key 4: the loop it brings back) */
        if (st->lane[l].play >= 0 && st->lane[l].play < SCENES)
            t->to_last[l] = (uint8_t)(st->lane[l].play + 1);
    for (l = 0; l < LANES; l++) {                       /* (an ask the host now has: its own state from here on) */
        const int a = t->ask[l], pl = st->lane[l].play, nx = st->lane[l].next;
        if (a < 0)
            continue;
        if (nx == a || (a == STOP && pl < 0 && nx < 0) || (a != STOP && pl == a && nx < 0))
            t->ask[l] = -1;
        else if (now(m) - t->ask_ms[l] > 4000u && nx < 0)
            t->ask[l] = -1;                             /* (a host that never took it: given up) */
    }
    {                                                   /* (a recording the host has: its own state; one it no longer
                                                         * lists and has not answered: as asked) */
        int s, i;
        for (s = 0; s < NSLOT; s++) {
            int listed = 0;
            for (i = 0; i < 2; i++)
                listed |= st->rec[i].slot == s && st->rec[i].state;
            if (listed && t->rs[s] == RFM_MOVE_LOOP_RS_ARMED && (st->rec[0].slot == s ? st->rec[0].state : st->rec[1].state) ==
                                                                    RFM_MOVE_LOOP_RS_RECORDING)
                t->rs[s] = RFM_MOVE_LOOP_RS_RECORDING;
        }
    }
    for (l = 0; l < LANES; l++) {                       /* (2026-11-29) a take has ended and its loop plays: PLAY */
        int i, rec = 0;
        for (i = 0; i < 2; i++)
            rec |= st->rec[i].state >= RFM_MOVE_LOOP_RS_RECORDING && st->rec[i].slot >= 0 && st->rec[i].slot / SCENES == l;
        if (rec)
            t->pan_rms[l] = now(m) ? now(m) : 1;
        else if (t->pan_rms[l] && now(m) - t->pan_rms[l] > 600u)
            t->pan_rms[l] = 0;
        else if (t->pan_rms[l] && st->lane[l].play >= 0 && running(m) && lane_next(m, l) != STOP) {
            t->pan_rms[l] = 0;
            if (rfmv_loop_to_steps(m) && !t->to_down)
                to_say(m, l, "Play"), to_ic(m, l, TI_PLAY, 0);
        }
    }
    return changed && (rfmv_loop_shown(m) || (rfmv_smp_shown(m) && m->smp.tab == RFM_MOVE_SMP_TAB_LOOPS));
}

/* ================================================================ the project's part === */
static void lanes_default(rfm_move_t *m)
{
    int l;
    for (l = 0; l < LANES; l++) {
        m->loop.lane[l][RFM_MOVE_LOOP_L_SOURCE] = RFM_MOVE_LOOP_SRC_PLAYED;
        m->loop.lane[l][RFM_MOVE_LOOP_L_LENGTH] = 0;
        m->loop.lane[l][RFM_MOVE_LOOP_L_LEVEL] = 100;
    }
}
void rfmv_loop_clear(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    int s;
    for (s = 0; s < NSLOT; s++)
        empty_slot(&t->slot[s]);
    lanes_default(m);
    memset(t->mix, 0, sizeof t->mix);
    t->mix[RFM_MOVE_KIT_MIX_LEVEL] = 100, t->mix[RFM_MOVE_KIT_MIX_PAN] = 64;
    t->cur = 0, t->page = PG_LOOPS;
    t->und = 0, t->und_rec = 0;
    t->cin = 0, t->to_on = 0;
    memset(t->to_target, 0, sizeof t->to_target);
    memset(t->tlong, 0, sizeof t->tlong);
}
static void w16(uint8_t *p, int v) { p[0] = (uint8_t)(v & 0xFF), p[1] = (uint8_t)((v >> 8) & 0xFF); }
static int r16s(const uint8_t *p) { return (int16_t)(uint16_t)(p[0] | p[1] << 8); }
static void w32(uint8_t *p, uint32_t v) { w16(p, (int)(v & 0xFFFF)), w16(p + 2, (int)(v >> 16)); }
static uint32_t r32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
void rfmv_loop_write(const rfm_move_t *m, uint8_t *p)
{
    const rfm_move_loop_t *t = &m->loop;
    int s, l, j;
    memset(p, 0, RFM_MOVE_LOOP_BYTES);
    p[0] = 1, p[1] = t->cur, p[2] = t->page;
    for (j = 0; j < RFM_MOVE_KIT_MIX_N; j++)
        p[3 + j] = t->mix[j];
    p[8] = t->cin, p[9] = 0;                            /* (version 20; hf_steplooper_9: byte 9, the step looper's on,
                                                         * is no longer saved: every project opens with it off) */
    p[10] = 1;                                          /* (2026-11-27, batch 2: the Warp page, Repitch's Pitch rule) */
    p += 16;
    for (l = 0; l < LANES; l++, p += 4)                 /* (hf_steplooper_11: byte 3 the step looper's next target,
                                                         * scene + 1) */
        p[0] = t->lane[l][0], p[1] = t->lane[l][1], p[2] = t->lane[l][2], p[3] = t->to_target[l];
    for (s = 0; s < NSLOT; s++, p += RFM_MOVE_LOOP_SLOT_BYTES) {
        const rfm_move_loop_slot_t *d = &t->slot[s];
        if (!has_loop(d))
            continue;                                   /* (an empty slot: zeros) */
        memcpy(p, d->path, RFM_MOVE_LOOP_PATH);
        p[RFM_MOVE_LOOP_PATH - 1] = 0;
        p[RFM_MOVE_LOOP_PATH] = d->bars;
        w16(p + RFM_MOVE_LOOP_PATH + 1, d->bpm10);
        for (j = 0; j < RFM_MOVE_LOOP_P_N_V19; j++)
            w16(p + RFM_MOVE_LOOP_PATH + 3 + 2 * j, d->v[j]);
        for (j = 0; j < 2; j++)                         /* (version 20) the markers */
            w32(p + RFM_MOVE_LOOP_SLOT_BYTES_V19 + 4 * j, (uint32_t)d->v[RFM_MOVE_LOOP_P_MSTART + j]);
    }
}
static int str_ok(const uint8_t *p, int cap)            /* printable, NUL padded */
{
    int i, end = 0;
    for (i = 0; i < cap; i++) {
        if (!p[i])
            end = 1;
        else if (end || p[i] < 32 || p[i] > 126)
            return 0;
    }
    return end;
}
int rfmv_loop_check(const uint8_t *p, int ver)
{
    const int sb = ver >= 20 ? RFM_MOVE_LOOP_SLOT_BYTES : RFM_MOVE_LOOP_SLOT_BYTES_V19;
    int s, l, j;
    if (p[0] != 1 || p[1] >= NSLOT || p[2] >= PG_N || (ver >= 20 && (p[8] >= RFM_MOVE_LOOP_COUNTINS || p[9] > 1)))
        return -1;
    for (j = 0; j < RFM_MOVE_KIT_MIX_N; j++)
        if (p[3 + j] > 127)
            return -1;
    p += 16;
    for (l = 0; l < LANES; l++, p += 4)
        if (p[0] >= RFM_MOVE_LOOP_SRC_N || p[1] >= RFM_MOVE_LOOP_LENGTHS || p[2] > 127)
            return -1;
    for (s = 0; s < NSLOT; s++, p += sb) {
        rfm_move_loop_slot_t d;
        if (!str_ok(p, RFM_MOVE_LOOP_PATH))
            return -1;
        if (!p[0]) {                                    /* (an empty slot: zeros) */
            for (j = 0; j < sb; j++)
                if (p[j])
                    return -1;
            continue;
        }
        if (!p[RFM_MOVE_LOOP_PATH] || p[RFM_MOVE_LOOP_PATH] > RFM_MOVE_LOOP_MAX_BARS)
            return -1;
        d.bars = p[RFM_MOVE_LOOP_PATH];
        for (j = 0; j < RFM_MOVE_LOOP_P_N_V19; j++) {
            const int v = r16s(p + RFM_MOVE_LOOP_PATH + 3 + 2 * j);
            if (j == RFM_MOVE_LOOP_P_LENGTH && ver < 20 ? v < 1 || v > loop_steps(&d) : v < p_min(j) || v > p_max(&d, j))
                return -1;
        }
        if (ver >= 20) {
            const uint32_t a = r32(p + RFM_MOVE_LOOP_SLOT_BYTES_V19), b = r32(p + RFM_MOVE_LOOP_SLOT_BYTES_V19 + 4);
            if (a >= b || b > RFM_MOVE_LOOP_MK_ONE)
                return -1;
        }
    }
    return 0;
}
void rfmv_loop_read(rfm_move_t *m, const uint8_t *p, int ver)
{
    rfm_move_loop_t *t = LP(m);
    const uint8_t *const p0 = p;
    const int sb = ver >= 20 ? RFM_MOVE_LOOP_SLOT_BYTES : RFM_MOVE_LOOP_SLOT_BYTES_V19;
    int s, l, j;
    rfmv_loop_clear(m);
    t->cur = p[1], t->page = p[2];
    for (j = 0; j < RFM_MOVE_KIT_MIX_N; j++)
        t->mix[j] = p[3 + j];
    if (ver >= 20)
        t->cin = p[8];                                  /* (hf_steplooper_9: byte 9 ignored, the step looper off) */
    if (p[10] != 1 && t->page >= PG_WARP)
        t->page++;                                      /* (before batch 2: no Warp page) */
    p += 16;
    for (l = 0; l < LANES; l++, p += 4)
        t->lane[l][0] = p[0], t->lane[l][1] = p[1], t->lane[l][2] = p[2], t->to_target[l] = p[3] <= SCENES ? p[3] : 0;
    for (s = 0; s < NSLOT; s++, p += sb) {
        rfm_move_loop_slot_t *d = &t->slot[s];
        if (!p[0])
            continue;
        memcpy(d->path, p, RFM_MOVE_LOOP_PATH);
        d->path[RFM_MOVE_LOOP_PATH - 1] = 0;
        d->bars = p[RFM_MOVE_LOOP_PATH];
        d->bpm10 = (uint16_t)r16s(p + RFM_MOVE_LOOP_PATH + 1);
        for (j = 0; j < RFM_MOVE_LOOP_P_N_V19; j++)
            d->v[j] = r16s(p + RFM_MOVE_LOOP_PATH + 3 + 2 * j);
        if (ver >= 20)
            for (j = 0; j < 2; j++)
                d->v[RFM_MOVE_LOOP_P_MSTART + j] = (int32_t)r32(p + RFM_MOVE_LOOP_SLOT_BYTES_V19 + 4 * j);
        else {                                          /* (version 19: Start steps into the recording, Length the steps
                                                         * played: that part as the markers, played over Length's steps) */
            const int64_t tot = loop_steps(d), st = d->v[RFM_MOVE_LOOP_P_START], len = d->v[RFM_MOVE_LOOP_P_LENGTH];
            const int64_t e = st + len > tot ? tot : st + len;
            d->v[RFM_MOVE_LOOP_P_MSTART] = (int32_t)(st * RFM_MOVE_LOOP_MK_ONE / tot);
            d->v[RFM_MOVE_LOOP_P_MEND] = (int32_t)(e * RFM_MOVE_LOOP_MK_ONE / tot);
            d->v[RFM_MOVE_LOOP_P_START] = 0;
        }
        if (p0[10] != 1 && d->v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_REPITCH && d->v[RFM_MOVE_LOOP_P_PITCH])
            d->v[RFM_MOVE_LOOP_P_WARP] = RFM_MOVE_LOOP_W_BEATS;   /* (hf_cross_6: Repitch ignores Pitch now; a loop
                                                         * saved pitched keeps its pitch in Beats, still its steps) */
        d->st = RFM_MOVE_LOOP_LOADING;
    }
}
static void live_reset(rfm_move_t *m)                   /* what was asked or held goes */
{
    rfm_move_loop_t *t = LP(m);
    int l;
    for (l = 0; l < LANES; l++)
        t->ask[l] = -1;
    memset(t->rs, 0, sizeof t->rs);
    t->st_ok = 0, t->copy_src = -1, t->tap_slot = -1, t->kpop = -1, t->lvl = 0, t->pend = 0, t->sarm = 0, t->pend_take = 0;
    t->scopy = -1;
    t->und = 0, t->und_rec = 0;
    if (t->br)
        rfmv_kit_lbr_close(m);
    t->br = 0, t->ld_slot = 0, t->zslot = 0, t->za_slot = 0;
    memset(t->to_dub, 0, sizeof t->to_dub);             /* (hf_steplooper_11: to_target is the project's) */
    t->to_nxt = 0;
    memset(t->to_ev, 0, sizeof t->to_ev), memset(t->to_fl, 0, sizeof t->to_fl);
    memset(t->to_last, 0, sizeof t->to_last);
    memset(t->to_us, 0, sizeof t->to_us), memset(t->to_ur, 0, sizeof t->to_ur);
    t->to_uq = 0, t->to_dubw = 0;
    t->to_used = 0, t->to_held = 0, t->act_ago = 0;
}
/* (hf_looper_10) before a project load or switch: every recording and overdub cancelled at the host (R_CANCEL, Dub off),
 * so none writes into the next project's Loops/ (the host drops their answers too) */
void rfmv_loop_drop_live(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    int s, l;
    if (!rfmv_loop_cap(m))
        return;
    t->act_ago = 0;
    for (s = 0; s < NSLOT; s++)
        if (rec_state(m, s))
            act(m, RFM_MOVE_ACT_LOOP_REC, s, 0, 0, 0, RFM_MOVE_LOOP_R_CANCEL, 0, NULL), t->rs[s] = 0;
    for (l = 0; l < LANES; l++)
        if (t->to_dub[l]) {
            if (t->to_dubw != l + 1)
                act(m, RFM_MOVE_ACT_LOOP_DUB, t->to_dub[l] - 1, 0, 0, 0, 0, 0, NULL);
            t->to_dub[l] = 0;
        }
    t->dubq = 0, t->und_rec = 0, t->to_uq = 0, t->to_dubw = 0;
}
void rfmv_loop_loaded_project(rfm_move_t *m)
{
    if (!rfmv_loop_cap(m))
        return;
    live_reset(m);
    rfm_move_loop_sync(m);
}
void rfmv_loop_init(rfm_move_t *m)
{
    rfmv_loop_clear(m);
    live_reset(m);
}
void rfmv_loop_caps(rfm_move_t *m, int was)
{
    if (rfmv_loop_cap(m) && !was)
        rfm_move_loop_sync(m);
    else if (!rfmv_loop_cap(m) && was) {
        m->loop.on = 0;
        if (m->s.t4_kit == 2)
            m->s.t4_kit = 0;
    }
}

/* ================================================================ the view === */
void rfmv_loop_open(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    rfm_move_seq_t *q = &m->seq;
    if (!rfmv_loop_cap(m))
        return;
    if (q->projects)
        rfmv_view_close(m);
    rfmv_seq_menu_close(m);
    if (m->kit.on) {                                    /* (from the Kit view: what it was opened over is ours now) */
        if (!t->on && m->kit.prev_ok)
            t->prev_mode = m->kit.prev_mode, t->prev_track = m->kit.prev_track, t->prev_view = m->kit.prev_view,
            t->prev_ok = 1;
        m->kit.prev_ok = 0;
        rfmv_kit_close(m, 0);
    }
    if (!t->on) {
        if (!t->prev_ok)
            t->prev_mode = m->s.mode, t->prev_track = q->sel_track, t->prev_view = q->view, t->prev_ok = 1;
        t->turned = 0, t->kpop = -1;
    }
    t->on = 1;
    if (m->s.mode != RFM_MOVE_MODE_SEQ)
        rfmv_mode_set(m, RFM_MOVE_MODE_SEQ);
    q->view = 0;
    if (m->s.t4_kit != 2)
        m->s.t4_kit = 2, rfmv_changed(m);
    rfmv_pop(m, POP_T4, 3);
    touched(m);
}
void rfmv_loop_close(rfm_move_t *m, int restore)
{
    rfm_move_loop_t *t = LP(m);
    if (!t->on)
        return;
    t->on = 0, t->kpop = -1, t->copy_src = -1, t->down = 0, t->pend = 0, t->sarm = 0, t->pend_take = 0,
    t->lvl = 0;
    if (t->br)                                          /* (round 2: the browser closed with the view) */
        rfmv_kit_lbr_close(m), t->br = 0;
    if (restore && t->prev_ok) {
        if (t->prev_mode != RFM_MOVE_MODE_SEQ)
            rfmv_mode_set(m, t->prev_mode);
        else {
            rfmv_seq_select(m, t->prev_track);
            m->seq.view = t->prev_view;
        }
    }
    t->prev_ok = 0;
}

/* (hf_looper_11) a take's To Looper (the sampler's actions): the Looper view, its slots blinking; a slot's pad puts the
 * take there (LOOP_FILE from the takes; Warp Beats, as every loaded sound); Back: nothing */
void rfmv_loop_to(rfm_move_t *m, uint32_t take)
{
    if (!rfmv_loop_cap(m) || !take)
        return;
    rfmv_loop_open(m);
    if (m->loop.br)
        rfmv_kit_lbr_close(m), m->loop.br = 0;
    m->loop.pend_take = take, m->loop.sarm = 0;
    msg(m, "To Looper", NULL);
}
/* ================================================================ the gestures === */
static void choose(rfm_move_t *m, int s, int page_follows)
{
    rfm_move_loop_t *t = LP(m);
    (void)page_follows;                                 /* (round 2, the owner's: the page stays; an empty slot's Loop
                                                         * page shows it empty) */
    t->cur = (uint8_t)(s & (NSLOT - 1));
    t->bank = (uint8_t)(scene_of(t->cur) / BANK);       /* (vertical lanes: its scenes in view) */
    if (t->to_target[lane_of(t->cur)] != scene_of(t->cur) + 1)
        t->to_nxt &= (uint8_t)~(1u << lane_of(t->cur)); /* (another slot of the lane chosen: Next's goes) */
    rfmv_seq_dirty(m);
    touched(m);
}
/* (the RC-505 keys) slot s is about to change from was: its lane's Undo (key 1 held) */
static void lane_keep(rfm_move_t *m, int s, const rfm_move_loop_slot_t *was, int undone)
{
    rfm_move_loop_t *t = LP(m);
    const int l = lane_of(s);
    t->to_us[l] = (uint8_t)(s + 1), t->to_ur[l] = (uint8_t)(undone != 0), t->to_uw[l] = *was;
}
static void undo_keep(rfm_move_t *m, const int *slots, int n, const char *what)
{
    rfm_move_loop_t *t = LP(m);
    int i;
    t->und = 1, t->und_n = (uint8_t)n;
    for (i = 0; i < n && i < LANES; i++) {
        t->und_s[i] = (uint8_t)slots[i], t->und_slot[i] = t->slot[slots[i]];
        lane_keep(m, slots[i], &t->slot[slots[i]], 0);
    }
    snprintf(t->und_what, sizeof t->und_what, "%s", what);
}
static void launch(rfm_move_t *m, int s, int now_)
{
    rfm_move_loop_t *t = LP(m);
    const int l = lane_of(s);
    act(m, RFM_MOVE_ACT_LOOP_LAUNCH, s, 1, 0, now_ ? RFM_MOVE_LQ_INSTANT : lq(m), 0, 0, NULL);
    t->ask[l] = (int8_t)scene_of(s), t->ask_ms[l] = now(m);
}
static void stop_lane(rfm_move_t *m, int l, int now_)
{
    rfm_move_loop_t *t = LP(m);
    act(m, RFM_MOVE_ACT_LOOP_LAUNCH, l * SCENES, 0, 0, now_ ? RFM_MOVE_LQ_INSTANT : lq(m), 0, 0, NULL);
    t->ask[l] = STOP, t->ask_ms[l] = now(m);
}
static void rec_cancel(rfm_move_t *m, int s)
{
    rfm_move_loop_t *t = LP(m);
    act(m, RFM_MOVE_ACT_LOOP_REC, s, 0, 0, 0, RFM_MOVE_LOOP_R_CANCEL, 0, NULL);
    t->rs[s] = 0;
    if (t->und_rec == s + 1)
        t->und_rec = 0;
}
static void rec_end(rfm_move_t *m, int s)
{
    act(m, RFM_MOVE_ACT_LOOP_REC, s, 0, 0, 0, RFM_MOVE_LOOP_R_END, 0, NULL);
    LP(m)->rs[s] = RFM_MOVE_LOOP_RS_ENDING;
}
/* a recording into s from the next bar (stopped: armed); one running elsewhere ends at that bar, one armed elsewhere
 * goes */
static void rec_start_bars(rfm_move_t *m, int s, int bars);
static void rec_start(rfm_move_t *m, int s) { rec_start_bars(m, s, 0); }
/* bars > 0: that many (the step looper's Replace: the loop it replaces), else the lane's Length */
static void rec_start_bars(rfm_move_t *m, int s, int bars)
{
    rfm_move_loop_t *t = LP(m);
    const int l = lane_of(s), o = rec_any(m);
    if (o >= 0 && o != s) {
        if (rec_state(m, o) == RFM_MOVE_LOOP_RS_ARMED)
            rec_cancel(m, o);
        else if (rec_state(m, o) == RFM_MOVE_LOOP_RS_RECORDING)
            rec_end(m, o);
    }
    act(m, RFM_MOVE_ACT_LOOP_REC, s, 1, src_res(m, t->lane[l][RFM_MOVE_LOOP_L_SOURCE]),
        bars > 0 ? clampi(bars, 1, RFM_MOVE_LOOP_MAX_BARS) : LEN_BARS[t->lane[l][RFM_MOVE_LOOP_L_LENGTH] % RFM_MOVE_LOOP_LENGTHS],
        RFM_MOVE_LOOP_R_START, 0, NULL);
    t->tlong[s] = 0;
    t->rs[s] = RFM_MOVE_LOOP_RS_ARMED;
    t->und_rec = (uint8_t)(s + 1), t->und_rec_was = t->slot[s];
    t->ask[l] = -1;
    choose(m, s, 0);
}
/* a scene: each lane plays its loop in the column, a lane with none there stops; stopped: the transport starts (as
 * session view's scene pads) */
static void scene_launch(rfm_move_t *m, int sc_, int now_)
{
    int l;
    for (l = 0; l < LANES; l++) {
        const int s = l * SCENES + sc_;
        if (rec_state(m, s))
            continue;                                   /* (a recording there goes on) */
        if (has_loop(CSL(m, s)))
            launch(m, s, now_);
        else if (lane_play(m, l) >= 0 || lane_next(m, l) >= 0)
            stop_lane(m, l, now_);
    }
    if (!running(m))
        rfmv_seq_start(m);
    touched(m);
}
static int dbl(const rfm_move_t *m, int slot, int kind)
{
    const rfm_move_loop_t *t = &m->loop;
    return t->tap_slot == slot && t->tap_kind == kind && now(m) - t->tap_ms < RFM_MOVE_DOUBLE_MS;
}
static void tap_mark(rfm_move_t *m, int slot, int kind, int was_dbl)
{
    rfm_move_loop_t *t = LP(m);
    t->tap_slot = (int8_t)(was_dbl ? -1 : slot), t->tap_kind = (uint8_t)kind, t->tap_ms = now(m);
}
/* a pad's tap on slot s (the gestures card lp_rec_gesture a, lp_launch a) */
static void slot_tap(rfm_move_t *m, int s, int rec_empty)
{
    const int l = lane_of(s), rs = rec_state(m, s);
    if (rs == RFM_MOVE_LOOP_RS_ARMED) {                 /* (armed: tapped again, it goes) */
        rec_cancel(m, s);
        msg(m, "Cancelled", NULL);
        return;
    }
    if (rs == RFM_MOVE_LOOP_RS_RECORDING) {             /* (the red pad: it ends at the next bar) */
        rec_end(m, s);
        touched(m);
        return;
    }
    if (rs == RFM_MOVE_LOOP_RS_ENDING)
        return;
    if (!has_loop(CSL(m, s))) {
        if (rec_empty)
            rec_start(m, s);
        else                                            /* (round 2, the owner's: off the Record page an empty slot's
                                                         * tap chooses it; the jog's click loads into it) */
            choose(m, s, 0), touched(m);
        return;
    }
    choose(m, s, 0);
    if (dbl(m, s, 1)) {                                 /* (a double click: the same thing now) */
        launch(m, s, 1);
        tap_mark(m, s, 1, 1);
    } else if (dbl(m, s, 2)) {
        stop_lane(m, l, 1);
        tap_mark(m, s, 2, 1);
    } else if (lane_play(m, l) == scene_of(s) && lane_next(m, l) < 0) {
        stop_lane(m, l, 0);
        tap_mark(m, s, 2, 0);
    } else {
        launch(m, s, 0);
        tap_mark(m, s, 1, 0);
    }
}
static void scene_tap(rfm_move_t *m, int sc_)
{
    const int key = 64 + sc_, d = dbl(m, key, 3);
    scene_launch(m, sc_, d);
    tap_mark(m, key, 3, d);
}
static void slot_delete(rfm_move_t *m, int s)
{
    rfm_move_loop_t *t = LP(m);
    char nm[8];
    if (rec_state(m, s)) {
        rec_cancel(m, s);
        msg(m, "Cancelled", NULL);
        return;
    }
    if (!has_loop(CSL(m, s)))
        return;
    slot_name(s, nm, sizeof nm);
    undo_keep(m, &s, 1, nm);
    if (lane_play(m, lane_of(s)) == scene_of(s) || lane_next(m, lane_of(s)) == scene_of(s))
        t->ask[lane_of(s)] = -1;
    empty_slot(SL(m, s));
    send_slot(m, s);
    rfmv_seq_dirty(m);
    msg(m, "Deleted", nm);
}
static void scene_delete(rfm_move_t *m, int sc_)
{
    int l, sl[LANES], n = 0;
    char nm[12];
    for (l = 0; l < LANES; l++)
        if (has_loop(CSL(m, l * SCENES + sc_)) && !rec_state(m, l * SCENES + sc_))
            sl[n++] = l * SCENES + sc_;
    if (!n)
        return;
    snprintf(nm, sizeof nm, "Scene %d", sc_ + 1);
    undo_keep(m, sl, n, nm);
    for (l = 0; l < n; l++) {
        empty_slot(SL(m, sl[l]));
        send_slot(m, sl[l]);
    }
    rfmv_seq_dirty(m);
    msg(m, "Deleted", nm);
}
static void slot_copy(rfm_move_t *m, int from, int to)
{
    rfm_move_loop_t *t = LP(m);
    char a[8], b[8], w[16];
    int p;
    if (from == to || rec_state(m, to))
        return;
    slot_name(from, a, sizeof a), slot_name(to, b, sizeof b);
    undo_keep(m, &to, 1, b);
    t->slot[to] = t->slot[from];
    act(m, RFM_MOVE_ACT_LOOP_COPY, to, 0, 0, 0, 0, (uint32_t)from, NULL);
    for (p = 0; p < RFM_MOVE_LOOP_P_N; p++)
        send_set(m, to, p);
    choose(m, to, 0);
    rfmv_seq_dirty(m);
    snprintf(w, sizeof w, "%s>%s", a, b);
    msg(m, "Copied", w);
}
static void undo(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    int i;
    if (!t->und)
        return;
    for (i = 0; i < t->und_n; i++) {
        const int s = t->und_s[i];
        if (rec_state(m, s))
            rec_cancel(m, s);
        lane_keep(m, s, &t->slot[s], 1);                /* (key 1 held: Redo) */
        t->slot[s] = t->und_slot[i];
        if (has_loop(&t->slot[s]))
            t->slot[s].st = RFM_MOVE_LOOP_LOADING;
        send_slot(m, s);
    }
    t->und = 0;
    rfmv_seq_dirty(m);
    msg(m, "Undo", t->und_what);
}
static void mute_flip(rfm_move_t *m, int s)
{
    rfm_move_loop_slot_t *d = SL(m, s);
    char nm[8];
    if (!has_loop(d))
        return;
    d->v[RFM_MOVE_LOOP_P_MUTE] = (int16_t)!d->v[RFM_MOVE_LOOP_P_MUTE];
    send_set(m, s, RFM_MOVE_LOOP_P_MUTE);
    rfmv_seq_dirty(m);
    slot_name(s, nm, sizeof nm);
    choose(m, s, 0);
    msg(m, d->v[RFM_MOVE_LOOP_P_MUTE] ? "Muted" : "Unmuted", nm);
}
static int held_slot(const rfm_move_t *m)               /* a slot's pad held (the latest pressed), -1 */
{
    const rfm_move_loop_t *t = &m->loop;
    int p, best = -1;
    uint32_t at = 0;
    for (p = 0; p < 32; p++)
        if ((t->down >> p & 1) && p % 8 < LANES && (best < 0 || t->pad_ms[p] - at < 0x80000000u))
            best = p, at = t->pad_ms[p];
    return best < 0 ? -1 : slot_of_pad(best);
}
/* (2026-11-27, the musician's review hf_looper_5, the owner's "same rules as session view. Double click a clip to
 * stop") a slot's pad, as session view's clip pads (seq_ui.c): a loop playing: a click keeps it playing (chosen), a
 * double click stops it now; a loop not playing: a click launches it at the launch time (at the pad's release, from
 * its press: a hold used for the volume knob or Sample starts nothing), a double click now; an empty slot: on the
 * Record page it records (the page is the looper's Rec armed), elsewhere it is chosen and its lane stops at the launch
 * time (a double click: now), as session view's empty slot stops its track. A recording: its pad ends it at the bar,
 * armed: cancelled (as before) */
static void pad_press(rfm_move_t *m, int p, int s)
{
    rfm_move_loop_t *t = LP(m);
    const int l = lane_of(s), rs = rec_state(m, s);
    if (rs) {
        slot_tap(m, s, 0);
        return;
    }
    choose(m, s, 0);
    if (!has_loop(CSL(m, s))) {
        if (t->page == PG_RECORD) {
            rec_start(m, s);
            return;
        }
        if (dbl(m, s, 4)) {
            if (lane_play(m, l) >= 0 || lane_next(m, l) >= 0)
                stop_lane(m, l, 1);
            tap_mark(m, s, 4, 1);
        } else {
            if (lane_play(m, l) >= 0 || (lane_next(m, l) >= 0 && lane_next(m, l) != STOP))
                stop_lane(m, l, 0);
            tap_mark(m, s, 4, 0);
        }
        touched(m);
        return;
    }
    if (dbl(m, s, 2)) {                                 /* (it played before the first click: it stops now) */
        stop_lane(m, l, 1);
        tap_mark(m, s, 2, 1);
    } else if (dbl(m, s, 1)) {                          /* (the first click's launch, now) */
        t->pend &= ~(1u << p);
        launch(m, s, 1);
        tap_mark(m, s, 1, 1);
    } else if (lane_play(m, l) == scene_of(s) && lane_next(m, l) < 0) {
        tap_mark(m, s, 2, 0);                           /* (playing: it plays on, chosen) */
    } else {
        t->pend |= 1u << p;                             /* (its launch at the release) */
        tap_mark(m, s, 1, 0);
    }
    touched(m);
}
/* (vertical lanes) column 8, the scene pads, as session view's: a tap plays the row in every lane at the launch time
 * (a lane with none there stops; stopped: the transport starts), a double click now; Shift + it: that scene's loops
 * stop (double: now); Delete held + it: the scene emptied; Copy held + it, then another: copied there (one Undo) */
static void scene_pad(rfm_move_t *m, int sc_)
{
    rfm_move_loop_t *t = LP(m);
    rfm_move_seq_t *q = &m->seq;
    int l;
    if (q->mods & SEQ_M_DELETE) {
        q->mods_used |= SEQ_M_DELETE;
        scene_delete(m, sc_);
        return;
    }
    if (q->mods & SEQ_M_COPY) {
        q->mods_used |= SEQ_M_COPY;
        if (t->scopy < 0)
            t->scopy = (int8_t)sc_;
        else if (t->scopy != sc_) {
            int sl[LANES], n = 0;
            char w[16];
            for (l = 0; l < LANES; l++)
                if (has_loop(CSL(m, l * SCENES + t->scopy)) && !rec_state(m, l * SCENES + sc_))
                    sl[n++] = l * SCENES + sc_;
            if (n) {
                undo_keep(m, sl, n, "Scene");
                for (l = 0; l < n; l++) {
                    const int to = sl[l], from = lane_of(to) * SCENES + t->scopy;
                    int p;
                    t->slot[to] = t->slot[from];
                    act(m, RFM_MOVE_ACT_LOOP_COPY, to, 0, 0, 0, 0, (uint32_t)from, NULL);
                    for (p = 0; p < RFM_MOVE_LOOP_P_N; p++)
                        send_set(m, to, p);
                }
                rfmv_seq_dirty(m);
                snprintf(w, sizeof w, "%d>%d", t->scopy + 1, sc_ + 1);
                msg(m, "Copied", w);
            }
        }
        touched(m);
        return;
    }
    if (t->mdown) {                                     /* (Mute + a scene: nothing) */
        t->mdown = 2;
        return;
    }
    if (q->mods & SEQ_M_SHIFT) {                        /* (session view's Shift + a scene: its loops stop) */
        const int d = dbl(m, 88 + sc_, 5);
        q->mods_used |= SEQ_M_SHIFT;
        for (l = 0; l < LANES; l++)
            if (lane_play(m, l) == sc_ || lane_next(m, l) == sc_)
                stop_lane(m, l, d);
        tap_mark(m, 88 + sc_, 5, d);
        touched(m);
        return;
    }
    scene_tap(m, sc_);
}
static void pad_down(rfm_move_t *m, int p)
{
    rfm_move_loop_t *t = LP(m);
    rfm_move_seq_t *q = &m->seq;
    const int s = slot_of_pad(p);
    const uint32_t at = now(m);
    t->down |= 1u << p;
    t->pad_ms[p] = at;
    t->msg_ms = 0;
    if (p % 8 == SCOL) {                                /* (vertical lanes) the scene pads */
        if (!t->br && !t->pend_take && !t->sarm)
            scene_pad(m, t->bank * BANK + pad_row(p));
        return;
    }
    if (s < 0)
        return;                                         /* (columns 5-7: dark and dead) */
    if (t->br) {                                        /* (round 2) the browser open: a pad chooses where it loads */
        choose(m, s, 0), touched(m);
        return;
    }
    if (t->pend_take) {                                 /* (hf_looper_11) a take's To Looper: into this slot */
        char nm[8];
        if (rec_state(m, s))
            rec_cancel(m, s);
        act(m, RFM_MOVE_ACT_LOOP_FILE, s, 0, 0, RFM_MOVE_KIT_PL_TAKES, 0, t->pend_take, NULL);
        t->pend_take = 0;
        choose(m, s, 0);
        t->ld_slot = (uint8_t)(s + 1);
        t->und_rec = (uint8_t)(s + 1), t->und_rec_was = t->slot[s];
        slot_name(s, nm, sizeof nm);
        msg(m, "To Looper", nm);
        return;
    }
    if (t->sarm && !(q->mods & (SEQ_M_COPY | SEQ_M_DELETE | SEQ_M_SHIFT))) {   /* (hf_cross_3, Move's order) Sample
                                                         * armed, then a pad: it records into that slot, full or not
                                                         * (Undo: what it had) */
        t->sarm = 0;
        if (!rec_state(m, s))
            rec_start(m, s);
        else
            slot_tap(m, s, 0);
        return;
    }
    if (q->mods & SEQ_M_COPY) {                         /* Copy held: the source, then each slot a target */
        q->mods_used |= SEQ_M_COPY;
        if (t->copy_src < 0) {
            if (has_loop(CSL(m, s)))
                t->copy_src = (int8_t)s, choose(m, s, 0);
        } else
            slot_copy(m, t->copy_src, s);
        touched(m);
        return;
    }
    if (q->mods & SEQ_M_DELETE) {
        q->mods_used |= SEQ_M_DELETE;
        slot_delete(m, s);
        return;
    }
    if (t->mdown) {                                     /* Mute held + a loop */
        t->mdown = 2;
        mute_flip(m, s);
        return;
    }
    if (q->mods & SEQ_M_SHIFT) {                        /* (hf_cross_4, the owner's "keep shift + pad to select
                                                         * silently": as the kit's and session view's; it was lp_scene
                                                         * b, the column's scene) Shift + a pad: chosen, nothing plays */
        q->mods_used |= SEQ_M_SHIFT;
        choose(m, s, 1);
        return;
    }
    pad_press(m, p, s);
}
static void pad_up(rfm_move_t *m, int p)
{
    rfm_move_loop_t *t = LP(m);
    const uint32_t held = now(m) - t->pad_ms[p];
    t->down &= ~(1u << p);
    t->up_ms[p] = now(m);
    if (t->pend >> p & 1) {                             /* (hf_looper_5) a stopped loop's click: it launches now, at
                                                         * the launch time from its press (held long: from now) */
        const int s = slot_of_pad(p);
        t->pend &= ~(1u << p);
        if (s >= 0 && has_loop(CSL(m, s)) && !rec_state(m, s)) {
            t->act_ago = (uint16_t)(held < RFM_MOVE_SEQ_HOLD_MS ? held : 0);
            launch(m, s, 0);
            t->act_ago = 0;
        }
    }
}
/* ================================================================ the knobs === */
static int knob_job(const rfm_move_t *m, int k)
{
    const rfm_move_loop_t *t = &m->loop;
    const int j = PAGE_K[t->page % PG_N][k & 7];
    if (t->br)
        return -1;                                      /* (the browser: no knobs) */
    if (j >= 0 && j < RFM_MOVE_LOOP_P_N && !has_loop(CSL(m, t->cur)))
        return -1;                                      /* (an empty slot: its settings dark) */
    if ((j == KG_INLVL || j == KG_MON) && !rfmv_smp_cap(m))
        return -1;
    if (j == RFM_MOVE_LOOP_P_PITCH && CSL(m, t->cur)->v[RFM_MOVE_LOOP_P_WARP] == RFM_MOVE_LOOP_W_REPITCH)
        return -1;                                      /* (hf_cross_6, the kit's rule: Repitch's rate is the fit) */
    return j;
}
static int warp_rank(int w)
{
    int i;
    for (i = 0; i < RFM_MOVE_LOOP_W_N; i++)
        if (WARP_ORDER[i] == w)
            return i;
    return 0;
}
/* (round 2) a marker's frame and back (0..MK_ONE of the sound's frames; 0 frames: of 1024) */
static uint32_t mk_frames(const rfm_move_loop_slot_t *d) { return d->frames ? d->frames : 1024u; }
static uint32_t mk_frame(const rfm_move_loop_slot_t *d, int32_t v)
{
    return (uint32_t)(((uint64_t)(uint32_t)v * mk_frames(d) + RFM_MOVE_LOOP_MK_ONE / 2) / RFM_MOVE_LOOP_MK_ONE);
}
static int32_t mk_of(const rfm_move_loop_slot_t *d, uint64_t f)
{
    const uint64_t n = mk_frames(d);
    return (int32_t)((f >= n ? n : f) * RFM_MOVE_LOOP_MK_ONE / n);
}
/* the close-up's window: frames [lo, lo + span) about the marker (Shift: nearer), the zoom 8 (Shift 256) */
static void mk_win(const rfm_move_t *m, int j, int64_t *lo, uint32_t *span)
{
    const rfm_move_loop_slot_t *d = CSL(m, m->loop.cur);
    uint32_t sp = mk_frames(d) / ((m->seq.mods & SEQ_M_SHIFT) ? 256u : 8u);
    if (sp < 64)
        sp = 64;
    *span = sp, *lo = (int64_t)mk_frame(d, d->v[j]) - sp / 2;
}
static int job_val(const rfm_move_t *m, int j)
{
    const rfm_move_loop_t *t = &m->loop;
    const int l = lane_of(t->cur);
    if (j >= 0 && j < RFM_MOVE_LOOP_P_N)
        return CSL(m, t->cur)->v[j];
    if (j == KL_SOURCE)
        return t->lane[l][RFM_MOVE_LOOP_L_SOURCE];
    if (j == KL_LENGTH)
        return t->lane[l][RFM_MOVE_LOOP_L_LENGTH];
    if (j >= KL_LVL0 && j < KL_LVL0 + LANES)
        return t->lane[j - KL_LVL0][RFM_MOVE_LOOP_L_LEVEL];
    if (j >= KS_LEVEL && j <= KS_SEND3)
        return t->mix[j - KS_LEVEL];
    if (j == KG_CIN)
        return t->cin;
    if (j == KG_INLVL)
        return m->s.smp[RFM_MOVE_SMP_INPUT];
    if (j == KG_MON)
        return m->s.smp[RFM_MOVE_SMP_MONITOR];
    if (j == KG_STEPS)
        return t->to_on;
    return 0;
}
static int div_of(int j)
{
    switch (j) {
    case RFM_MOVE_LOOP_P_REVERSE:
    case RFM_MOVE_LOOP_P_WARP:
    case RFM_MOVE_LOOP_P_MUTE:
    case KL_SOURCE:
    case KL_LENGTH:
    case KG_CIN:
    case KG_MON:
    case KG_STEPS: return 5;
    case RFM_MOVE_LOOP_P_START:
    case RFM_MOVE_LOOP_P_LENGTH:
    case KG_INLVL:
    case RFM_MOVE_LOOP_P_PITCH: return 2;
    default: return 1;
    }
}
/* (round 2) Steps: a step a detent to 16, a beat to 64, then a bar (Shift: a step) */
static int len_step(int v, int n, int fine)
{
    for (; n; n += n > 0 ? -1 : 1) {
        const int up = n > 0, at = up ? v : v - 1;
        const int st = fine ? 1 : at < 16 ? 1 : at < 64 ? 4 : RFM_MOVE_LOOP_STEPS;
        v = up ? (v + st) / st * st : (v - 1) / st * st;
        if (!fine && st > 1 && !up && v < 1)
            v = 1;
        v = clampi(v, 1, RFM_MOVE_LOOP_MAX_STEPS);
    }
    return v;
}
static void level_set(rfm_move_t *m, int j, int v)
{
    rfm_move_loop_t *t = LP(m);
    if (j >= KL_LVL0 && j < KL_LVL0 + LANES) {
        t->lane[j - KL_LVL0][RFM_MOVE_LOOP_L_LEVEL] = (uint8_t)v;
        send_lane(m, j - KL_LVL0, RFM_MOVE_LOOP_L_LEVEL);
    } else if (j >= KS_LEVEL && j <= KS_SEND3) {
        t->mix[j - KS_LEVEL] = (uint8_t)v;
        send_mix(m);
    }
    rfmv_seq_dirty(m);
}
static void job_turn(rfm_move_t *m, int j, int n, int fine)
{
    rfm_move_loop_t *t = LP(m);
    const int s = t->cur, l = lane_of(s);
    rfm_move_loop_slot_t *d = SL(m, s);
    int v;
    if (j >= 0 && j < RFM_MOVE_LOOP_P_N) {
        v = d->v[j];
        if (j == RFM_MOVE_LOOP_P_LEVEL)
            v = rfmv_lvl_step(v, n);
        else if (j == RFM_MOVE_LOOP_P_PITCH)
            v = fine ? v + n : (v >= 0 ? (v + 50) / 100 : (v - 50) / 100) * 100 + 100 * n;
        else if (j == RFM_MOVE_LOOP_P_LENGTH)
            v = len_step(v, n, fine);
        else if (j == RFM_MOVE_LOOP_P_WARP)
            v = WARP_ORDER[clampi(warp_rank(v) + n, 0, RFM_MOVE_LOOP_W_N - 1)];
        else if (j == RFM_MOVE_LOOP_P_MSTART || j == RFM_MOVE_LOOP_P_MEND) {   /* (a column of the close-up a detent;
                                                         * Shift: a frame) */
            int64_t lo, f;
            uint32_t span;
            mk_win(m, j, &lo, &span);
            f = (int64_t)mk_frame(d, v) + (int64_t)n * (fine ? 1 : (span / 64 ? span / 64 : 1));
            if (j == RFM_MOVE_LOOP_P_MSTART)
                f = f < 0 ? 0 : f >= (int64_t)mk_frame(d, d->v[RFM_MOVE_LOOP_P_MEND]) ? (int64_t)mk_frame(d, d->v[RFM_MOVE_LOOP_P_MEND]) - 1 : f;
            else
                f = f <= (int64_t)mk_frame(d, d->v[RFM_MOVE_LOOP_P_MSTART]) ? (int64_t)mk_frame(d, d->v[RFM_MOVE_LOOP_P_MSTART]) + 1
                    : f > (int64_t)mk_frames(d) ? (int64_t)mk_frames(d) : f;
            v = mk_of(d, (uint64_t)(f < 0 ? 0 : f));
            if (j == RFM_MOVE_LOOP_P_MSTART && v >= d->v[RFM_MOVE_LOOP_P_MEND])
                v = d->v[RFM_MOVE_LOOP_P_MEND] - 1;
            if (j == RFM_MOVE_LOOP_P_MEND && v <= d->v[RFM_MOVE_LOOP_P_MSTART])
                v = d->v[RFM_MOVE_LOOP_P_MSTART] + 1;
        }
        else if (j == RFM_MOVE_LOOP_P_PAN)
            v = v + n;
        else
            v = v + n;
        v = clampi(v, p_min(j), p_max(d, j));
        if (v != d->v[j]) {
            d->v[j] = v;
            send_set(m, s, j);
            rfmv_seq_dirty(m);
        }
        return;
    }
    if (j == KG_CIN) {                                  /* (round 2) Count-in: Off, 1, 2 bars (the looper's, global) */
        v = clampi(t->cin + n, 0, RFM_MOVE_LOOP_COUNTINS - 1);
        if (v != t->cin)
            t->cin = (uint8_t)v, rfmv_seq_dirty(m);
        return;
    }
    if (j == KG_INLVL || j == KG_MON) {                 /* (round 2, the owner's: one input setting) the sampler's */
        const int k = j == KG_INLVL ? RFM_MOVE_SMP_INPUT : RFM_MOVE_SMP_MONITOR;
        v = j == KG_INLVL ? clampi(m->s.smp[k] + n, RFM_MOVE_SMP_IN_MIN, RFM_MOVE_SMP_IN_MAX) : clampi(m->s.smp[k] + n, 0, 2);
        rfm_move_smp_set(m, k, v);
        return;
    }
    if (j == KG_STEPS) {                                /* (item 9) the step keys' takeover */
        v = clampi(t->to_on + n, 0, 1);
        if (v != t->to_on)
            rfmv_loop_to_set(m, v);
        return;
    }
    if (j == KL_SOURCE || j == KL_LENGTH) {
        const int p = j == KL_SOURCE ? RFM_MOVE_LOOP_L_SOURCE : RFM_MOVE_LOOP_L_LENGTH;
        const int mx = j == KL_SOURCE ? RFM_MOVE_LOOP_SRC_N - 1 : RFM_MOVE_LOOP_LENGTHS - 1;
        v = clampi(t->lane[l][p] + n, 0, mx);
        if (v != t->lane[l][p]) {
            t->lane[l][p] = (uint8_t)v;
            send_lane(m, l, p);
            rfmv_seq_dirty(m);
        }
        return;
    }
    v = job_val(m, j);
    if ((j >= KL_LVL0 && j < KL_LVL0 + LANES) || j == KS_LEVEL)
        v = rfmv_lvl_step(v, n);
    else
        v = clampi(v + n, 0, 127);
    if (v != job_val(m, j))
        level_set(m, j, v);
}
static void knob_touch(rfm_move_t *m, int k, int on)
{
    rfm_move_loop_t *t = LP(m);
    if (!on) {
        t->kdown = (uint8_t)(t->kdown & ~(1u << k));
        if (t->kpop == k)
            t->kpop_ms = now(m);
        return;
    }
    t->kdown = (uint8_t)(t->kdown | 1u << k);
    if (knob_job(m, k) < 0)
        return;
    t->kpop = (int8_t)k, t->kpop_ms = now(m), t->msg_ms = 0, t->lvl = 0;
    touched(m);
}
static void knob_turn(rfm_move_t *m, int k, int d)
{
    rfm_move_loop_t *t = LP(m);
    const int j = knob_job(m, k), fine = (m->seq.mods & SEQ_M_SHIFT) != 0;
    int n, a;
    if (!d || j < 0)
        return;
    if (fine)
        m->seq.mods_used |= SEQ_M_SHIFT;
    t->kpop = (int8_t)k, t->kpop_ms = now(m), t->msg_ms = 0, t->lvl = 0;
    touched(m);
    if ((fine && j == RFM_MOVE_LOOP_P_PITCH) || j == RFM_MOVE_LOOP_P_MSTART || j == RFM_MOVE_LOOP_P_MEND)
        n = d;
    else {
        a = t->kacc[k];
        if ((a > 0 && d < 0) || (a < 0 && d > 0))
            a = 0;
        a += d;
        n = a / div_of(j);
        t->kacc[k] = (int8_t)(a - n * div_of(j));
    }
    if (n)
        job_turn(m, j, n, fine);
}
static int kpop_up(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    return t->kpop >= 0 && knob_job(m, t->kpop) >= 0 && ((t->kdown >> t->kpop & 1) || now(m) - t->kpop_ms < RFM_MOVE_POPUP_MS);
}
/* the volume knob: 1 a held slot's level, 2 the Loops strip's (Track 4 held) */
static int lvl_up(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    return t->lvl && (t->lvl_touch || now(m) - t->lvl_ms < RFM_MOVE_POPUP_MS);
}
static void lvl_show(rfm_move_t *m, int which, int touch)
{
    rfm_move_loop_t *t = LP(m);
    if (t->lvl != which)
        t->lvl_acc = 0;
    t->lvl = (uint8_t)which, t->lvl_ms = now(m);
    if (touch)
        t->lvl_touch = 1;
    t->kpop = -1, t->msg_ms = 0;
    touched(m);
}
int rfmv_loop_volume(rfm_move_t *m, int d)
{
    if (!rfmv_loop_cap(m) || !rfmv_loop_active(m))
        return 0;
    if (d)
        level_set(m, KS_LEVEL, rfmv_lvl_step(m->loop.mix[RFM_MOVE_KIT_MIX_LEVEL], d));
    lvl_show(m, 2, !d);
    return 1;
}
void rfmv_loop_mix_turn(rfm_move_t *m, int par, int d)
{
    const int j = KS_LEVEL + clampi(par, 0, RFM_MOVE_KIT_MIX_N - 1);
    int v = job_val(m, j);
    if (!rfmv_loop_cap(m) || !d)
        return;
    v = j == KS_LEVEL ? rfmv_lvl_step(v, d) : clampi(v + d, 0, 127);
    level_set(m, j, v);
}

/* ================================================================ the jog, Back === */
static void turn(rfm_move_t *m, int d)
{
    rfm_move_loop_t *t = LP(m);
    int pg = t->page % PG_N, n = d;
    t->msg_ms = 0, t->kpop = -1, t->lvl = 0;
    touched(m);
    if (t->br) {                                        /* (round 2) the browser: its rows */
        rfmv_kit_lbr_turn(m, d);
        return;
    }
    while (n) {
        const int st = n > 0 ? 1 : -1, nx = pg + st;
        if (nx < 0 || nx >= PG_N)
            break;
        pg = nx, n -= st;
    }
    if (pg != t->page) {
        memset(t->kacc, 0, sizeof t->kacc);
        t->pg_ms = now(m) ? now(m) : 1, t->pg_dir = (int8_t)(pg > t->page ? 1 : -1);
        rfmv_seq_dirty(m);
    }
    t->page = (uint8_t)pg;
    t->turned = 1, t->turn_ms = now(m);
}
int rfmv_loop_back_has(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    return rfmv_loop_active(m) && (t->br || t->sarm || t->pend_take || kpop_up(m) || msg_up(m) || (t->turned && now(m) - t->turn_ms < RFM_MOVE_POPUP_MS));
}
int rfmv_loop_back(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    if (!rfmv_loop_shown(m) || !rfmv_loop_back_has(m))
        return 0;
    if (t->br) {                                        /* (round 2) the browser: a folder up, the places, closed */
        if (!rfmv_kit_lbr_back(m))
            t->br = 0;
        t->msg_ms = 0;
        touched(m);
        return 1;
    }
    t->kpop = -1, t->msg_ms = 0, t->turned = 0, t->sarm = 0, t->pend_take = 0;
    touched(m);
    return 1;
}

/* (round 2, the owner's: "load on takes from the sampler or load in a sample from files") the jog's click: the kit's
 * Files for the chosen slot (Takes, My Samples, the Move Library); a sound's row clicked: LOOP_FILE into the slot (the
 * host copies it into the project's Loops/; Undo brings back what the slot had), the browser closed */
static void jog_click(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    int place;
    uint32_t id;
    char name[RFM_MOVE_KIT_NAME], nm[8];
    t->msg_ms = 0, t->kpop = -1, t->turned = 0;
    touched(m);
    if (!t->br) {
        if (rec_state(m, t->cur))
            return;                                     /* (recording there: nothing) */
        t->br = 1;
        rfmv_kit_lbr_open(m);
        return;
    }
    if (!rfmv_kit_lbr_click(m, &place, &id, name, sizeof name))
        return;
    if (rec_state(m, t->cur))
        rec_cancel(m, t->cur);
    act(m, RFM_MOVE_ACT_LOOP_FILE, t->cur, 0, 0, place, 0, id, NULL);
    t->ld_slot = (uint8_t)(t->cur + 1);
    t->und_rec = (uint8_t)(t->cur + 1), t->und_rec_was = t->slot[t->cur];
    rfmv_kit_lbr_close(m), t->br = 0;
    slot_name(t->cur, nm, sizeof nm);
    msg(m, name, nm);
}
/* ================================================================ the input === */
int rfmv_loop_input(rfm_move_t *m, const mr_event_t *ev)
{
    rfm_move_loop_t *t = LP(m);
    rfm_move_seq_t *q = &m->seq;
    const int i = ev->index;
    if (!rfmv_loop_cap(m))
        return 0;
    if ((t->copy_src >= 0 || t->scopy >= 0) && !(q->mods & SEQ_M_COPY))
        t->copy_src = -1, t->scopy = -1;                /* (Copy let go: its source too) */
    /* the releases of what the looper took, wherever it is now */
    if (ev->type == MR_EV_PAD && !ev->value && i >= 0 && i < 32 && (t->down >> i & 1)) {
        pad_up(m, i);
        return 1;
    }
    if (ev->type == MR_EV_TOUCH && !ev->value && i == 8 && t->lvl_touch)
        t->lvl_touch = 0, t->lvl_ms = now(m);
    if (ev->type == MR_EV_TOUCH && !ev->value && i >= 0 && i < 8 && (t->kdown >> i & 1)) {
        knob_touch(m, i, 0);
        return 1;
    }
    if (ev->type == MR_EV_BUTTON && !ev->value) {
        uint8_t *b = i == MR_CC_SAMPLE ? &t->sdown : i == MR_CC_UNDO ? &t->udown : i == MR_CC_LOOP ? &t->ldown
                   : i == MR_CC_MUTE ? &t->mdown
                   : i == MR_CC_UP || i == MR_CC_DOWN || i == MR_CC_LEFT || i == MR_CC_RIGHT ? &t->adown : NULL;
        if (b && *b) {
            *b = 0;
            return 1;
        }
        return 0;
    }
    if (!rfmv_loop_active(m) || m->track_held || rfmv_st_on(m) || q->smenu == RFM_MOVE_SM_GLOBAL)
        return 0;
    if ((ev->type == MR_EV_KNOB || ev->type == MR_EV_TOUCH) && i >= 0 && i < 8 && rfmv_smp_loops_tab(m))
        return 0;                                       /* (the sampler's Loops tab has the knobs) */
    switch (ev->type) {
    case MR_EV_PAD:
        if (i < 0 || i >= 32 || !ev->value || q->fill || q->smenu)
            return 0;
        pad_down(m, i);
        return 1;
    case MR_EV_PAD_PRESSURE:
        return i >= 0 && i < 32 && (t->down >> i & 1);
    case MR_EV_STEP:
        if (i < 0 || i >= 16 || !ev->value || q->smenu || (q->mods & (SEQ_M_SHIFT | SEQ_M_COPY)))
            return 0;                                   /* (Shift: the shortcuts) */
        return 1;                                       /* (the loop keys took them before this: rfmv_loop_to_input) */
    case MR_EV_KNOB:
        if (i == 8 && held_slot(m) >= 0 && ev->value && !q->smenu) {   /* a slot held + the volume knob: its level */
            const int s = held_slot(m);
            t->pend &= ~t->down;                        /* (hf_looper_5: the hold was for its level: nothing launched) */
            if (has_loop(CSL(m, s))) {                  /* (0.5 dB a detent, as every level) */
                choose(m, s, 0);
                lvl_show(m, 1, 0);
                job_turn(m, RFM_MOVE_LOOP_P_LEVEL, ev->value, 0);
            }
            return 1;
        }
        if (i < 0 || i > 7 || q->smenu)
            return 0;
        knob_turn(m, i, ev->value);
        return 1;
    case MR_EV_TOUCH:
        if (i == 8 && ev->value && held_slot(m) >= 0 && !q->smenu && has_loop(CSL(m, held_slot(m)))) {
            t->pend &= ~t->down;
            choose(m, held_slot(m), 0);
            lvl_show(m, 1, 1);
            return 1;
        }
        if (i >= 0 && i < 8 && !q->smenu) {
            knob_touch(m, i, ev->value != 0);
            return 1;
        }
        return i == 9 && rfmv_loop_shown(m);
    case MR_EV_JOG:
        if (!rfmv_loop_shown(m))
            return 0;
        turn(m, ev->value);
        return 1;
    case MR_EV_JOG_CLICK:
        if (!ev->value || !rfmv_loop_shown(m))
            return 0;
        jog_click(m);                                   /* (round 2) the browser for the chosen slot; in it, a row */
        return 1;
    case MR_EV_BUTTON:
        if (i == MR_CC_SAMPLE && !rfmv_smp_shown(m)) {
            const int h = held_slot(m), r = rec_any(m);
            if (h >= 0) {                               /* a slot held + Sample: records into it, full or not */
                t->sdown = 1;
                t->pend &= ~t->down;                    /* (hf_looper_5: nothing launched at its release) */
                rec_start(m, h);
                return 1;
            }
            if (r >= 0) {                               /* Sample: a recording ends at the bar (armed: it goes) */
                t->sdown = 1, t->sarm = 0;
                if (rec_state(m, r) == RFM_MOVE_LOOP_RS_ARMED)
                    rec_cancel(m, r), msg(m, "Cancelled", NULL);
                else if (rec_state(m, r) == RFM_MOVE_LOOP_RS_RECORDING)
                    rec_end(m, r);
                touched(m);
                return 1;
            }
            if (!rfmv_loop_shown(m))
                return 0;
            t->sdown = 1;                               /* (hf_cross_3, Move's order: Sample arms, a pad records;
                                                         * Sample again: disarmed) */
            t->sarm = (uint8_t)!t->sarm, t->msg_ms = 0, t->kpop = -1;
            touched(m);
            return 1;
        }
        if (i == MR_CC_UNDO && t->und && !(q->mods & SEQ_M_SHIFT)) {
            t->udown = 1;
            undo(m);
            return 1;
        }
        if (i == MR_CC_LOOP && !(q->mods & SEQ_M_SHIFT)) {   /* (vertical lanes: Loop + a pad is gone; Loop is dark
                                                         * and dead here, the sequencer's loop layer does not open) */
            t->ldown = 1;
            return 1;
        }
        if (i == MR_CC_MUTE && !(q->mods & SEQ_M_SHIFT)) {   /* Mute held + a loop: muted */
            t->mdown = 1;
            return 1;
        }
        if ((i == MR_CC_LEFT || i == MR_CC_RIGHT || i == MR_CC_UP || i == MR_CC_DOWN) && !(q->mods & SEQ_M_SHIFT) &&
            !q->step_held) {                            /* the arrows: the chosen slot, silent */
            const int l = lane_of(t->cur), s = scene_of(t->cur);
            t->adown = 1;
            if (i == MR_CC_LEFT || i == MR_CC_RIGHT)        /* (vertical lanes: a lane left / right) */
                choose(m, clampi(l + (i == MR_CC_RIGHT ? 1 : -1), 0, LANES - 1) * SCENES + s, 1);
            else {                                      /* (Up / Down: scenes 1-4 / 5-8 in view, the chosen slot's
                                                         * row kept) */
                t->bank = (uint8_t)(i == MR_CC_DOWN ? 1 : 0);
                choose(m, l * SCENES + t->bank * BANK + s % BANK, 1);
            }
            t->msg_ms = 0, t->kpop = -1;
            return 1;
        }
        return 0;
    default: return 0;
    }
}
static void zoom_need(rfm_move_t *m);
static void to_poll(rfm_move_t *m);
void rfmv_loop_poll(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    if ((t->copy_src >= 0 || t->scopy >= 0) && !(m->seq.mods & SEQ_M_COPY))
        t->copy_src = -1, t->scopy = -1;
    if (t->br && !rfmv_loop_active(m))
        rfmv_kit_lbr_close(m), t->br = 0;
    if (t->br)
        rfmv_kit_lbr_poll(m);
    zoom_need(m);
    to_poll(m);
}

/* ================================================================ the answers === */
static void to_say(rfm_move_t *m, int l, const char *what);
static void to_ic(rfm_move_t *m, int l, int ic_, int kept);
static void to_flash(rfm_move_t *m, int l, int kind);
static void to_dub_ans(rfm_move_t *m, int slot, int ok);
static void peaks_put(rfm_move_loop_slot_t *d, int n, const uint8_t *pk)
{
    d->npk = (uint8_t)(pk && n > 0 ? (n > RFM_MOVE_LOOP_PEAKS ? RFM_MOVE_LOOP_PEAKS : n) : 0);
    if (d->npk)
        memcpy(d->pk, pk, d->npk);
}
int rfm_move_loop_recorded(rfm_move_t *m, int slot, int status, const char *path, uint32_t frames, uint32_t rate, int bars,
                           int bpm10, int n, const uint8_t *peaks)
{
    rfm_move_loop_t *t = LP(m);
    char nm[8];
    int was_dub;
    if (!rfmv_loop_cap(m) || slot < 0 || slot >= NSLOT)
        return 0;
    was_dub = (int)(t->dubq >> slot & 1);
    t->rs[slot] = 0;
    slot_name(slot, nm, sizeof nm);
    t->tlong[slot] = 0;
    if ((status == RFM_MOVE_LOOP_OK || status == RFM_MOVE_LOOP_CUT) && path && path[0] && bars > 0) {
        rfm_move_loop_slot_t *d = &t->slot[slot];
        int p;
        if (t->und_rec == slot + 1) {
            t->und = 1, t->und_n = 1, t->und_s[0] = (uint8_t)slot, t->und_slot[0] = t->und_rec_was;
            snprintf(t->und_what, sizeof t->und_what, "Loop %s", nm);
        }
        lane_keep(m, slot, d, 0);                       /* (the lane's own Undo: what the slot had) */
        int32_t keep[RFM_MOVE_LOOP_P_N];
        const int dub = (t->dubq >> slot & 1) && has_loop(d);   /* (item 9: an overdub's file: its settings kept) */
        memcpy(keep, d->v, sizeof keep);
        t->dubq &= ~(1u << slot);
        memset(d, 0, sizeof *d);
        snprintf(d->path, sizeof d->path, "%s", path);
        d->st = RFM_MOVE_LOOP_OK, d->bars = (uint8_t)clampi(bars, 1, RFM_MOVE_LOOP_MAX_BARS);
        d->bpm10 = (uint16_t)clampi(bpm10, 0, 65535), d->frames = frames, d->rate = rate;
        defaults(d->v, d->bars);
        if (t->ld_slot == slot + 1)
            d->v[RFM_MOVE_LOOP_P_WARP] = RFM_MOVE_LOOP_W_BEATS;   /* (hf_looper_11: loaded audio, a take or a file,
                                                         * keeps its pitch: Warp Beats) */
        if (dub)
            memcpy(d->v, keep, sizeof keep);
        peaks_put(d, n, peaks);
        for (p = 0; p < RFM_MOVE_LOOP_P_N; p++)
            send_set(m, slot, p);
        if (t->ask[lane_of(slot)] >= 0)
            t->ask[lane_of(slot)] = -1;
        rfmv_seq_dirty(m);
        if (t->ld_slot == slot + 1)
            msg(m, "Loaded", nm);
        if (status == RFM_MOVE_LOOP_CUT) {              /* (hf_steplooper_15) kept, cut at the looper's limit: not
                                                         * playing; "Too Long" on the screen and the lane's keys */
            t->tlong[slot] = 1;
            msg(m, "Too Long", nm);
            to_say(m, lane_of(slot), "Too Long"), to_ic(m, lane_of(slot), TI_LONG, 0), to_flash(m, lane_of(slot), TF_LONG);
        }
    } else if (!(was_dub && (!has_loop(&t->slot[slot]) || status == RFM_MOVE_LOOP_NOTHING)))   /* (an overdub with
                                                         * nothing on it, or whose loop was cleared: nothing to say) */
        msg(m, status == RFM_MOVE_LOOP_TOO_LONG ? "Too Long" : status == RFM_MOVE_LOOP_NOTHING ? "Nothing"
               : t->ld_slot == slot + 1 ? "Not Loaded" : "Not Saved", nm);
    if (status == RFM_MOVE_LOOP_TOO_LONG) {             /* (hf_steplooper_15: a recording or Dub past the limit) */
        if (has_loop(&t->slot[slot]))
            t->tlong[slot] = 1;
        to_say(m, lane_of(slot), "Too Long"), to_ic(m, lane_of(slot), TI_LONG, 0), to_flash(m, lane_of(slot), TF_LONG);
    }
    t->dubq &= ~(1u << slot);
    {                                                   /* (item 9: an overdub refused or done: off) */
        int l;
        for (l = 0; l < LANES; l++)
            if (t->to_dub[l] == slot + 1 && status != RFM_MOVE_LOOP_OK)
                t->to_dub[l] = 0;
    }
    if (t->ld_slot == slot + 1)
        t->ld_slot = 0;
    if (t->und_rec == slot + 1)
        t->und_rec = 0;
    if (was_dub)
        to_dub_ans(m, slot, status == RFM_MOVE_LOOP_OK);
    touched(m);
    return rfmv_loop_shown(m) || rfmv_smp_shown(m);
}
int rfm_move_loop_loaded(rfm_move_t *m, int slot, int status, uint32_t frames, uint32_t rate, int bars, int bpm10, int n,
                         const uint8_t *peaks)
{
    rfm_move_loop_slot_t *d;
    if (!rfmv_loop_cap(m) || slot < 0 || slot >= NSLOT)
        return 0;
    d = SL(m, slot);
    if (!has_loop(d))
        return 0;                                       /* (emptied since) */
    d->st = (uint8_t)(status == RFM_MOVE_LOOP_OK ? RFM_MOVE_LOOP_OK : status == RFM_MOVE_LOOP_MISSING ? RFM_MOVE_LOOP_MISSING
                                                                                                    : RFM_MOVE_LOOP_FAILED);
    if (status == RFM_MOVE_LOOP_OK) {
        d->frames = frames, d->rate = rate;
        if (bars > 0)
            d->bars = (uint8_t)clampi(bars, 1, RFM_MOVE_LOOP_MAX_BARS);
        if (bpm10 > 0)
            d->bpm10 = (uint16_t)bpm10;
        peaks_put(d, n, peaks);
    }
    return rfmv_loop_shown(m) && m->loop.cur == slot;
}
const char *rfm_move_loop_path(const rfm_move_t *m, int slot) { return slot >= 0 && slot < NSLOT ? m->loop.slot[slot].path : NULL; }
int rfm_move_loop_value(const rfm_move_t *m, int slot, int p)
{
    return slot >= 0 && slot < NSLOT && p >= 0 && p < RFM_MOVE_LOOP_P_N ? m->loop.slot[slot].v[p] : -1;
}
int rfm_move_loop_lane(const rfm_move_t *m, int lane, int p)
{
    return lane >= 0 && lane < LANES && p >= 0 && p < RFM_MOVE_LOOP_L_N ? m->loop.lane[lane][p] : -1;
}
int rfm_move_loop_mix(const rfm_move_t *m, int which) { return which >= 0 && which < RFM_MOVE_KIT_MIX_N ? m->loop.mix[which] : -1; }
int rfm_move_loop_refs(const rfm_move_t *m, const char **out, int cap)
{
    const rfm_move_loop_t *t = &m->loop;
    int n = 0, s, i, j;
    const char *c[NSLOT + 3 * LANES];
    int nc = 0;
    for (s = 0; s < NSLOT; s++)
        c[nc++] = t->slot[s].path;
    if (t->und)
        for (i = 0; i < t->und_n; i++)
            c[nc++] = t->und_slot[i].path;
    if (t->und_rec)
        c[nc++] = t->und_rec_was.path;
    for (i = 0; i < LANES; i++)
        if (t->to_us[i])
            c[nc++] = t->to_uw[i].path;
    for (i = 0; i < nc && n < cap; i++) {
        int seen = 0;
        if (!c[i][0])
            continue;
        for (j = 0; j < n && !seen; j++)
            seen = !strcmp(out[j], c[i]);
        if (!seen)
            out[n++] = c[i];
    }
    return n;
}

/* (round 2) the markers' close-up: its peaks asked when the window moved a sixteenth (or its zoom changed) */
static int mk_pop(const rfm_move_t *m)
{
    const int j = m->loop.kpop >= 0 ? knob_job(m, m->loop.kpop) : -1;
    return kpop_up(m) && (j == RFM_MOVE_LOOP_P_MSTART || j == RFM_MOVE_LOOP_P_MEND) ? j : -1;
}
static void zoom_need(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    const int j = mk_pop(m);
    const rfm_move_loop_slot_t *d = CSL(m, t->cur);
    int64_t lo, a, b;
    uint32_t span;
    if (j < 0 || !d->frames)
        return;
    mk_win(m, j, &lo, &span);
    a = lo < 0 ? 0 : lo, b = lo + span > d->frames ? d->frames : lo + span;
    if (b <= a)
        return;
    if (t->za_slot == t->cur + 1 && (a > t->za_from ? a - t->za_from : t->za_from - a) < span / 16 &&
        ((b - a) > t->za_count ? (b - a) - t->za_count : t->za_count - (b - a)) < span / 16)
        return;
    t->za_slot = (uint8_t)(t->cur + 1), t->za_from = (uint32_t)a, t->za_count = (uint32_t)(b - a);
    {
        rfm_move_act_t x;
        memset(&x, 0, sizeof x);
        x.frame = m->seq.frame, x.kind = RFM_MOVE_ACT_LOOP_PEAKS, x.index = t->cur, x.value = RFM_MOVE_LOOP_PEAKS;
        x.from = t->za_from, x.count = t->za_count;
        if (m->fn)
            m->fn(m->ctx, &x);
    }
}
int rfm_move_loop_peaks(rfm_move_t *m, int slot, uint32_t from, uint32_t count, int n, const uint8_t *peaks)
{
    rfm_move_loop_t *t = LP(m);
    if (!rfmv_loop_cap(m) || slot < 0 || slot >= NSLOT || !count || n <= 0 || !peaks)
        return 0;
    t->zslot = (uint8_t)(slot + 1), t->zfrom = from, t->zcount = count;
    t->zn = (uint8_t)(n > RFM_MOVE_LOOP_PEAKS ? RFM_MOVE_LOOP_PEAKS : n);
    memcpy(t->zpk, peaks, t->zn);
    return mk_pop(m) >= 0 && slot == t->cur && rfmv_loop_shown(m);
}
/* (round 2, the owner's: "the countin should delay the playback when you press play") a recording armed while
 * stopped, Count-in on: its bars */
int rfm_move_loop_count_in(const rfm_move_t *m)
{
    int s;
    if (!m->loop.cin || running(m))
        return 0;
    if (rfmv_smp_cap(m) && m->smp.st.state == RFM_MOVE_SMP_ST_ARMED && m->s.smp[RFM_MOVE_SMP_MODE] == RFM_MOVE_SMP_M_BARS)
        return m->loop.cin;                             /* (hf_sampler_2: the sampler's Bars arm, the same Count-in) */
    if (!rfmv_loop_cap(m))
        return 0;
    for (s = 0; s < NSLOT; s++)
        if (rec_state(m, s) == RFM_MOVE_LOOP_RS_ARMED)
            return m->loop.cin;
    return 0;
}
static int cin_beat(const rfm_move_t *m)                /* the count-in: its beats gone (-1 none) */
{
    const rfm_move_seq_t *q = &m->seq;
    if (q->start_pending != 3 || q->count_in <= 0)
        return -1;
    return (int)((q->count_in - 1) / 96);               /* (the beats still to go) */
}
/* ================================================================ the lights === */
static int blink(const rfm_move_t *m, uint32_t per) { return now(m) % per < per / 2; }
/* (vertical lanes, as session view's clips) a loop dim in its lane's colour; playing green, lined up blinking green,
 * stopping blinking in its lane's colour; armed blinking red, recording red; muted grey */
static rgb_t slot_rgb(const rfm_move_t *m, int s)
{
    const rfm_move_loop_slot_t *d = CSL(m, s);
    const int l = lane_of(s), rs = rec_state(m, s);
    const rgb_t lc = lane_rgb(l);
    if (rs == RFM_MOVE_LOOP_RS_ARMED)
        return blink(m, 500) ? RFMV_RED : sc(RFMV_RED, 40);
    if (rs)
        return RFMV_RED;
    if (!has_loop(d))
        return RFMV_OFF;
    if (lane_play(m, l) == scene_of(s)) {
        const int nx = lane_next(m, l);
        if (nx >= 0 && nx != scene_of(s))
            return blink(m, 400) ? sc(lc, 205) : sc(lc, 40);   /* (about to stop) */
        return d->v[RFM_MOVE_LOOP_P_MUTE] ? sc(RFMV_WHITE, 110) : LGREEN;
    }
    if (lane_next(m, l) == scene_of(s))
        return blink(m, 400) ? LGREEN : sc(LGREEN, 160);   /* (lined up) */
    return d->v[RFM_MOVE_LOOP_P_MUTE] ? sc(RFMV_WHITE, 40) : sc(lc, 90);
}
/* a scene's row: whether some lane has a loop there, every such lane plays it, some lane waits for it */
static void scene_state(const rfm_move_t *m, int sc_, int *clips, int *all, int *wait)
{
    int l;
    *clips = 0, *all = 1, *wait = 0;
    for (l = 0; l < LANES; l++) {
        const int has = has_loop(CSL(m, l * SCENES + sc_));
        *clips |= has;
        if (has && lane_play(m, l) != sc_)
            *all = 0;
        if (lane_next(m, l) == sc_ && lane_play(m, l) != sc_)
            *wait = 1;
    }
    *all = *all && *clips;
}
void rfmv_loop_leds(const rfm_move_t *m, rgb_t c[L_WHITE0], uint8_t wv[13])
{
    const rfm_move_loop_t *t = &m->loop;
    const rfm_move_seq_t *q = &m->seq;
    int i, s, r;
    if (!rfmv_loop_active(m))
        return;
    for (i = 0; i < 32; i++)
        c[L_PAD0 + i] = RFMV_OFF;                       /* (columns 5-7: dark and dead) */
    for (s = 0; s < NSLOT; s++) {
        rgb_t v = slot_rgb(m, s);
        const int busy = rec_state(m, s) || lane_play(m, lane_of(s)) == scene_of(s) || lane_next(m, lane_of(s)) == scene_of(s);
        if (pad_of(s) < 0)
            continue;                                   /* (the other scenes' bank) */
        if (s == t->cur && !busy && t->copy_src < 0)
            v = RFMV_WHITE;                             /* (the chosen slot; playing or waiting: its state shows) */
        if (s == t->copy_src)
            v = blink(m, 400) ? sc(RFMV_WHITE, 160) : sc(RFMV_WHITE, 40);
        if (t->pend_take)                               /* (hf_looper_11) a take waits for its slot: all blinking */
            v = blink(m, 400) ? sc(RFMV_WHITE, 200) : v;
        if (t->sarm && !rec_state(m, s) && !blink(m, 600))
            v = sc(RFMV_RED, has_loop(CSL(m, s)) ? 90 : 40);   /* (hf_cross_3: Sample armed: every slot pulses red) */
        if (t->down >> pad_of(s) & 1)
            v = RFMV_WHITE;
        c[L_PAD0 + pad_of(s)] = v;
    }
    for (r = 0; r < BANK; r++) {                        /* (column 8: the scenes, session view's green) */
        const int sc_ = t->bank * BANK + r, p = (3 - r) * 8 + SCOL;
        int clips, all, wait;
        rgb_t v;
        scene_state(m, sc_, &clips, &all, &wait);
        v = wait ? (blink(m, 400) ? LGREEN : sc(LGREEN, 160)) : all ? LGREEN : clips ? sc(LGREEN, 77) : sc(LGREEN, 20);
        if (t->scopy == sc_)
            v = blink(m, 400) ? sc(RFMV_WHITE, 160) : sc(RFMV_WHITE, 40);
        if (t->down >> p & 1)
            v = RFMV_WHITE;
        c[L_PAD0 + p] = v;
    }
    if (!(q->mods & (SEQ_M_SHIFT | SEQ_M_COPY)))        /* (the loop keys: rfmv_loop_to_leds; round 2: the count-in, a
                                                         * step a beat to go, red) */
        for (i = 0; i < 16; i++)
            c[L_STEP0 + i] = cin_beat(m) >= 0 && i < 8 && i <= cin_beat(m) ? (i == cin_beat(m) ? RFMV_RED : sc(RFMV_RED, 50))
                                                                            : RFMV_OFF;
    for (i = 0; i < 8; i++) {                           /* (hf_cross_5, hf_looper_8: a lane's own knob in the lane's
                                                         * colour: the Record page's Source, Length; the lanes' levels) */
        const int j = knob_job(m, i);
        const int ln = j == KL_SOURCE || j == KL_LENGTH ? lane_of(t->cur) : j >= KL_LVL0 && j < KL_LVL0 + LANES ? j - KL_LVL0 : -1;
        c[L_RING0 + i] = j < 0 ? RFMV_OFF : (t->kdown >> i & 1) || t->kpop == i ? RFMV_WHITE : sc(ln >= 0 ? lane_rgb(ln) : LOOPC, 150);
    }
    wv[W_COPY] = wv[W_COPY] > 60 ? wv[W_COPY] : 60;
    wv[W_DELETE] = wv[W_DELETE] > 60 ? wv[W_DELETE] : 60;
    wv[W_UNDO] = t->und ? 100 : wv[W_UNDO];
    wv[W_LOOP] = 0;                                     /* (vertical lanes: Loop has no job here: dark, dead) */
    wv[W_MUTE] = t->mdown ? 127 : 60;
    wv[W_LEFT] = wv[W_RIGHT] = 60;
    wv[W_UP] = t->bank ? 60 : 20, wv[W_DOWN] = t->bank ? 20 : 60;   /* (the other bank's way lit) */
}
void rfmv_loop_leds_w(const rfm_move_t *m, uint8_t w[RFM_MOVE_NLEDS][3])
{
    rgb_t c;
    if (!rfmv_loop_active(m))
        return;
    if (!m->track_held)
        w[L_TRACK0 + 3][0] = LOOPC.r, w[L_TRACK0 + 3][1] = LOOPC.g, w[L_TRACK0 + 3][2] = LOOPC.b;
    /* (vertical lanes: the steps' icons dark, as session view's) */
    if (m->smp.open)
        return;
    {
        const int r = rec_any(m);
        if ((r >= 0 && rec_state(m, r) == RFM_MOVE_LOOP_RS_ARMED) || (r < 0 && m->loop.sarm))
            c = blink(m, 500) ? RFMV_RED : sc(RFMV_RED, 30);
        else if (r >= 0)
            c = RFMV_RED;
        else if (rfmv_smp_cap(m) && m->smp.st.state != RFM_MOVE_SMP_ST_IDLE)
            return;
        else
            c = sc(RFMV_WHITE, 60);
    }
    w[L_SAMPLE][0] = c.r, w[L_SAMPLE][1] = c.g, w[L_SAMPLE][2] = c.b;
    if (m->loop.kpop >= 0 && knob_job(m, m->loop.kpop) == KL_SOURCE && kpop_up(m)) {   /* (the Source popup: the
                                                         * Track it records lit bright, board H) */
        const int src = m->loop.lane[lane_of(m->loop.cur)][RFM_MOVE_LOOP_L_SOURCE];
        const int tr = src == RFM_MOVE_LOOP_SRC_PLAYED ? m->fw.active : src >= RFM_MOVE_LOOP_SRC_TRACK1 && src <= RFM_MOVE_LOOP_SRC_TRACK3
                                                                    ? src - RFM_MOVE_LOOP_SRC_TRACK1 : -1;
        if (tr >= 0 && tr < 3) {
            int j;
            for (j = 0; j < 3; j++)                     /* (its own colour at full) */
                if (w[L_TRACK0 + tr][j] < 255 && w[L_TRACK0 + tr][j])
                    w[L_TRACK0 + tr][j] = (uint8_t)(w[L_TRACK0 + tr][j] * 4 > 255 ? 255 : w[L_TRACK0 + tr][j] * 4);
        }
    }
}

/* ================================================================ the screens === */
static int pg_off(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    const uint32_t el = now(m) - t->pg_ms;
    float x;
    if (!t->pg_ms || el >= PG_SLIDE_MS)
        return 0;
    x = 1.0f - (float)el / PG_SLIDE_MS;
    return (int)(t->pg_dir * PG_CELL * x * x * x + (t->pg_dir > 0 ? 0.5f : -0.5f));
}
static void page_switch(const rfm_move_t *m, mr_canvas_t *cv)
{
    const int pg = m->loop.page % PG_N, off = pg_off(m), y = 7;
    int i;
    for (i = 0; i < PG_N; i++) {
        const int x = 64 - PG_CELL / 2 + (i - pg) * PG_CELL + off;
        if (x <= -PG_CELL || x >= 128)
            continue;
        if (i == pg)
            v2_R(cv, x, y, PG_CELL, PG_CELL, 1);
        ic2(cv, *PG_ICON[i], x + 3, y + 3, i != pg);
    }
    v2_TC(cv, 64, y + PG_CELL + 6, PG_NAME[pg], 2, 1);
}
/* the slot's place: the 8 x 4 grid in small (3 x 2 cells, a px apart), the chosen cell solid, a loop a dot */
static void locator(const rfm_move_t *m, mr_canvas_t *cv, int x0, int y0, int cs)
{
    int s;
    for (s = 0; s < NSLOT; s++) {                       /* (vertical lanes: a lane a column of 8, cells 6 x 1, 2 px apart;
                                                         * the chosen solid, a loop its middle) */
        const int x = x0 + lane_of(s) * 8, y = y0 + scene_of(s) * 2;
        if (s == cs)
            v2_R(cv, x, y, 6, 1, 1);
        else if (has_loop(CSL(m, s)))
            v2_R(cv, x + 2, y, 2, 1, 1);
    }
}
static void bars_row(mr_canvas_t *cv, int x0, int w, int y, int h, int n, int k)
{
    int i;
    if (n < 1)
        return;
    if (n > 16)
        n = 16;
    for (i = 0; i < n; i++) {
        const int a = x0 + i * w / n, e = x0 + (i + 1) * w / n - 2;
        if (i < k)
            v2_R(cv, a, y, e - a, h, 1);
        else
            v2_O(cv, a, y, e - a, h, 1);
    }
}
/* a loop's wave about y0 (h each way) over x0..x0+w, a column every 2 px; dim_from: past it dotted (-1 none) */
static void wave(mr_canvas_t *cv, const rfm_move_loop_slot_t *d, int x0, int w, int y0, int h, int dim_from)
{
    int x;
    if (!d->npk) {
        v2_R(cv, x0, y0, w, 1, 1);
        return;
    }
    for (x = 0; x < w; x += 2) {
        const int i = x * d->npk / (w > 0 ? w : 1);
        int a = 1 + d->pk[i < d->npk ? i : d->npk - 1] * (h - 1) / 255;
        if (dim_from >= 0 && x0 + x >= dim_from) {
            int yy;
            for (yy = y0 - a; yy < y0 + a; yy += 2)
                v2_px(cv, x0 + x, yy, 1);
        } else
            v2_R(cv, x0 + x, y0 - a, 1, a * 2, 1);
    }
}
static int bars_of_len(const rfm_move_loop_slot_t *d)
{
    const int st = d->v[RFM_MOVE_LOOP_P_LENGTH];
    return st >= RFM_MOVE_LOOP_STEPS ? (st + RFM_MOVE_LOOP_STEPS - 1) / RFM_MOVE_LOOP_STEPS : 1;
}
/* ---- (2026-11-28, vertical lanes, the design's A1 / A3: AbletonMove/looper-design-r2, make_looper_vertical.py,
 * drawn pixel for pixel as it) the Loops page: a lane a column (its scene on top at 2x, its loop a box filling down as it
 * plays, its bars as ticks), the scene column at the right (the scenes in view, the one every lane plays underlined,
 * the one lined up in a dashed box, the other bank's way as ^ / v). Batch 2's lane marks (hf_looper_12) gave way to it:
 * a column is its lane by its place, the scene is the number on top */
static void ctext(mr_canvas_t *cv, int cx, int y, const char *t, int k) { v2_T(cv, cx - v2_tw(t, k) / 2, y, t, k, 1); }
static void dashrect(mr_canvas_t *cv, int x, int y, int w, int h)   /* (the mock's: an edge pixel off where (i + j) / 2
                                                         * is odd) */
{
    int i, j;
    for (i = 0; i < w; i++)
        for (j = 0; j < h; j++)
            if ((i == 0 || i == w - 1 || j == 0 || j == h - 1) && !(((i + j) / 2) % 2))
                v2_px(cv, x + i, y + j, 1);
}
static void lane_col(const rfm_move_t *m, mr_canvas_t *cv, int l, int x, int w)
{
    const rfm_move_loop_t *t = &m->loop;
    const int top = 18, h = 64 - top - 1, pl = lane_play(m, l), nx = lane_next(m, l);
    int any = 0, s, k;
    char lab[4];
    for (s = l * SCENES; s < (l + 1) * SCENES; s++)
        any |= has_loop(CSL(m, s));
    if (nx >= 0 && nx != pl) {                          /* waiting: the scene it goes to (a stop: "-"), dashed, the
                                                         * beats gone filled */
        const int b = running(m) && t->st_ok ? t->st.beat : -1;
        snprintf(lab, sizeof lab, nx == STOP ? "-" : "%d", nx + 1);
        ctext(cv, x + w / 2, 2, lab, 2);
        dashrect(cv, x, top, w, h);
        for (k = 1; k < 4; k++) {
            if (k <= b + 1)
                v2_R(cv, x + 4, top + 4 + (k - 1) * 6, w - 8, 3, 1);
            else
                v2_O(cv, x + 4, top + 4 + (k - 1) * 6, w - 8, 3, 1);
        }
        return;
    }
    if (pl < 0 && (!any || !t->to_last[l])) {           /* nothing playing (no last loop): "-", a dotted line */
        ctext(cv, x + w / 2, 2, "-", 2);
        for (k = 0; k < h; k += 3)
            v2_px(cv, x + w / 2, top + k, 1);
        return;
    }
    {
        const int sc_ = pl >= 0 ? pl : t->to_last[l] - 1;
        const rfm_move_loop_slot_t *d = CSL(m, l * SCENES + sc_);
        const int nb = clampi(bars_of_len(d), 1, 16);
        snprintf(lab, sizeof lab, "%d", sc_ + 1);
        ctext(cv, x + w / 2, 2, lab, 2);
        v2_O(cv, x, top, w, h, 1);
        for (k = 1; k < nb; k++)
            v2_R(cv, x, top + h * k / nb, 4, 1, 1), v2_R(cv, x + w - 4, top + h * k / nb, 4, 1, 1);
        if (pl >= 0) {                                  /* playing: filled down to its place */
            const int f = t->st_ok ? (int)((long)(h - 4) * t->st.lane[l].pos / 65536) : 0;
            v2_R(cv, x + 2, top + 2, w - 4, f > 1 ? f : 1, 1);
        } else
            for (k = 0; k < w - 4; k += 2)
                v2_px(cv, x + 2 + k, top + 2, 1);       /* (stopped: its last loop, a dotted line) */
    }
}
static void scene_col(const rfm_move_t *m, mr_canvas_t *cv, int x)
{
    const int bank = m->loop.bank;
    int r, y;
    for (y = 0; y < 64; y += 2)
        v2_px(cv, x - 3, y, 1);
    for (r = 0; r < BANK; r++) {
        const int sc_ = bank * BANK + r;
        int clips, all, wait;
        char n[4];
        y = 2 + r * 15;
        snprintf(n, sizeof n, "%d", sc_ + 1);
        ctext(cv, x + 9, y + 3, n, 1);
        scene_state(m, sc_, &clips, &all, &wait);
        if (all)
            v2_R(cv, x + 5, y + 12, 9, 1, 1);
        if (wait)
            dashrect(cv, x + 2, y, 15, 13);
    }
    v2_T(cv, x + 19, 2, bank ? "^" : " ", 1, 1);
    v2_T(cv, x + 19, 55, bank ? " " : "v", 1, 1);
}
static void lanes_page(const rfm_move_t *m, mr_canvas_t *cv)
{
    int l;
    for (l = 0; l < LANES; l++)
        lane_col(m, cv, l, 2 + l * 24, 19);
    scene_col(m, cv, 100);
}
/* where the chosen loop plays now (0..1 of its recording; -1 not playing) */
static double play_frac(const rfm_move_t *m, int s)
{
    const rfm_move_loop_slot_t *d = CSL(m, s);
    const int l = lane_of(s), tot = loop_steps(d);
    double f;
    if (!m->loop.st_ok || lane_play(m, l) != scene_of(s) || !running(m))
        return -1;
    (void)tot;
    f = m->loop.st.lane[l].pos / 65536.0;               /* (round 2: its place in the markers' region) */
    if (d->v[RFM_MOVE_LOOP_P_REVERSE])
        f = 1.0 - f;
    return ((double)d->v[RFM_MOVE_LOOP_P_MSTART] + f * (d->v[RFM_MOVE_LOOP_P_MEND] - d->v[RFM_MOVE_LOOP_P_MSTART])) /
           RFM_MOVE_LOOP_MK_ONE;
}
static void loop_page(const rfm_move_t *m, mr_canvas_t *cv)
{
    const int s = m->loop.cur;
    const rfm_move_loop_slot_t *d = CSL(m, s);
    const double f = play_frac(m, s);
    const int ph = f >= 0 ? (int)(f * 128) : -1, n = clampi(d->bars, 1, 16);
    wave(cv, d, 0, 128, 31, 13, ph);
    if (ph >= 0) {
        v2_R(cv, ph, 16, 1, 31, 1);
        bars_row(cv, 0, 130, 53, 9, n, (int)(f * n));
        {
            const int k = (int)(f * n), a = k * 130 / n + 2, e = (k + 1) * 130 / n - 4;
            v2_R(cv, a, 55, (int)((e - a) * (f * n - k)), 5, 1);
        }
    } else
        bars_row(cv, 0, 130, 53, 9, n, 0);
    {                                                   /* (round 2) the markers: a line each, outside dithered off */
        const int a = (int)((int64_t)d->v[RFM_MOVE_LOOP_P_MSTART] * 128 / RFM_MOVE_LOOP_MK_ONE);
        const int b = (int)((int64_t)d->v[RFM_MOVE_LOOP_P_MEND] * 128 / RFM_MOVE_LOOP_MK_ONE);
        int x, y;
        for (x = 0; x < 128; x++)
            if (x < a || x >= b)
                for (y = 16; y < 47; y++)
                    if ((x + y) & 1)
                        v2_px(cv, x, y, 0);
        v2_R(cv, a < 127 ? a : 127, 14, 1, 35, 1), v2_R(cv, b > 0 ? b - 1 : 0, 14, 1, 35, 1);
    }
    if (d->st == RFM_MOVE_LOOP_MISSING || d->st == RFM_MOVE_LOOP_FAILED)
        v2_TC(cv, 48, 2, d->st == RFM_MOVE_LOOP_MISSING ? "Missing" : "Failed", 1, 1);
    else if (d->st == RFM_MOVE_LOOP_LOADING)
        v2_TC(cv, 48, 2, "Loading", 1, 1);
    locator(m, cv, 96, 0, s);
}
static void empty_page(const rfm_move_t *m, mr_canvas_t *cv)   /* (round 2) an empty slot's Loop / Loop Mix page */
{
    v2_dotH(cv, 0, 31, 128);
    v2_TC(cv, 48, 2, m->loop.ld_slot == m->loop.cur + 1 ? "Loading" : "Empty", 1, 1);
    locator(m, cv, 96, 0, m->loop.cur);
}
/* a lane's Source as a row shows it: Played as the Track it means now ("Track 2"); long 1: the popup's ("Played 2") */
static void src_text_l(const rfm_move_t *m, int src, char *o, int cap, int lng)
{
    if (src == RFM_MOVE_LOOP_SRC_PLAYED)
        snprintf(o, (size_t)cap, lng ? "Played %d" : "Track %d", m->fw.active % 3 + 1);
    else if (src == RFM_MOVE_LOOP_SRC_PADS) {           /* (hf_looper_6: what it means now) */
        if (m->loop.pads_kit)
            snprintf(o, (size_t)cap, "Pads K");
        else
            snprintf(o, (size_t)cap, "Pads %d", m->fw.active % 3 + 1);
    } else
        snprintf(o, (size_t)cap, "%s", SRC_NAME[clampi(src, 0, RFM_MOVE_LOOP_SRC_N - 1)]);
}
static void src_text(const rfm_move_t *m, int src, char *o, int cap) { src_text_l(m, src, o, cap, 0); }
static void len_text(int li, char *o, int cap)
{
    const int b = LEN_BARS[li % RFM_MOVE_LOOP_LENGTHS];
    if (!b)
        snprintf(o, (size_t)cap, "Open");
    else
        snprintf(o, (size_t)cap, "%d Bar%s", b, b > 1 ? "s" : "");
}
static void val_text(const rfm_move_t *m, int j, int v, char *o, int cap);
/* (round 2) the lane's Source, Length, the Count-in; under them the input's Monitor and In Level (the sampler's) */
static void record_page(const rfm_move_t *m, mr_canvas_t *cv)
{
    const int l = lane_of(m->loop.cur);
    char v[24], a[12], b[12];
    src_text(m, m->loop.lane[l][RFM_MOVE_LOOP_L_SOURCE], v, sizeof v);
    rowi(cv, 1, I_SRC, v, 0);
    len_text(m->loop.lane[l][RFM_MOVE_LOOP_L_LENGTH], v, sizeof v);
    rowi(cv, 17, I_LEN, v, 0);
    val_text(m, KG_CIN, m->loop.cin, v, sizeof v);
    rowi(cv, 33, I_CIN, v, 0);
    if (rfmv_smp_cap(m)) {
        val_text(m, KG_MON, m->s.smp[RFM_MOVE_SMP_MONITOR], a, sizeof a);
        val_text(m, KG_INLVL, m->s.smp[RFM_MOVE_SMP_INPUT], b, sizeof b);
        ic(cv, I_IN, 3, 52, 1);
        snprintf(v, sizeof v, "Mon %s  %s", a, b);
        v2_T(cv, 20, 54, v, 1, 1);
    }
    if (m->loop.to_on)
        v2_T(cv, 110, 54, "STP", 1, 1);                 /* (the step keys' takeover on) */
    {                                                   /* (hf_looper_8) its lane, large, on a bar top right (its colour:
                                                         * knobs 1 and 2, the lane's) */
        char n[4];
        snprintf(n, sizeof n, "%d", l + 1);
        v2_R(cv, 106, 0, 22, 17, 1);
        v2_TC(cv, 117, 1, n, 2, 0);
    }
}
static void fader(mr_canvas_t *cv, int x, int level, int pan, int hollow)
{
    const int h = (int)(rfmv_db_frac(rfmv_lvl_db10(level)) * 46 + 0.5);
    v2_O(cv, x, 4, 12, 50, 1);
    if (!hollow)
        v2_R(cv, x + 2, 52 - h, 8, h, 1);
    else if (h > 0)
        v2_O(cv, x + 2, 52 - h, 8, h, 1);
    v2_R(cv, x - 1, 60, 14, 1, 1);
    v2_R(cv, x - 1 + (pan * 12 + 63) / 127, 57, 2, 5, 1);
}
static void sends(mr_canvas_t *cv, int x, const int *v)
{
    int i;
    for (i = 0; i < 3; i++) {
        v2_O(cv, x, 8 + i * 16, 22, 7, 1);
        v2_R(cv, x + 2, 10 + i * 16, v[i] * 18 / 127, 3, 1);
    }
}
static void loopmix_page(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_slot_t *d = CSL(m, m->loop.cur);
    const int sv[3] = { d->v[RFM_MOVE_LOOP_P_SEND1], d->v[RFM_MOVE_LOOP_P_SEND2], d->v[RFM_MOVE_LOOP_P_SEND3] };
    wave(cv, d, 0, 82, 32, 13, -1);
    fader(cv, 88, d->v[RFM_MOVE_LOOP_P_LEVEL], d->v[RFM_MOVE_LOOP_P_PAN], d->v[RFM_MOVE_LOOP_P_MUTE] != 0);
    sends(cv, 105, sv);
}
static void loopermix_page(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_t *t = &m->loop;
    const int sv[3] = { t->mix[2], t->mix[3], t->mix[4] };
    int i;
    for (i = 0; i < LANES; i++) {
        const int x = 4 + i * 18, h = (int)(rfmv_db_frac(rfmv_lvl_db10(t->lane[i][RFM_MOVE_LOOP_L_LEVEL])) * 40 + 0.5);
        v2_R(cv, x, 56, 12, 1, 1);
        v2_R(cv, x + 3, 56 - h, 6, h, 1);
        if (lane_play(m, i) >= 0)
            v2_R(cv, x + 1, 56 - h - 4, 10, 2, 1);      /* (a cap: the lane sounds) */
        if (i == lane_of(t->cur))
            v2_R(cv, x + 1, 60, 10, 2, 1);              /* (the chosen loop's lane) */
    }
    v2_dotV(cv, 78, 2, 60);
    fader(cv, 84, t->mix[RFM_MOVE_KIT_MIX_LEVEL], t->mix[RFM_MOVE_KIT_MIX_PAN], 0);
    sends(cv, 102, sv);
}
/* the sign of what a recording takes: its track's number, K, the input's icon, M, L */
static void src_sign(const rfm_move_t *m, mr_canvas_t *cv, int src, int x, int y)
{
    char s[4];
    if (src == RFM_MOVE_LOOP_SRC_PADS) {                /* (hf_looper_6) Pads: a pad's mark, then what it means now */
        v2_O(cv, x, y + 3, 6, 6, 1), v2_R(cv, x + 2, y + 5, 2, 2, 1);
        x += 8, src = src_res(m, src);
    }
    if (src == RFM_MOVE_LOOP_SRC_INPUT) {
        ic(cv, I_IN, x, y + 1, 1);
        return;
    }
    if (src == RFM_MOVE_LOOP_SRC_PLAYED)
        snprintf(s, sizeof s, "%d", m->fw.active % 3 + 1);
    else if (src >= RFM_MOVE_LOOP_SRC_TRACK1 && src <= RFM_MOVE_LOOP_SRC_TRACK3)
        snprintf(s, sizeof s, "%d", src - RFM_MOVE_LOOP_SRC_TRACK1 + 1);
    else
        snprintf(s, sizeof s, "%s", src == RFM_MOVE_LOOP_SRC_KIT ? "K" : src == RFM_MOVE_LOOP_SRC_MIX ? "M" : "L");
    v2_T(cv, x, y, s, 2, 1);
}
/* (boards I, J, K) a recording: armed (the beats to go), Open (the bar, the beat, the wave, the level, the bars so
 * far), fixed ("2/2") */
static void rec_screen(const rfm_move_t *m, mr_canvas_t *cv, int s)
{
    const rfm_move_loop_t *t = &m->loop;
    const int l = lane_of(s), rs = rec_state(m, s), src = t->lane[l][RFM_MOVE_LOOP_L_SOURCE];
    int bar = 0, bars = LEN_BARS[t->lane[l][RFM_MOVE_LOOP_L_LENGTH] % RFM_MOVE_LOOP_LENGTHS], i;
    char v[12];
    if (t->st_ok)
        for (i = 0; i < 2; i++)
            if (t->st.rec[i].slot == s)
                bar = t->st.rec[i].bar, bars = t->st.rec[i].bars;
    ic(cv, I_DOT, 2, 1, 1);
    ic(cv, I_SRC, 18, 1, 1);
    src_sign(m, cv, src, 32, 0);
    if (rs == RFM_MOVE_LOOP_RS_ARMED || !bar) {
        const int b = running(m) && t->st_ok ? t->st.beat : -1;
        for (i = 0; i < 4; i++) {
            if (i < b + 1 && b >= 0)
                v2_R(cv, 8 + i * 30, 26, 22, 22, 1);
            else
                v2_O(cv, 8 + i * 30, 26, 22, 22, 1);
        }
        locator(m, cv, 96, 0, s);
        return;
    }
    if (bars) {
        snprintf(v, sizeof v, "%d/%d", bar, bars);
        v2_TC(cv, 70, 0, v, 2, 1);
    } else {
        snprintf(v, sizeof v, "%d", bar);
        v2_TC(cv, 64, 0, v, 2, 1);
        for (i = 0; i < 4; i++) {                       /* (the beat: a mark a beat, the one now solid) */
            const int on = t->st_ok && t->st.beat == i;
            v2_R(cv, 84 + i * 6, on ? 3 : 5, 4, on ? 6 : 2, 1);
        }
    }
    {
        const int npk = t->st_ok ? t->st.npk : 0, w = 116, fill = npk * w / RFM_MOVE_LOOP_RPEAKS;
        for (i = 0; i < npk; i++) {
            const int x = i * w / RFM_MOVE_LOOP_RPEAKS, a = 1 + t->st.pk[i] * 13 / 255;
            v2_R(cv, x, 36 - a, 2, a * 2, 1);
        }
        v2_dotH(cv, fill, 36, w - fill);
    }
    {
        const int lv = t->st_ok ? t->st.level : 0, h = lv * 28 / 32767;
        v2_R(cv, 121, 45 - h, 6, h, 1), v2_dotV(cv, 124, 17, 28 - h);
    }
    bars_row(cv, 0, 116, 56, 6, bars ? bars : bar, bar - 1);
    if (rs == RFM_MOVE_LOOP_RS_ENDING)
        v2_T(cv, 2, 14, "End", 1, 1);
}
static void copy_screen(const rfm_move_t *m, mr_canvas_t *cv)
{
    if (m->loop.copy_src >= 0) {
        char nm[8];
        slot_name(m->loop.copy_src, nm, sizeof nm);
        ic(cv, I_LOOP, 2, 1, 1);
        v2_T(cv, 18, 0, nm, 2, 1);
        v2_L(cv, 60, 7, 108, 7), v2_L(cv, 104, 3, 108, 7), v2_L(cv, 104, 11, 108, 7);
    }
    v2_TC(cv, 64, 30, "Copy", 2, 1);
}
static void val_text(const rfm_move_t *m, int j, int v, char *o, int cap)
{
    const rfm_move_loop_slot_t *d = CSL(m, m->loop.cur);
    switch (j) {
    case RFM_MOVE_LOOP_P_START: snprintf(o, (size_t)cap, v ? "+%d Step%s" : "Start", v, v == 1 ? "" : "s"); return;
    case RFM_MOVE_LOOP_P_LENGTH:
        if (v % RFM_MOVE_LOOP_STEPS == 0)
            snprintf(o, (size_t)cap, "%d Bar%s", v / RFM_MOVE_LOOP_STEPS, v == RFM_MOVE_LOOP_STEPS ? "" : "s");
        else
            snprintf(o, (size_t)cap, "%d Step%s", v, v == 1 ? "" : "s");
        return;
    case RFM_MOVE_LOOP_P_PITCH:
        if (v % 100 == 0)
            snprintf(o, (size_t)cap, "%+d st", v / 100);
        else
            snprintf(o, (size_t)cap, "%+d ct", v);
        if (!v)
            snprintf(o, (size_t)cap, "0 st");
        return;
    case RFM_MOVE_LOOP_P_REVERSE:
    case RFM_MOVE_LOOP_P_MUTE: snprintf(o, (size_t)cap, v ? "On" : "Off"); return;
    case RFM_MOVE_LOOP_P_WARP: snprintf(o, (size_t)cap, "%s", WARP_NAME[clampi(v, 0, RFM_MOVE_LOOP_W_N - 1)]); return;
    case RFM_MOVE_LOOP_P_MSTART:
    case RFM_MOVE_LOOP_P_MEND: {                        /* (round 2) the marker's time in the sound */
        const uint32_t f = mk_frame(d, v), r = d->rate ? d->rate : 44100;
        snprintf(o, (size_t)cap, "%u.%03u s", f / r, (unsigned)((uint64_t)(f % r) * 1000 / r));
        return;
    }
    case KG_CIN: snprintf(o, (size_t)cap, v == 0 ? "Off" : v == 1 ? "1 Bar" : "2 Bars"); return;
    case KG_MON: snprintf(o, (size_t)cap, v == 0 ? "Off" : v == 1 ? "On" : "Auto"); return;
    case KG_STEPS: snprintf(o, (size_t)cap, v ? "On" : "Off"); return;
    case KG_INLVL: snprintf(o, (size_t)cap, v ? "%+d dB" : "%d dB", v); return;
    case RFM_MOVE_LOOP_P_PAN:
    case KS_PAN:
        if (v == 64)
            snprintf(o, (size_t)cap, "C");
        else
            snprintf(o, (size_t)cap, "%c%d", v < 64 ? 'L' : 'R', v < 64 ? (64 - v) * 50 / 64 : (v - 64) * 50 / 63);
        return;
    case RFM_MOVE_LOOP_P_SEND1:
    case RFM_MOVE_LOOP_P_SEND2:
    case RFM_MOVE_LOOP_P_SEND3:
    case KS_SEND1:
    case KS_SEND2:
    case KS_SEND3: snprintf(o, (size_t)cap, "%d %%", (v * 100 + 63) / 127); return;
    case KL_SOURCE: src_text_l(m, v, o, cap, 1); return;
    case KL_LENGTH: len_text(v, o, cap); return;
    default: rfmv_db_text(o, cap, rfmv_lvl_db10(v), 1); return;
    }
    (void)d;
}
static void job_name(const rfm_move_t *m, int j, char *o, int cap)
{
    if (j >= 0 && j < RFM_MOVE_LOOP_P_N)
        snprintf(o, (size_t)cap, "%s", P_NAME[j]);
    else if (j == KL_SOURCE)
        snprintf(o, (size_t)cap, "Source");
    else if (j == KL_LENGTH)
        snprintf(o, (size_t)cap, "Length");
    else if (j >= KG_CIN && j <= KG_STEPS)
        snprintf(o, (size_t)cap, "%s", j == KG_CIN ? "Count-in" : j == KG_INLVL ? "In Level" : j == KG_MON ? "Monitor" : "Step Looper");
    else if (j >= KL_LVL0 && j < KL_LVL0 + LANES)
        snprintf(o, (size_t)cap, "Lane %d", j - KL_LVL0 + 1);
    else
        snprintf(o, (size_t)cap, "%s", j == KS_LEVEL ? "Loops" : j == KS_PAN ? "Loops Pan" : j == KS_SEND1 ? "Loops Send 1"
                                                                          : j == KS_SEND2 ? "Loops Send 2" : "Loops Send 3");
    (void)m;
}
static int is_level(int j) { return j == RFM_MOVE_LOOP_P_LEVEL || (j >= KL_LVL0 && j < KL_LVL0 + LANES) || j == KS_LEVEL; }
static void level_screen(const rfm_move_t *m, mr_canvas_t *cv, int j)
{
    const rfm_move_loop_t *t = &m->loop;
    int sib[LANES + 1], n = 0, cur = 0, i;
    char ttl[24];
    if (j == RFM_MOVE_LOOP_P_LEVEL) {
        char nm[8];
        slot_name(t->cur, nm, sizeof nm);
        snprintf(ttl, sizeof ttl, "Loop %s Level", nm);
        rfmv_level_popup(cv, ttl, rfmv_lvl_db10(job_val(m, j)), NULL, NULL, 0, 0);
        return;
    }
    for (i = 0; i < LANES; i++)
        sib[n++] = rfmv_lvl_db10(t->lane[i][RFM_MOVE_LOOP_L_LEVEL]);
    sib[n++] = rfmv_lvl_db10(t->mix[RFM_MOVE_KIT_MIX_LEVEL]);
    cur = j == KS_LEVEL ? LANES : j - KL_LVL0;
    if (j == KS_LEVEL)
        snprintf(ttl, sizeof ttl, "Loops Level");
    else
        snprintf(ttl, sizeof ttl, "Lane %d Level", j - KL_LVL0 + 1);
    rfmv_level_popup(cv, ttl, rfmv_lvl_db10(job_val(m, j)), NULL, sib, n, cur);
}
/* (round 2) the markers' close-up: the name and time on top, the frames round the marker (the host's peaks), the
 * marker a line down the middle with a notch, what does not play dithered */
static void mk_screen(const rfm_move_t *m, mr_canvas_t *cv, int j, const char *name, const char *val)
{
    const rfm_move_loop_t *t = &m->loop;
    const rfm_move_loop_slot_t *d = CSL(m, t->cur);
    int64_t lo, s0, e0;
    uint32_t span;
    int c, y;
    char top[40];
    snprintf(top, sizeof top, "%s %s", name, val);
    v2_TC(cv, 64, 0, top, 1, 1);                        /* (one size, whatever the time) */
    mk_win(m, j, &lo, &span);
    s0 = mk_frame(d, d->v[RFM_MOVE_LOOP_P_MSTART]), e0 = mk_frame(d, d->v[RFM_MOVE_LOOP_P_MEND]);
    for (c = 0; c < 64; c++) {
        const int64_t f0 = lo + (int64_t)span * c / 64, f1 = lo + (int64_t)span * (c + 1) / 64;
        int pk = 0, a;
        if (f1 <= 0 || f0 >= (int64_t)mk_frames(d))
            continue;
        if (t->zslot == t->cur + 1 && t->zn && t->zcount) {
            int64_t i0 = (f0 - (int64_t)t->zfrom) * t->zn / (int64_t)t->zcount;
            int64_t i1 = (f1 - (int64_t)t->zfrom) * t->zn / (int64_t)t->zcount, i;
            if (i1 <= i0)
                i1 = i0 + 1;
            for (i = i0 < 0 ? 0 : i0; i < i1 && i < t->zn; i++)
                pk = t->zpk[i] > pk ? t->zpk[i] : pk;
        }
        a = (pk * 16 + 127) / 255;
        if (f0 >= s0 && f0 < e0)
            v2_R(cv, c * 2, 44 - a, 1, a ? a * 2 : 1, 1);
        else
            for (y = 44 - a; y < (a ? 44 + a : 45); y++)
                if (((y + c) & 1) == 0)
                    v2_px(cv, c * 2, y, 1);
    }
    v2_R(cv, 64, 20, 1, 44, 1);
    v2_R(cv, 61, 20, 7, 1, 1), v2_R(cv, 62, 21, 5, 1, 1), v2_R(cv, 63, 22, 3, 1, 1);
}
/* (2026-11-29, the owner's: "I don't like how ... the value of the parameter changes font size as you change the value")
 * every value as the level popup's: its first word (the number) at 3x, what follows (the unit) at 2x on its baseline,
 * never sized to fit (move_looper t_valsize: each value of each knob fits) */
static void val_pop(mr_canvas_t *cv, const char *name, const char *val)
{
    char a[24];
    const char *u = strchr(val, ' ');
    int w, x;
    snprintf(a, sizeof a, "%.*s", u ? (int)(u - val) : (int)strlen(val), val);
    v2_TC(cv, 64, 3, name, 2, 1);
    w = v2_tw(a, 3) + (u ? 6 + v2_tw(u + 1, 2) : 0);
    x = v2_T(cv, 64 - w / 2, 24, a, 3, 1);
    if (u)
        v2_T(cv, x + 3, 31, u + 1, 2, 1);
}
static void popup(const rfm_move_t *m, mr_canvas_t *cv, int j)
{
    const rfm_move_loop_slot_t *d = CSL(m, m->loop.cur);
    const int v = job_val(m, j);
    char name[24], val[24];
    int i;
    if (is_level(j)) {
        level_screen(m, cv, j);
        return;
    }
    job_name(m, j, name, sizeof name);
    val_text(m, j, v, val, sizeof val);
    if (j == RFM_MOVE_LOOP_P_MSTART || j == RFM_MOVE_LOOP_P_MEND) {   /* (round 2) the close-up, as the kit's trim */
        mk_screen(m, cv, j, name, val);
        return;
    }
    if (j == RFM_MOVE_LOOP_P_LENGTH && v % RFM_MOVE_LOOP_STEPS)   /* (its title says Steps; whole bars: "2 Bars") */
        snprintf(val, sizeof val, "%d", v);
    val_pop(cv, name, val);
    switch (j) {
    case RFM_MOVE_LOOP_P_PITCH: v2_vbar(cv, v / 2400.0, 1, 8, 112, 55); break;
    case RFM_MOVE_LOOP_P_LENGTH: {                      /* (board E; round 2: Steps) the bars it fills, a part bar
                                                         * part filled */
        const int n = clampi((v + RFM_MOVE_LOOP_STEPS - 1) / RFM_MOVE_LOOP_STEPS, 1, 16);
        bars_row(cv, 8, 114, 54, 7, n, n);
        break;
    }
    case RFM_MOVE_LOOP_P_START: {                       /* (board F) a bar's 16 steps, the start on, still on the bar */
        const int tot = loop_steps(d), n = tot > 16 ? 16 : tot, at = n * v / tot;
        for (i = 0; i <= n; i++)
            v2_R(cv, 4 + i * 120 / n, 52, 1, i % 4 == 0 ? 5 : 3, 1);
        v2_R(cv, 4 + at * 120 / n, 58, 120 - at * 120 / n, 4, 1);
        break;
    }
    case RFM_MOVE_LOOP_P_PAN:
    case KS_PAN: v2_vbar(cv, (v - 64) / 64.0, 1, 8, 112, 55); break;
    case RFM_MOVE_LOOP_P_SEND1:
    case RFM_MOVE_LOOP_P_SEND2:
    case RFM_MOVE_LOOP_P_SEND3:
    case KS_SEND1:
    case KS_SEND2:
    case KS_SEND3: v2_vbar(cv, v / 127.0, 0, 8, 112, 55); break;
    default: break;
    }
}
int rfmv_loop_screen(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_t *t = &m->loop;
    int r;
    if (!rfmv_loop_shown(m))
        return 0;
    mr_gfx_clear(cv, 0);
    if (msg_up(m)) {
        v2_msg(cv, t->msg, t->msg2);
        return 1;
    }
    if (t->br) {                                        /* (round 2) the kit's Files, for the chosen slot */
        rfmv_kit_lbr_screen(m, cv);
        return 1;
    }
    if (m->seq.mods & SEQ_M_COPY) {
        copy_screen(m, cv);
        return 1;
    }
    if (m->seq.mods & SEQ_M_DELETE) {
        v2_TC(cv, 64, 30, "Delete", 2, 1);
        return 1;
    }
    if (kpop_up(m)) {
        popup(m, cv, knob_job(m, t->kpop));
        return 1;
    }
    if (t->turned && now(m) - t->turn_ms < RFM_MOVE_POPUP_MS) {
        page_switch(m, cv);
        return 1;
    }
    if ((r = rec_any(m)) >= 0) {
        rec_screen(m, cv, r);
        return 1;
    }
    if (t->sarm) {                                      /* (hf_cross_3) Sample armed: the dot, the grid waiting for a
                                                         * pad (every cell dashed) */
        int s;
        if (blink(m, 500))
            ic2(cv, I_DOT, 53, 2, 1);
        for (s = 0; s < NSLOT; s++)                     /* (the slots in view: lanes as columns) */
            if (pad_of(s) >= 0)
                v2_dashO(cv, 4 + lane_of(s) * 24, 26 + (scene_of(s) % BANK) * 9, 20, 7);
        return 1;
    }
    switch (t->page % PG_N) {
    case PG_LOOPS: lanes_page(m, cv); break;
    case PG_LOOP:
    case PG_WARP:
        if (has_loop(CSL(m, t->cur)))
            loop_page(m, cv);
        else
            empty_page(m, cv);
        break;
    case PG_RECORD: record_page(m, cv); break;
    case PG_LOOPMIX:
        if (has_loop(CSL(m, t->cur)))
            loopmix_page(m, cv);
        else
            empty_page(m, cv);
        break;
    default: loopermix_page(m, cv); break;
    }
    return 1;
}
int rfmv_loop_level_screen(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_t *t = &m->loop;
    if (!rfmv_loop_cap(m) || !lvl_up(m) || (t->lvl == 1 && !rfmv_loop_shown(m)))
        return 0;
    mr_gfx_clear(cv, 0);
    level_screen(m, cv, t->lvl == 2 ? KS_LEVEL : RFM_MOVE_LOOP_P_LEVEL);
    return 1;
}
int rfmv_loop_timed(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    int l;
    if (rfmv_loop_cap(m) && t->lvl && now(m) - t->lvl_ms < RFM_MOVE_POPUP_MS + 100)
        return 1;
    if (!rfmv_loop_active(m))
        return 0;
    if (t->br || t->sarm || t->pend_take || msg_up(m) || pg_off(m) || (t->turned && now(m) - t->turn_ms < RFM_MOVE_POPUP_MS) || cin_beat(m) >= 0 ||
        (t->kpop >= 0 && now(m) - t->kpop_ms < RFM_MOVE_POPUP_MS + 100) || rec_any(m) >= 0 || t->copy_src >= 0)
        return 1;
    for (l = 0; l < LANES; l++)
        if (lane_next(m, l) >= 0 || (lane_play(m, l) >= 0 && running(m)))
            return 1;
    return 0;
}

/* ================================================================ words === */
int rfmv_loop_base_words(const rfm_move_t *m, char *o, int cap)
{
    char nm[8];
    if (!rfmv_loop_shown(m))
        return 0;
    slot_name(m->loop.cur, nm, sizeof nm);
    snprintf(o, (size_t)cap, "Looper, %s %s", has_loop(CSL(m, m->loop.cur)) ? "loop" : "empty", nm);
    return 1;
}
/* (the page's Help panel) rfm_move_help_ctx's keys: Files, Copy / Delete held, armed or recording, else the page
 * (the Loops page: the grid) */
int rfmv_loop_help_ctx(const rfm_move_t *m, char *o, int cap)
{
    static const char *const PK[PG_N] = { "grid", "loop", "warp", "record", "loopmix", "loopermix" };
    const rfm_move_loop_t *t = &m->loop;
    if (!rfmv_loop_shown(m))
        return 0;
    if (t->br)
        snprintf(o, (size_t)cap, "looper/files");
    else if (t->cdown || t->ddown || (m->seq.mods & (SEQ_M_COPY | SEQ_M_DELETE)))
        snprintf(o, (size_t)cap, "looper/edit");
    else if (t->sarm || rec_any(m) >= 0)
        snprintf(o, (size_t)cap, "looper/record");
    else
        snprintf(o, (size_t)cap, "looper/%s", PK[t->page % PG_N]);
    return 1;
}
int rfmv_loop_pop_words(const rfm_move_t *m, char *o, int cap, uint16_t *subj, uint32_t *stamp)
{
    const rfm_move_loop_t *t = &m->loop;
    char v[24], nm[24];
    int r;
    o[0] = 0, *stamp = t->chg_ms;
    if (msg_up(m)) {
        snprintf(o, (size_t)cap, "%s%s%s", t->msg, t->msg2[0] ? " " : "", t->msg2);
        *subj = 0xB00, *stamp = t->msg_ms;
    } else if (kpop_up(m)) {
        const int j = knob_job(m, t->kpop);
        job_name(m, j, nm, sizeof nm);
        val_text(m, j, job_val(m, j), v, sizeof v);
        snprintf(o, (size_t)cap, "%s: %s", nm, v);
        *subj = (uint16_t)(0xB10 | t->kpop);
    } else if (t->turned && now(m) - t->turn_ms < RFM_MOVE_POPUP_MS) {
        snprintf(o, (size_t)cap, "%s page", PG_NAME[t->page % PG_N]);
        *subj = (uint16_t)(0xB20 | t->page), *stamp = t->turn_ms;
    } else if ((r = rec_any(m)) >= 0) {
        slot_name(r, nm, sizeof nm);
        snprintf(o, (size_t)cap, "%s %s", rec_state(m, r) == RFM_MOVE_LOOP_RS_ARMED ? "Armed" : "Recording", nm);
        *subj = (uint16_t)(0xB30 | rec_state(m, r)), *stamp = 0;
    }
    return o[0] != 0;
}

/* ================================================================ the sampler's Loops tab (card lp_tab a) === */
/* the grid in small: 8 x 4 cells of 13 x 6, lanes from y0: a loop an outline, playing solid with its progress,
 * waiting dashed, recording solid with a black dot, empty a dot; the jog's cell underlined */
void rfmv_loop_tab_screen(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_t *t = &m->loop;
    const int y0 = 16, s0 = t->tab_slot;
    int s;
    char v[24];
    for (s = 0; s < NSLOT; s++) {                       /* (vertical lanes: a lane a column, its 8 scenes down, cells
                                                         * 26 x 3 a px apart; the jog's slot's a bar at its left) */
        const int l = lane_of(s), x = l * 32 + 4, y = y0 + scene_of(s) * 4, rs = rec_state(m, s);
        if (rs == RFM_MOVE_LOOP_RS_RECORDING || rs == RFM_MOVE_LOOP_RS_ENDING)
            v2_R(cv, x, y, 26, 3, 1), v2_R(cv, x + 11, y + 1, 4, 1, 0);
        else if (rs == RFM_MOVE_LOOP_RS_ARMED || (lane_next(m, l) == scene_of(s) && lane_play(m, l) != scene_of(s)))
            v2_dashO(cv, x, y, 26, 3);
        else if (has_loop(CSL(m, s)) && lane_play(m, l) == scene_of(s))
            v2_R(cv, x, y, 26, 3, 1), v2_R(cv, x + 20, y + 1, 4, 1, 0);
        else if (has_loop(CSL(m, s)))
            v2_O(cv, x, y, 26, 3, 1);
        else
            v2_px(cv, x + 13, y + 1, 1);
        if (s == s0)
            v2_R(cv, x - 3, y, 2, 3, 1);
    }
    {
        const int rs = rec_state(m, s0), l = lane_of(s0);
        const rfm_move_loop_slot_t *d = CSL(m, s0);
        if (rs == RFM_MOVE_LOOP_RS_RECORDING || rs == RFM_MOVE_LOOP_RS_ENDING) {
            int bar = 0, i;
            for (i = 0; i < 2 && t->st_ok; i++)
                if (t->st.rec[i].slot == s0)
                    bar = t->st.rec[i].bar;
            snprintf(v, sizeof v, "Bar %d", bar);
            rowi(cv, 49, I_DOT, v, 1);
        } else if (rs == RFM_MOVE_LOOP_RS_ARMED)
            rowi(cv, 49, I_DOT, "Armed", 1);
        else if (has_loop(d)) {
            const int b = clampi(d->bars, 1, 99);
            snprintf(v, sizeof v, "%d Bar%s", b, b > 1 ? "s" : "");
            rowi(cv, 49, lane_play(m, l) == scene_of(s0) ? I_STOP : I_PLAY, v, 1);
        } else {                                        /* (an empty slot: the source at 2x, its length at 1x) */
            char b[12];
            src_text(m, t->lane[l][RFM_MOVE_LOOP_L_SOURCE], v, sizeof v);
            len_text(t->lane[l][RFM_MOVE_LOOP_L_LENGTH], b, sizeof b);
            rowi(cv, 49, I_DOT, v, 1);
            v2_T(cv, 126 - v2_tw(b, 1), 53, b, 1, 0);
        }
    }
    if (t->tab_kpop >= 0 && (t->tab_kdown >> t->tab_kpop & 1 || now(m) - t->tab_kpop_ms < RFM_MOVE_POPUP_MS)) {
        mr_gfx_clear(cv, 0);
        level_screen(m, cv, KL_LVL0 + t->tab_kpop);
    }
}
int rfmv_loop_tab_turn(rfm_move_t *m, int d)
{
    rfm_move_loop_t *t = LP(m);
    const int to = t->tab_slot + d;
    t->tab_kpop = -1;
    if (to < 0)
        return 0;                                       /* (up past the first slot: the tabs) */
    t->tab_slot = (uint8_t)clampi(to, 0, NSLOT - 1);
    return 1;
}
/* the click: record into an empty slot, end its recording, play a loop, stop a playing one (each at the bar) */
void rfmv_loop_tab_click(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    t->tab_kpop = -1;
    slot_tap(m, t->tab_slot, 1);
    t->tap_slot = -1;                                   /* (no double click from the jog) */
}
int rfmv_loop_tab_sample(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    const int r = rec_any(m), s = t->tab_slot;
    if (r >= 0) {
        if (rec_state(m, r) == RFM_MOVE_LOOP_RS_ARMED)
            rec_cancel(m, r);
        else if (rec_state(m, r) == RFM_MOVE_LOOP_RS_RECORDING)
            rec_end(m, r);
        return 1;
    }
    rec_start(m, s);                                    /* (Sample: records into the jog's slot, full or not) */
    return 1;
}
int rfmv_loop_tab_knob(rfm_move_t *m, int k, int touch, int d)
{
    rfm_move_loop_t *t = LP(m);
    if (k < 0 || k > 3)
        return 0;
    if (touch > 0)
        t->tab_kdown = (uint8_t)(t->tab_kdown | 1u << k);
    else if (touch == 0)
        t->tab_kdown = (uint8_t)(t->tab_kdown & ~(1u << k));
    t->tab_kpop = (int8_t)k, t->tab_kpop_ms = now(m);
    if (d)
        level_set(m, KL_LVL0 + k, rfmv_lvl_step(t->lane[k][RFM_MOVE_LOOP_L_LEVEL], d));
    return 1;
}
int rfmv_loop_tab_words(const rfm_move_t *m, char *o, int cap)
{
    const rfm_move_loop_t *t = &m->loop;
    char nm[8], v[16];
    const int s = t->tab_slot, rs = rec_state(m, s);
    slot_name(s, nm, sizeof nm);
    if (t->tab_kpop >= 0 && now(m) - t->tab_kpop_ms < RFM_MOVE_POPUP_MS) {
        rfmv_db_text(v, sizeof v, rfmv_lvl_db10(t->lane[t->tab_kpop][RFM_MOVE_LOOP_L_LEVEL]), 1);
        snprintf(o, (size_t)cap, "Lane %d level %s", t->tab_kpop + 1, v);
    } else if (rs)
        snprintf(o, (size_t)cap, "%s %s", rs == RFM_MOVE_LOOP_RS_ARMED ? "Armed" : "Recording", nm);
    else if (has_loop(CSL(m, s)))
        snprintf(o, (size_t)cap, "Loop %s, %d bars", nm, CSL(m, s)->bars);
    else
        snprintf(o, (size_t)cap, "Empty %s", nm);
    return 1;
}
void rfmv_loop_tab_leds(const rfm_move_t *m, rgb_t c[L_WHITE0])
{
    int i;
    for (i = 0; i < 4; i++)
        c[L_RING0 + i] = (m->loop.tab_kdown >> i & 1) ? RFMV_WHITE : sc(LOOPC, 150);
    for (i = 4; i < 8; i++)
        c[L_RING0 + i] = RFMV_OFF;
}
int rfmv_loop_tab_timed(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    int l;
    if (rec_any(m) >= 0 || (t->tab_kpop >= 0 && now(m) - t->tab_kpop_ms < RFM_MOVE_POPUP_MS + 100))
        return 1;
    for (l = 0; l < LANES; l++)
        if (lane_next(m, l) >= 0)
            return 1;
    return 0;
}

/* ================================================================ (round 2, item 9) the loop keys === */
/* The step looper (the owner's "a looper mode takeover feature you could enable that takes over the step keys",
 * "similar to using a dedicated looper pedal") and, since 2026-11-29, the Looper view's own steps too (the owner's "in
 * the looper layout it should also use the same loop step keys setup. The buttons should also work like a boss
 * RC-505"). Steps 1-4, 5-8, 9-12, 13-16 are lanes 1..4, each group in its lane's colour. A group's keys:
 *  - 1 Rec / Play / Dub: an empty lane records at the bar (stopped: the transport with the Count-in; armed: cancelled);
 *    recording: it ends at the bar and plays; playing: an overdub on, then off (the RC-505 mkII's order: record, play,
 *    overdub; the loop it made plays on); stopped: its loop plays. Next's empty slot (key 1 pulsing red) first. Held
 *    RFM_MOVE_LOOP_UNDO_MS: the lane's Undo, again Redo (an overdub on, a take: it goes)
 *  - 2 Stop: at the launch time, pressed again while it waits: now; a take running: it ends at the bar, kept, not
 *    playing; armed: cancelled. Held RFM_MOVE_LOOP_CLEAR_MS (the group fills red): the lane's loop cleared (Undo), its
 *    slot the next recording's
 *  - 3 Replace: records over the lane's loop from the next bar, exactly its bars
 *  - 4 Next: the lane's next empty slot is key 1's (the old loop stops when the new recording starts)
 * The lane's loop: the one playing, else (the Looper view) the chosen one, the one played last, its first; in the
 * Looper view an empty slot chosen in the lane is key 1's as Next's is. (2026-11-27, the musician's review) Each key's
 * job is decided before it acts (R2): at its release or its hold, its quantization from its press (act_ago: a press up
 * to a 16th after a bar line counts for it, the host's grace window). A group key held + the volume knob: the lane's
 * level, and the keys held do nothing. Over every mode and layout (the Looper view always, elsewhere while the step
 * looper is on) but the menus; Shift + a step (Track 4 held + a step in the FM-1 layout) stays the shortcuts. On / off:
 * Shift + step 4, the cylinder icon (the FM-1 layout: Track 4 held + step 4) or the Record page's knob 6; a full-screen
 * card says it and the keys. The group shows its loop's place: a key a quarter of the loop, the one now bright;
 * recording: the bars as red keys, the one now blinking; overdub: the key now blinking fast; waiting: blinking; a loop
 * stopped: dim; empty: off. */
#define TO_CARD_MS 1500
#define TO_OVL_MS 2000
/* (hf_steplooper_8) it steps aside, the steps back where they were, while another layer needs them: the kit slicing
 * (its steps Tap's), States (step 14 New), the sampler's Trim; it takes them back after */
int rfmv_loop_to_steps(const rfm_move_t *m)
{
    return rfmv_loop_cap(m) && (m->loop.to_on || rfmv_loop_active(m)) && !m->seq.smenu && !m->seq.projects &&
           !(m->kit.sl_on && rfmv_kit_active(m)) && !rfmv_st_on(m) && !rfmv_smp_trim_up(m);
}
/* (the page's Help panel) the step looper is what the user is at: its card up (turned on), or a key held or its
 * overlay up (a key just used) */
int rfmv_loop_to_help(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    if (!rfmv_loop_cap(m))
        return 0;
    if (t->card_ms && t->to_on && now(m) - t->card_ms < TO_CARD_MS)
        return 1;
    return rfmv_loop_to_steps(m) && (t->to_down || (t->to_ms && now(m) - t->to_ms < TO_OVL_MS));
}
void rfmv_loop_to_set(rfm_move_t *m, int on)
{
    rfm_move_loop_t *t = LP(m);
    if (!rfmv_loop_cap(m))
        return;
    t->to_on = (uint8_t)(on != 0), t->card_ms = now(m) ? now(m) : 1, t->to_ms = 0;
    rfmv_seq_dirty(m);
    rfmv_say_text(m, on ? "Step looper on" : "Step looper off");
}
/* (hf_steplooper_12, the owner's "more visually communicate things as opposed to adding a bunch of explanation text")
 * the overlay's icons: a lane's number in a box, then what happened */
#define TO_FL_MS 600
static icon_t TI_IC[] = {
    { "", "", "", "", "", "", "", "", "", "", "" },
    { "...........", "...#####...", "..#######..", ".#########.", ".#########.", ".#########.", ".#########.",
      ".#########.", "..#######..", "...#####...", "..........." },   /* REC: the dot */
    { "...#####...", "..#.....#..", ".#.......#.", ".#.......#.", ".#.......#.", ".#.....####", ".#......###",
      "..#......#.", "...###.....", "...........", "..........." },   /* LOOP */
    { ".....#.....", ".....#.....", "...#####...", ".....#.....", ".....#.....", "...........", "#..#..#..#.",
      ".##.##.##.#", "...........", "#..#..#..#.", ".##.##.##.#" },   /* DUB on: a plus over waves */
    { "...........", "...........", "...#####...", "...........", "...........", "...........", "#..#..#..#.",
      ".##.##.##.#", "...........", "#..#..#..#.", ".##.##.##.#" },   /* DUB off: a minus over waves */
    { "...#####.#.", "..#....###.", ".#....####.", "#...##.....", "#..####...#", "#..####...#", "#...##....#",
      ".#.......#.", "..#.....#..", "...#####...", "..........." },   /* REPLACE: a loop's arrow round a dot */
    { "...........", "...........", "..#######..", "..#######..", "..#######..", "..#######..", "..#######..",
      "..#######..", "..#######..", "...........", "..........." },   /* STOP */
    { "...........", "..##.......", "..####.....", "..######...", "..########.", "..########.", "..######...",
      "..####.....", "..##.......", "...........", "..........." },   /* PLAY */
    { "...........", "...........", "......#....", "......##...", "##########.", "###########", "##########.",
      "......##...", "......#....", "...........", "..........." },   /* NEXT: an arrow */
    { "...........", "...........", "###########", "#.#.#.#.#.#", "###########", "#.#.#.#.#.#", "###########",
      "...........", "...........", "...........", "..........." },   /* FULL: every slot filled */
    { "...........", ".#.......#.", "..#.....#..", "...#...#...", "....#.#....", ".....#.....", "....#.#....",
      "...#...#...", "..#.....#..", ".#.......#.", "..........." },   /* BLOCKED: a cross */
    { "###########", ".#.......#.", "..#.....#..", "...#...#...", "....#.#....", ".....#.....", "....#.#....",
      "...#.#.#...", "..#.###.#..", ".#.#####.#.", "###########" },   /* TOO LONG: an hourglass */
    { "...........", ".#.......#.", "..#.....#..", "...#...#...", "....#.#....", ".....#.....", "....#.#....",
      "...#...#...", "..#.....#..", ".#.......#.", "..........." },   /* CANCELLED: a cross */
    { "...........", "...........", "...........", "...........", "...........", "#.#.#.#.#.#", "...........",
      "...........", "...........", "...........", "..........." },   /* NOTHING: a dotted line */
    { "...........", "...#.......", "..##.......", ".########..", "..##.....#.", "...#......#", "..........#",
      "..........#", ".........#.", "...######..", "..........." },   /* UNDO: an arrow back */
    { "...........", ".......#...", ".......##..", "..########.", ".#.....##..", "#......#...", "#..........",
      "#..........", ".#.........", "..######...", "..........." },   /* REDO: an arrow on */
    { "....###....", ".#########.", "...........", "..#######..", "..#.#.#.#..", "..#.#.#.#..", "..#.#.#.#..",
      "..#.#.#.#..", "..#.#.#.#..", "..#######..", "..........." },   /* CLEAR: a bin */
};
static void to_say(rfm_move_t *m, int l, const char *what)
{
    rfm_move_loop_t *t = LP(m);
    snprintf(t->to_msg, sizeof t->to_msg, "Lane %d %s", l + 1, what);
    t->to_ms = now(m) ? now(m) : 1;
}
/* an event's icon (the words stay for speech and tests): kept: the first stays, this one second (two lanes at once) */
static void to_ic(rfm_move_t *m, int l, int ic_, int kept)
{
    rfm_move_loop_t *t = LP(m);
    const int k = kept && t->to_ev[0][0] && t->to_ev[0][0] != l + 1 ? 1 : 0;
    if (!k)
        memset(t->to_ev, 0, sizeof t->to_ev);
    t->to_ev[k][0] = (uint8_t)(l + 1), t->to_ev[k][1] = (uint8_t)ic_;
}
static void to_flash(rfm_move_t *m, int l, int kind)
{
    rfm_move_loop_t *t = LP(m);
    t->to_fl[l] = (uint8_t)kind, t->to_fl_ms[l] = now(m) ? now(m) : 1;
}
static int lane_full(const rfm_move_t *m, int l)
{
    int s;
    for (s = l * SCENES; s < (l + 1) * SCENES; s++)
        if (!has_loop(CSL(m, s)))
            return 0;
    return 1;
}
/* the lane's pedal slot: its recording, else its loop playing, else Next's (or the last recorded; saved with the
 * project, hf_steplooper_11), else its first empty slot; (hf_steplooper_11) a full lane none (-1): "Full", Rec does
 * nothing, so no loop goes without the player choosing it (Replace, a slot held + Sample) */
static int to_slot(const rfm_move_t *m, int l)
{
    const rfm_move_loop_t *t = &m->loop;
    int s;
    for (s = l * SCENES; s < (l + 1) * SCENES; s++)
        if (rec_state(m, s))
            return s;
    if (lane_play(m, l) >= 0)
        return l * SCENES + lane_play(m, l);
    if (lane_full(m, l))
        return -1;
    if (t->to_target[l])
        return l * SCENES + t->to_target[l] - 1;
    for (s = l * SCENES; s < (l + 1) * SCENES; s++)
        if (!has_loop(CSL(m, s)))
            return s;
    return -1;
}
/* (the owner on the Move, 2026-11-29: "I can't get it to record loops easily or move to the next loop") the slot Next
 * picked for the pedal, -1 none: before the loop the lane plays (to_slot, what Dub, Replace and Play act on), else Next
 * did nothing until the lane was stopped; still empty, nothing recording in the lane */
static int to_nslot(const rfm_move_t *m, int l)
{
    const rfm_move_loop_t *t = &m->loop;
    int s = l * SCENES + t->to_target[l] - 1, j;
    if (rfmv_loop_active(m) && lane_of(t->cur) == l && !has_loop(CSL(m, t->cur)))
        s = t->cur;                                     /* (the Looper view: the empty slot chosen) */
    else if (!(t->to_nxt >> l & 1) || !t->to_target[l] || has_loop(CSL(m, s)))
        return -1;
    for (j = l * SCENES; j < (l + 1) * SCENES; j++)
        if (rec_state(m, j))
            return -1;
    return s;
}
/* the loop a stopped lane plays: the Looper view's chosen one, the one played last, the pedal's, its first; -1 none */
static int to_loop(const rfm_move_t *m, int l)
{
    const rfm_move_loop_t *t = &m->loop;
    int j;
    if (rfmv_loop_active(m) && lane_of(t->cur) == l && has_loop(CSL(m, t->cur)))
        return t->cur;
    if (t->to_last[l] && has_loop(CSL(m, l * SCENES + t->to_last[l] - 1)))
        return l * SCENES + t->to_last[l] - 1;
    if (t->to_target[l] && has_loop(CSL(m, l * SCENES + t->to_target[l] - 1)))
        return l * SCENES + t->to_target[l] - 1;
    for (j = l * SCENES; j < (l + 1) * SCENES; j++)
        if (has_loop(CSL(m, j)))
            return j;
    return -1;
}
static int lane_live(const rfm_move_t *m, int l)        /* its loop sounds and goes on: key 1 overdubs */
{
    return lane_play(m, l) >= 0 && running(m) && lane_next(m, l) != STOP;
}
static void to_point(rfm_move_t *m, int s)              /* key 1 of s's lane records into s (Next's) */
{
    rfm_move_loop_t *t = LP(m);
    choose(m, s, 0);
    t->to_target[lane_of(s)] = (uint8_t)(scene_of(s) + 1);
    t->to_nxt |= (uint8_t)(1u << lane_of(s));
    rfmv_seq_dirty(m);
}
static void to_go(rfm_move_t *m)                        /* stopped: the transport (with the Count-in) */
{
    if (running(m))
        return;
    if (m->loop.cin)
        rfmv_seq_count_in_bars(m, m->loop.cin);
    else
        rfmv_seq_start(m);
}
static void to_dub_off(rfm_move_t *m, int l)
{
    rfm_move_loop_t *t = LP(m);
    if (!t->to_dub[l])
        return;
    if (t->to_dubw == l + 1)                            /* (never begun) */
        t->to_dubw = 0;
    else {
        act(m, RFM_MOVE_ACT_LOOP_DUB, t->to_dub[l] - 1, 0, 0, 0, 0, 0, NULL);
        t->dubq |= 1u << (t->to_dub[l] - 1);
    }
    t->to_dub[l] = 0;
    to_say(m, l, "Dub off"), to_ic(m, l, TI_DUBOFF, 0);
}
static void to_dub_go(rfm_move_t *m, int l)
{
    rfm_move_loop_t *t = LP(m);
    const int s = t->to_dub[l] - 1;
    act(m, RFM_MOVE_ACT_LOOP_DUB, s, 1, src_res(m, t->lane[l][RFM_MOVE_LOOP_L_SOURCE]), 0, 0, 0, NULL);
    t->und_rec = (uint8_t)(s + 1), t->und_rec_was = t->slot[s];
}
/* the playing loop s of lane l: an overdub on (the host has one at a time: another lane's ends; while the last one's
 * file is still made, it begins at its answer, from its press as far as the host's ring goes) */
static void to_dub_on(rfm_move_t *m, int l, int s)
{
    rfm_move_loop_t *t = LP(m);
    int j;
    if (src_res(m, t->lane[l][RFM_MOVE_LOOP_L_SOURCE]) == RFM_MOVE_LOOP_SRC_LOOPS) {
        to_say(m, l, "Blocked"), to_ic(m, l, TI_BLOCK, 0);   /* (hf_steplooper_15: the looper layered onto itself
                                                         * feeds back each pass: blocked, key 1 flashes) */
        to_flash(m, l, TF_BLOCK);
        return;
    }
    if (t->tlong[s]) {
        to_say(m, l, "Too Long"), to_ic(m, l, TI_LONG, 0), to_flash(m, l, TF_LONG);
        return;
    }
    for (j = 0; j < LANES; j++)
        if (j != l)
            to_dub_off(m, j);
    t->to_dub[l] = (uint8_t)(s + 1);
    if (t->dubq)
        t->to_dubw = (uint8_t)(l + 1), t->to_dubw_ms = now(m) - t->act_ago;
    else
        to_dub_go(m, l);
    to_say(m, l, "Dub on"), to_ic(m, l, TI_DUBON, 0);
}
/* the lane's one Undo / Redo: the slot's contents swapped (an overdub's: the loop's settings stay, it plays on) */
static int lane_undo(rfm_move_t *m, int l)
{
    rfm_move_loop_t *t = LP(m);
    const int s = t->to_us[l] - 1;
    rfm_move_loop_slot_t w;
    int i;
    if (s < 0 || rec_state(m, s))
        return 0;
    w = t->to_uw[l];
    if (has_loop(&w) && has_loop(&t->slot[s]) && w.frames == t->slot[s].frames && w.bars == t->slot[s].bars)
        memcpy(w.v, t->slot[s].v, sizeof w.v);
    t->to_uw[l] = t->slot[s];
    t->slot[s] = w;
    t->to_ur[l] = (uint8_t)!t->to_ur[l];
    if (has_loop(&w))
        t->slot[s].st = RFM_MOVE_LOOP_LOADING;
    send_slot(m, s);
    for (i = 0; i < t->und_n && t->und; i++)
        if (t->und_s[i] == s)
            t->und = 0;                                 /* (the Undo button's is this one's) */
    if (has_loop(&w)) {
        if (t->to_target[l] == scene_of(s) + 1)
            t->to_nxt &= (uint8_t)~(1u << l);
    } else {
        t->ask[l] = lane_play(m, l) == scene_of(s) ? -1 : t->ask[l];
        to_point(m, s);                                 /* (a take undone: key 1 records there again) */
    }
    rfmv_seq_dirty(m);
    to_say(m, l, t->to_ur[l] ? "Undo" : "Redo"), to_ic(m, l, t->to_ur[l] ? TI_UNDO : TI_REDO, 0);
    return 1;
}
/* an overdub's answer: the Undo asked meanwhile, then the overdub waiting for it */
static void to_dub_ans(rfm_move_t *m, int slot, int ok)
{
    rfm_move_loop_t *t = LP(m);
    const int l = lane_of(slot);
    if (t->to_uq >> l & 1) {
        t->to_uq &= (uint8_t)~(1u << l);
        if (ok)
            lane_undo(m, l);
    }
    if (t->to_dubw && !t->dubq) {
        const int wl = t->to_dubw - 1;
        const uint32_t ago = now(m) - t->to_dubw_ms;
        t->to_dubw = 0;
        if (t->to_dub[wl] && lane_live(m, wl) && lane_play(m, wl) == scene_of(t->to_dub[wl] - 1)) {
            t->act_ago = (uint16_t)(ago > 60000u ? 60000u : ago);
            to_dub_go(m, wl);
            t->act_ago = 0;
        } else
            t->to_dub[wl] = 0;
    }
}
/* a take into s (bars: 0 the lane's Length; hf_steplooper_10: Replace, the playing loop's) */
static void to_rec(rfm_move_t *m, int l, int s, int bars)
{
    rfm_move_loop_t *t = LP(m);
    const int o = rec_any(m), ol = o >= 0 && rec_state(m, o) == RFM_MOVE_LOOP_RS_RECORDING ? lane_of(o) : -1;
    to_dub_off(m, l);
    rec_start_bars(m, s, bars);
    t->to_target[l] = (uint8_t)(scene_of(s) + 1);
    t->to_nxt &= (uint8_t)~(1u << l);                   /* (Next's slot taken) */
    rfmv_seq_dirty(m);                                  /* (hf_steplooper_11: the target is the project's) */
    to_go(m);
    to_say(m, l, "REC");
    if (ol >= 0 && ol != l)                             /* (hf_steplooper_12) another lane's recording ends at that
                                                         * bar and loops: both icons, its keys go to its playhead */
        to_ic(m, ol, TI_LOOP, 0), to_ic(m, l, TI_REC, 1);
    else
        to_ic(m, l, TI_REC, 0);
}
static void to_play(rfm_move_t *m, int l, int s)
{
    launch(m, s, 0);
    if (!running(m))
        rfmv_seq_start(m);
    to_say(m, l, "Play"), to_ic(m, l, TI_PLAY, 0);
}
/* what key 1 would do now (its icon while a key is held) */
static int to_job1(const rfm_move_t *m, int l)
{
    const int s = to_slot(m, l), rs = s >= 0 ? rec_state(m, s) : 0;
    return to_nslot(m, l) >= 0                             ? TI_REC
           : rs == RFM_MOVE_LOOP_RS_ARMED                  ? TI_CANCEL
           : rs                                            ? TI_LOOP
           : lane_live(m, l)                               ? (m->loop.to_dub[l] ? TI_DUBOFF : TI_DUBON)
           : lane_play(m, l) >= 0 || to_loop(m, l) >= 0    ? TI_PLAY
                                                           : TI_REC;
}
static void to_key(rfm_move_t *m, int i)
{
    rfm_move_loop_t *t = LP(m);
    const int l = i / 4, k = i % 4, s = to_slot(m, l), rs = s >= 0 ? rec_state(m, s) : 0;
    const int pl = lane_play(m, l), ns = to_nslot(m, l);
    int c;
    switch (k) {
    case 0:                                             /* Rec / Play / Dub */
        if (ns >= 0)                                    /* (Next: there, the lane playing or not) */
            to_rec(m, l, ns, 0);
        else if (rs == RFM_MOVE_LOOP_RS_ARMED)
            rec_cancel(m, s), to_say(m, l, "Cancelled"), to_ic(m, l, TI_CANCEL, 0);
        else if (rs == RFM_MOVE_LOOP_RS_RECORDING)
            rec_end(m, s), to_say(m, l, "Loop"), to_ic(m, l, TI_LOOP, 0);
        else if (rs)
            break;
        else if (lane_live(m, l)) {
            if (t->to_dub[l])
                to_dub_off(m, l);
            else
                to_dub_on(m, l, l * SCENES + pl);
        } else if (pl >= 0 && has_loop(CSL(m, l * SCENES + pl)))
            to_play(m, l, l * SCENES + pl);             /* (the transport stopped, or its stop waiting) */
        else if ((c = to_loop(m, l)) >= 0)
            to_play(m, l, c);
        else if (s >= 0)
            to_rec(m, l, s, 0);
        break;
    case 1:                                             /* Stop */
        if (rs == RFM_MOVE_LOOP_RS_RECORDING || rs == RFM_MOVE_LOOP_RS_ENDING) {
            if (rs == RFM_MOVE_LOOP_RS_RECORDING)
                rec_end(m, s);
            stop_lane(m, l, 0);                         /* (kept at the bar, not playing) */
        } else if (rs) {
            rec_cancel(m, s);
            if (pl >= 0 || lane_next(m, l) >= 0)
                stop_lane(m, l, 0);
        } else if (pl >= 0 || (lane_next(m, l) >= 0 && lane_next(m, l) != STOP)) {
            to_dub_off(m, l);
            stop_lane(m, l, lane_next(m, l) == STOP);   /* (again while it waits: now) */
        } else {
            to_say(m, l, "Nothing"), to_ic(m, l, TI_NOTHING, 0), to_flash(m, l, TF_NOTHING);
            break;
        }
        to_say(m, l, "Stop"), to_ic(m, l, TI_STOP, 0);
        break;
    case 2:                                             /* Replace (hf_steplooper_10: exactly the loop's bars, then it
                                                         * ends by itself and plays: its length never changes by
                                                         * accident) */
        if (rs)
            break;
        c = pl >= 0 ? l * SCENES + pl : to_loop(m, l);
        if (c < 0)
            c = s;
        if (c < 0)
            break;
        to_rec(m, l, c, has_loop(CSL(m, c)) ? bars_of_len(CSL(m, c)) : 0);
        to_say(m, l, "Replace"), to_ic(m, l, TI_RPL, 1);
        break;
    default: {                                          /* Next (again: on from the slot it picked) */
        const int lp = pl >= 0 || rs ? s : to_loop(m, l), s0 = ns >= 0 ? ns : lp >= 0 ? lp : s >= 0 ? s : l * SCENES;
        int j;
        for (j = 1; j <= SCENES; j++) {
            c = l * SCENES + (scene_of(s0) + j) % SCENES;
            if (!has_loop(CSL(m, c)) && !rec_state(m, c)) {
                char w[12];
                to_point(m, c);
                snprintf(w, sizeof w, "> %d-%d", l + 1, scene_of(c) + 1);
                to_say(m, l, w), to_ic(m, l, TI_NEXT, 0);
                break;
            }
        }
        if (j > SCENES)                                 /* (hf_steplooper_11) a full lane: nothing; its keys flash */
            to_say(m, l, "Full"), to_ic(m, l, TI_FULL, 0), to_flash(m, l, TF_FULL);
        break;
    }
    }
    touched(m);
}
/* key 1 held: a take goes, an overdub on goes (once its file is made), else the lane's Undo / Redo */
static void to_hold_undo(rfm_move_t *m, int l)
{
    rfm_move_loop_t *t = LP(m);
    const int s = to_slot(m, l), rs = s >= 0 ? rec_state(m, s) : 0;
    const uint32_t lane = 0xFFu << (l * SCENES);
    if (rs == RFM_MOVE_LOOP_RS_ARMED || rs == RFM_MOVE_LOOP_RS_RECORDING)
        rec_cancel(m, s), to_say(m, l, "Cancelled"), to_ic(m, l, TI_CANCEL, 0);
    else if (rs)
        return;
    else if (t->to_dub[l] || (t->dubq & lane)) {
        const int waits = t->to_dubw == l + 1;
        to_dub_off(m, l);
        if (!waits || (t->dubq & lane))
            t->to_uq |= (uint8_t)(1u << l);
        to_say(m, l, "Undo"), to_ic(m, l, TI_UNDO, 0);
    } else if (!lane_undo(m, l))
        to_say(m, l, "Nothing"), to_ic(m, l, TI_NOTHING, 0), to_flash(m, l, TF_NOTHING);
    touched(m);
}
static int to_clears(const rfm_move_t *m, int l)        /* the slot key 2's hold clears, -1 none */
{
    const int s = to_slot(m, l);
    if (s >= 0 && rec_state(m, s))
        return s;
    return lane_play(m, l) >= 0 ? l * SCENES + lane_play(m, l) : to_loop(m, l);
}
static void to_hold_clear(rfm_move_t *m, int l)
{
    rfm_move_loop_t *t = LP(m);
    const int c = to_clears(m, l);
    if (c < 0) {
        to_say(m, l, "Nothing"), to_ic(m, l, TI_NOTHING, 0), to_flash(m, l, TF_NOTHING);
        touched(m);
        return;
    }
    if (rec_state(m, c))
        rec_cancel(m, c);
    else {
        if (t->to_dub[l] == c + 1) {                    /* (the host drops it with its loop) */
            if (t->to_dubw == l + 1)
                t->to_dubw = 0;
            t->to_dub[l] = 0;
        }
        t->to_uq &= (uint8_t)~(1u << l);
        slot_delete(m, c);
        t->msg_ms = 0;                                  /* (the icon says it) */
        to_point(m, c);
    }
    to_say(m, l, "Clear"), to_ic(m, l, TI_CLEAR, 0);
    touched(m);
}
/* (hf_steplooper_5) the keys' timed part: key 1 or 2 held long enough acts then (its release does nothing), unless the
 * volume knob was used meanwhile */
static void to_poll(rfm_move_t *m)
{
    rfm_move_loop_t *t = LP(m);
    int i;
    if (!t->to_down || !rfmv_loop_to_steps(m))
        return;
    for (i = 0; i < 16; i++) {
        const uint16_t b = (uint16_t)(1u << i);
        if (i % 4 > 1 || !(t->to_down & b) || ((t->to_used | t->to_held) & b) ||
            now(m) - t->to_pms[i] < (i % 4 ? RFM_MOVE_LOOP_CLEAR_MS : RFM_MOVE_LOOP_UNDO_MS))
            continue;
        t->to_held |= b;
        if (i % 4)
            to_hold_clear(m, i / 4);
        else
            to_hold_undo(m, i / 4);
    }
}
int rfmv_loop_to_input(rfm_move_t *m, const mr_event_t *ev)
{
    rfm_move_loop_t *t = LP(m);
    const int i = ev->index;
    if (!rfmv_loop_cap(m))
        return 0;
    if (ev->type == MR_EV_STEP && !ev->value && i >= 0 && i < 16 && (t->to_down >> i & 1)) {
        const uint16_t b = (uint16_t)(1u << i);
        t->to_down &= (uint16_t)~b;
        if (!t->to_down)
            t->to_lvl = 0;
        if (!((t->to_used | t->to_held) & b) && rfmv_loop_to_steps(m)) {   /* (hf_steplooper_5: the key's job at its
                                                         * release, quantized from its press) */
            const uint32_t ago = now(m) - t->to_pms[i];
            t->act_ago = (uint16_t)(ago > 60000u ? 60000u : ago);
            to_key(m, i);
            t->act_ago = 0;
        }
        t->to_used &= (uint16_t)~b, t->to_held &= (uint16_t)~b;
        return 1;                                       /* (a key the takeover took: its release too) */
    }
    if (!rfmv_loop_to_steps(m))
        return 0;
    if (ev->type == MR_EV_STEP && ev->value && i >= 0 && i < 16) {
        if ((m->seq.mods & SEQ_M_SHIFT) || m->track_held)
            return 0;                                   /* (the shortcuts) */
        if (rfmv_loop_active(m) && (m->seq.mods & (SEQ_M_COPY | SEQ_M_DELETE)))
            return 0;                                   /* (the Looper view's Copy, Delete held: the pads') */
        t->to_down |= (uint16_t)(1u << i);              /* (R2: nothing acts at the press; the key lights white) */
        t->to_used &= (uint16_t)~(1u << i), t->to_held &= (uint16_t)~(1u << i);
        t->to_pms[i] = now(m);
        touched(m);
        return 1;
    }
    if (t->to_down && ((ev->type == MR_EV_KNOB && i == 8) || (ev->type == MR_EV_TOUCH && i == 8))) {
        int l;                                          /* a group key held + the volume knob: the lane's level */
        for (l = 0; l < LANES && !(t->to_down >> (4 * l) & 15); l++) {}
        if (l < LANES) {
            t->to_lvl = (uint8_t)(l + 1);
            t->to_used |= t->to_down;                   /* (hf_steplooper_5: the keys held do nothing) */
            if (ev->type == MR_EV_KNOB && ev->value)
                level_set(m, KL_LVL0 + l, rfmv_lvl_step(t->lane[l][RFM_MOVE_LOOP_L_LEVEL], ev->value));
            t->to_ms = now(m) ? now(m) : 1;
            touched(m);
            return 1;
        }
    }
    return 0;
}
void rfmv_loop_to_leds(const rfm_move_t *m, rgb_t c[L_WHITE0])
{
    const rfm_move_loop_t *t = &m->loop;
    int l, k;
    if (!rfmv_loop_to_steps(m) || (m->seq.mods & SEQ_M_SHIFT) || m->track_held)
        return;                                         /* (Shift, a Track held: the shortcuts' lights) */
    if (rfmv_loop_active(m) && ((m->seq.mods & SEQ_M_COPY) || cin_beat(m) >= 0))
        return;                                         /* (the Looper view's count-in) */
    for (l = 0; l < LANES; l++) {
        const rgb_t lc = lane_rgb(l);
        const int s = to_slot(m, l), rs = s >= 0 ? rec_state(m, s) : 0, pl = lane_play(m, l), nx = lane_next(m, l);
        const uint32_t fl = t->to_fl[l] && now(m) - t->to_fl_ms[l] < TO_FL_MS ? now(m) - t->to_fl_ms[l] : 0xFFFFFFFFu;
        int any = 0, j;
        rgb_t v[4];
        for (j = l * SCENES; j < (l + 1) * SCENES; j++)
            any |= has_loop(CSL(m, j));
        for (k = 0; k < 4; k++)
            v[k] = any ? sc(lc, 40) : sc(lc, 8);        /* (a loop stopped: dim; empty: very dim) */
        if (rs == RFM_MOVE_LOOP_RS_ARMED) {
            for (k = 0; k < 4; k++)
                v[k] = blink(m, 500) ? lc : sc(lc, 20);
            v[0] = blink(m, 500) ? RFMV_RED : sc(RFMV_RED, 30);
        } else if (rs == RFM_MOVE_LOOP_RS_ENDING) {     /* (hf_steplooper_12) ending at the bar (another lane's Rec,
                                                         * its own pedal): its keys in its colour, about to loop */
            for (k = 0; k < 4; k++)
                v[k] = blink(m, 200) ? lc : sc(RFMV_RED, 60);
        } else if (rs) {                                /* recording: the bars as red keys, the one now blinking;
                                                         * (hf_steplooper_14) past 4 bars all four stay red, the bar
                                                         * now's key blinking */
            int bar = 1, i2;
            for (i2 = 0; i2 < 2 && t->st_ok; i2++)
                if (t->st.rec[i2].slot == s && t->st.rec[i2].bar)
                    bar = t->st.rec[i2].bar;
            for (k = 0; k < 4; k++) {
                const int cur = k == (bar - 1) % 4, done = bar > 4 || k < (bar - 1) % 4;
                v[k] = cur ? (blink(m, 200) ? RFMV_RED : sc(RFMV_RED, 40)) : done ? sc(RFMV_RED, 90) : sc(lc, 20);
            }
        } else if (pl >= 0 && running(m)) {             /* playing: a key a quarter of its loop, the one now bright */
            const int at = t->st_ok ? t->st.lane[l].pos * 4 / 65536 : 0;
            const int wait = nx >= 0 && nx != pl;
            for (k = 0; k < 4; k++)                     /* (2026-11-29: an overdub: red, the playhead through it) */
                v[k] = t->to_dub[l] ? sc(RFMV_RED, 115) : sc(lc, 50);
            v[at & 3] = wait && !t->to_dub[l] ? (blink(m, 400) ? lc : sc(lc, 60)) : lc;
        } else if (nx >= 0 && nx != STOP) {             /* waiting to start */
            for (k = 0; k < 4; k++)
                v[k] = blink(m, 400) ? lc : sc(lc, 30);
        }
        if (any && to_nslot(m, l) >= 0)                 /* (Next: key 1 records there, a slow red pulse) */
            v[0] = blink(m, 1000) ? sc(RFMV_RED, 140) : sc(RFMV_RED, 30);
        if (s >= 0 && t->tlong[s] && !rs && blink(m, 1000) && !(pl >= 0 && running(m)))
            v[0] = sc(RFMV_RED, 120);                   /* (hf_steplooper_15: its loop past the limit: key 1 pulses) */
        if (fl != 0xFFFFFFFFu) {                        /* (a flash: Full white, a blocked Dub key 1 red, Too Long
                                                         * all red twice, Nothing key 1 dim) */
            const int on = fl % 300u < 150u;
            if (t->to_fl[l] == TF_FULL)
                for (k = 0; k < 4; k++)
                    v[k] = fl < 250u ? RFMV_WHITE : v[k];
            else if (t->to_fl[l] == TF_BLOCK)
                v[0] = on ? RFMV_RED : sc(RFMV_RED, 30);
            else if (t->to_fl[l] == TF_LONG)
                for (k = 0; k < 4; k++)
                    v[k] = on ? RFMV_RED : RFMV_OFF;
            else if (fl < 250u)
                v[0] = sc(RFMV_WHITE, 90);
        }
        for (k = 0; k < 4; k++)
            c[L_STEP0 + 4 * l + k] = (t->to_down >> (4 * l + k) & 1) ? RFMV_WHITE : v[k];
        j = 4 * l + 1;                                  /* (key 2 held: the group fills red, full it clears) */
        if ((t->to_down >> j & 1) && !((t->to_used | t->to_held) >> j & 1) && to_clears(m, l) >= 0 &&
            now(m) - t->to_pms[j] >= RFM_MOVE_SEQ_HOLD_MS)
            for (k = 0; k < 4 && k <= (int)((now(m) - t->to_pms[j]) * 4u / RFM_MOVE_LOOP_CLEAR_MS); k++)
                c[L_STEP0 + 4 * l + k] = RFMV_RED;
    }
}
/* ---- (2026-11-29, the owner's: "we need some more feedback ... about what each key is doing, and when we are
 * recording ... maybe the popup should stay on when recording. And it's also not very obvious if you're overdubbing
 * verses just playing", their pick: AbletonMove/loopkeys-design-r1 A, "when recording, it stays on screen but only
 * takes up a small amount of space at top") a lane's state, in one place: the panel (rows 0..30: the state, then what a
 * tap of each key does now) while a key is held and 2 s after, then, while a lane waits, records or overdubs, the
 * strip (rows 0..9) over any view. A solid band with a disc: recording; two discs: overdubbing */
enum { LS_EMPTY, LS_WAIT, LS_REC, LS_DUB, LS_NEXT, LS_PLAY, LS_STOPPING, LS_STOP };
static const char *const LS_W[] = { "EMPTY", "WAIT", "REC", "DUB", "NEXT", "PLAY", "STOP", "STOP" };
#define PANEL_H 31
#define STRIP_H 10
static int lane_st(const rfm_move_t *m, int l, int next)   /* (next: Next's pick is a state; the strip's not) */
{
    const int s = to_slot(m, l), rs = s >= 0 ? rec_state(m, s) : 0;
    if (rs)
        return rs == RFM_MOVE_LOOP_RS_ARMED ? LS_WAIT : LS_REC;
    if (m->loop.to_dub[l] && lane_live(m, l) && !next)
        return LS_DUB;
    if (next && to_nslot(m, l) >= 0)
        return LS_NEXT;
    if (m->loop.to_dub[l] && lane_live(m, l))
        return LS_DUB;
    if (lane_live(m, l))
        return LS_PLAY;
    if (lane_play(m, l) >= 0 && running(m))
        return LS_STOPPING;
    return lane_play(m, l) >= 0 || to_loop(m, l) >= 0 ? LS_STOP : LS_EMPTY;
}
/* its bar ("2/4", Open: "2") and how far along the take, the loop or the wait for the bar is, 0..128 */
static int lane_bar(const rfm_move_t *m, int l, int st, char *o, int cap)
{
    const rfm_move_loop_t *t = &m->loop;
    int i;
    o[0] = 0;
    if (!t->st_ok)
        return 0;
    if (st == LS_REC)
        for (i = 0; i < 2; i++)
            if (t->st.rec[i].slot >= 0 && lane_of(t->st.rec[i].slot) == l && t->st.rec[i].state >= RFM_MOVE_LOOP_RS_RECORDING) {
                const int b = t->st.rec[i].bar ? t->st.rec[i].bar : 1, n = t->st.rec[i].bars;
                const int in = clampi(t->st.npk, 0, RFM_MOVE_LOOP_RPEAKS);
                snprintf(o, (size_t)cap, n ? "%d/%d" : "%d", b, n);
                return clampi(((n ? (b - 1) * RFM_MOVE_LOOP_RPEAKS : 0) + in) * 128 / (RFM_MOVE_LOOP_RPEAKS * (n ? n : 1)), 0, 128);
            }
    if (st == LS_WAIT)
        return running(m) ? (clampi(t->st.beat, 0, 3) + 1) * 32 : 0;
    if ((st == LS_DUB || st == LS_PLAY || st == LS_STOPPING) && lane_play(m, l) >= 0) {
        const int n = bars_of_len(CSL(m, l * SCENES + lane_play(m, l))), pos = t->st.lane[l].pos;
        snprintf(o, (size_t)cap, "%d/%d", pos * n / 65536 + 1, n);
        return pos * 128 / 65536;
    }
    if (st == LS_NEXT)
        snprintf(o, (size_t)cap, "%d", scene_of(to_nslot(m, l)) + 1);
    return 0;
}
static void disc(mr_canvas_t *cv, int cx, int cy, int r, int full, int v)
{
    int x, y;
    for (y = -r; y <= r; y++)
        for (x = -r; x <= r; x++)
            if (x * x + y * y <= r * r + 1 && (full || x * x + y * y >= (r - 1) * (r - 1)))
                v2_px(cv, cx + x, cy + y, v);
}
/* a state's own shape, h high (11 the panel's, 7 the strip's); its width */
static int st_mark(const rfm_move_t *m, mr_canvas_t *cv, int st, int x, int y, int h, int v)
{
    const int r = h / 2, q = h > 7 ? 4 : 3, c = y + r;
    int i, d;
    switch (st) {
    case LS_REC:
        if (blink(m, 500))
            disc(cv, x + r, c, r, 1, v);
        else
            disc(cv, x + r, c, r, 0, v);
        return h;
    case LS_WAIT:
        if (blink(m, 500))
            disc(cv, x + r, c, r, 0, v);
        return h;
    case LS_DUB: disc(cv, x + q, c, q, 0, v), disc(cv, x + 2 * q, c, q, 1, v); return 3 * q + 1;
    case LS_NEXT:
        for (d = 0; d < 2; d++)
            for (i = 0; i < h; i++)
                v2_R(cv, x + d * (r + 1), y + i, 1 + (i < h - 1 - i ? i : h - 1 - i), 1, v);
        return 2 * r + 2;
    case LS_PLAY:
        for (i = 0; i < h; i++)
            v2_R(cv, x + 1, y + i, 1 + 2 * (i < h - 1 - i ? i : h - 1 - i), 1, v);
        return h;
    case LS_STOP: v2_R(cv, x + 1, y + 1, h - 2, h - 2, v); return h;
    case LS_STOPPING:
        if (blink(m, 400))
            v2_R(cv, x + 1, y + 1, h - 2, h - 2, v);
        return h;
    default: v2_O(cv, x + 1, y + 1, h - 2, h - 2, v); return h;
    }
}
/* what a tap of key k does now, as to_key does it ("": nothing) */
static const char *key_word(const rfm_move_t *m, int l, int k)
{
    const int s = to_slot(m, l), rs = s >= 0 ? rec_state(m, s) : 0, pl = lane_play(m, l), nx = lane_next(m, l);
    int c;
    switch (k) {
    case 0:
        if (to_nslot(m, l) < 0 && (rs == RFM_MOVE_LOOP_RS_ENDING || (!rs && s < 0 && pl < 0 && to_loop(m, l) < 0)))
            return "";
        switch (to_job1(m, l)) {
        case TI_REC: return "Rec";
        case TI_CANCEL: return "Cancel";
        case TI_DUBON: return "Dub";
        default: return "Play";
        }
    case 1: return rs || (pl >= 0 && nx != STOP) || (nx >= 0 && nx != STOP) ? "Stop" : pl >= 0 ? "Now" : "";
    case 2:
        if (rs)
            return "";
        c = pl >= 0 ? l * SCENES + pl : to_loop(m, l) >= 0 ? to_loop(m, l) : s;
        return c < 0 ? "" : has_loop(CSL(m, c)) ? "Repl" : "Rec";
    default:
        for (c = l * SCENES; c < (l + 1) * SCENES; c++)
            if (!has_loop(CSL(m, c)) && !rec_state(m, c))
                return "Next";
        return "";
    }
}
/* what just happened that the state does not say (an undo, a full lane ..): its word, its icon */
static const char *ev_word(const rfm_move_t *m, int l, int *icn)
{
    const rfm_move_loop_t *t = &m->loop;
    const int k = t->to_ev[1][0] == l + 1 ? 1 : 0;
    if (!t->to_ms || now(m) - t->to_ms >= TO_OVL_MS || t->to_ev[k][0] != l + 1)
        return NULL;
    *icn = t->to_ev[k][1];
    switch (*icn) {
    case TI_FULL: return "FULL";
    case TI_BLOCK: return "BLOCKED";
    case TI_LONG: return "TOO LONG";
    case TI_CANCEL: return "CANCEL";
    case TI_NOTHING: return "NOTHING";
    case TI_UNDO: return "UNDO";
    case TI_REDO: return "REDO";
    case TI_CLEAR: return "CLEAR";
    default: return NULL;
    }
}
static void pan_src(const rfm_move_t *m, mr_canvas_t *cv, int l, int x)   /* (hf_looper_6) what it will record */
{
    const int src = m->loop.lane[l][RFM_MOVE_LOOP_L_SOURCE], r = src_res(m, src);
    char g[4];
    ic(cv, I_SRC, x, 2, 1);
    if (src == RFM_MOVE_LOOP_SRC_INPUT) {
        ic(cv, I_IN, x + 15, 2, 1);
        return;
    }
    snprintf(g, sizeof g, "%s", r == RFM_MOVE_LOOP_SRC_KIT ? "K" : r == RFM_MOVE_LOOP_SRC_MIX ? "M" : r == RFM_MOVE_LOOP_SRC_LOOPS ? "L" : "");
    if (!g[0])
        snprintf(g, sizeof g, "%d", r == RFM_MOVE_LOOP_SRC_PLAYED ? m->fw.active % 3 + 1 : r - RFM_MOVE_LOOP_SRC_TRACK1 + 1);
    v2_T(cv, x + 15, 1, g, 2, 1);
}
static void panel(const rfm_move_t *m, mr_canvas_t *cv, int l)
{
    const rfm_move_loop_t *t = &m->loop;
    const int st = lane_st(m, l, 1), band = st == LS_REC || st == LS_DUB;
    int k, pos, icn = 0, x, ink = !band;
    const char *ev = ev_word(m, l, &icn);
    char b[12], n[4];
    pos = lane_bar(m, l, st, b, sizeof b);
    if (ev)
        ink = 1, b[0] = 0;
    else if (band)
        v2_R(cv, 0, 0, 128, 16, 1);
    snprintf(n, sizeof n, "%d", l + 1);
    v2_R(cv, 1, 0, 14, 16, ink);
    v2_T(cv, 3, 1, n, 2, !ink);
    if (ev)
        ic(cv, TI_IC[icn], 18, 2, 1);
    else
        st_mark(m, cv, st, 18, 2, 11, ink);
    x = v2_T(cv, 33, 1, ev ? ev : LS_W[st], 2, ink);
    if (!ev && st == LS_WAIT)
        pan_src(m, cv, l, 100);
    if (b[0] && x + v2_tw(b, 2) > 127 && strchr(b, '/'))   /* ("12/16" beside PLAY: the bar alone) */
        *strchr(b, '/') = 0;
    if (b[0])
        v2_T(cv, 127 - v2_tw(b, 2), 1, b, 2, ink);
    v2_R(cv, 0, 16, pos, 1, 1);
    for (k = 0; k < 4; k++) {
        const int bx = k * 32, i = 4 * l + k, dn = (t->to_down >> i & 1) && !((t->to_used | t->to_held) >> i & 1);
        const uint32_t el = dn ? now(m) - t->to_pms[i] : 0, all = k ? RFM_MOVE_LOOP_CLEAR_MS : RFM_MOVE_LOOP_UNDO_MS;
        const int hold = dn && k < 2 && el >= RFM_MOVE_SEQ_HOLD_MS &&
                         (k ? to_clears(m, l) >= 0 : t->to_us[l] || t->to_dub[l] || st == LS_REC || st == LS_WAIT);
        const char *w = hold ? (k ? "Clear" : t->to_ur[l] && !t->to_dub[l] && st != LS_REC && st != LS_WAIT ? "Redo" : "Undo")
                             : key_word(m, l, k);
        const int wide = !hold && !strcmp(w, "Cancel");   /* (keys 1 and 2 both cancel a take that waits) */
        const int bw = wide ? 63 : 31, solid = dn && !hold;
        if (!w[0]) {
            v2_dotH(cv, bx + 10, 23, 11);
            continue;
        }
        if (solid || (st == LS_NEXT && !k && !hold && !ev))   /* (pressed; Next's: key 1 records there) */
            v2_R(cv, bx, 18, bw, 11, 1);
        else
            v2_O(cv, bx, 18, bw, 11, 1);
        v2_TC(cv, bx + bw / 2, 20, w, 1, !(solid || (st == LS_NEXT && !k && !hold && !ev)));
        if (hold)
            v2_XR(cv, bx + 1, 19, (int)(el >= all ? (uint32_t)(bw - 2) : el * (uint32_t)(bw - 2) / all), 9);
        k += wide;
    }
    v2_R(cv, 0, 30, 128, 1, 1);
}
/* the lanes the strip shows, the one recording first (at most two): what records, waits or overdubs */
static int strip_lanes(const rfm_move_t *m, int8_t o[2])
{
    static const uint8_t ORD[3] = { LS_REC, LS_DUB, LS_WAIT };
    int l, k, n = 0;
    for (k = 0; k < 3; k++)
        for (l = 0; l < LANES; l++)
            if (n < 2 && lane_st(m, l, 0) == ORD[k]) {
                if (o)
                    o[n] = (int8_t)l;
                n++;
            }
    return n;
}
static int strip(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_t *t = &m->loop;
    int8_t ln[2];
    const int n = strip_lanes(m, ln);
    int k;
    if (!n || (rfmv_loop_shown(m) && rec_any(m) >= 0) || t->kn_dn || (t->kn_ms && now(m) - t->kn_ms < RFM_MOVE_POPUP_MS))
        return 0;                                       /* (the Looper view's own recording screen; a knob in use:
                                                         * its popup whole, the steps still red) */
    mr_gfx_clear(cv, 0);
    for (k = 0; k < n; k++) {
        const int w = n > 1 ? 63 : 128, x0 = k * 65, st = lane_st(m, ln[k], 0), band = st != LS_WAIT;
        char b[12], d[4];
        const int pos = lane_bar(m, ln[k], st, b, sizeof b);
        int x;
        if (band)
            v2_R(cv, x0, 0, w, 9, 1);
        snprintf(d, sizeof d, "%d", ln[k] + 1);
        v2_R(cv, x0 + 1, 0, 7, 9, !band);
        v2_T(cv, x0 + 2, 1, d, 1, band);
        st_mark(m, cv, st, x0 + 11, 1, 7, !band);
        x = v2_T(cv, x0 + 25, 1, LS_W[st], 1, !band);
        if (b[0] && x + v2_tw(b, 1) > x0 + w - 1 && strchr(b, '/'))
            *strchr(b, '/') = 0;
        if (b[0])
            v2_T(cv, x0 + w - 1 - v2_tw(b, 1), 1, b, 1, !band);
        v2_R(cv, x0, 9, pos * w / 128, 1, 1);
    }
    return STRIP_H;
}
void rfmv_loop_kn(rfm_move_t *m, const mr_event_t *ev)
{
    rfm_move_loop_t *t = LP(m);
    if ((ev->type != MR_EV_KNOB && ev->type != MR_EV_TOUCH) || ev->index < 0 || ev->index > 8)
        return;                                         /* (the knobs and the volume knob, not the jog) */
    if (ev->type == MR_EV_TOUCH)
        t->kn_dn = (uint16_t)(ev->value ? t->kn_dn | 1u << ev->index : t->kn_dn & ~(1u << ev->index));
    t->kn_ms = now(m) ? now(m) : 1;
}
/* its card on toggle (the keys' jobs in four boxes), a lane's level, the panel or the strip: the rows it takes */
int rfmv_loop_to_screen(const rfm_move_t *m, mr_canvas_t *cv)
{
    const rfm_move_loop_t *t = &m->loop;
    int k, l;
    if (!rfmv_loop_cap(m))
        return 0;
    if (t->card_ms && now(m) - t->card_ms < TO_CARD_MS) {
        mr_gfx_clear(cv, 0);
        v2_TC(cv, 64, 2, t->to_on ? "Step Looper On" : "Step Looper Off", v2_tw("Step Looper Off", 2) <= 128 ? 2 : 1, 1);
        if (t->to_on)
            for (k = 0; k < 4; k++) {                   /* (a group's four keys: a tap's icons, under a bar a hold's) */
                static const uint8_t J[4][3] = { { TI_REC, TI_PLAY, TI_UNDO }, { TI_STOP, 0, TI_CLEAR }, { TI_RPL, 0, 0 },
                                                 { TI_NEXT, 0, 0 } };
                const int x = k * 32;
                v2_O(cv, x, 18, 31, 46, 1);
                if (J[k][1])
                    ic(cv, TI_IC[J[k][0]], x + 3, 25, 1), ic(cv, TI_IC[J[k][1]], x + 17, 25, 1);
                else
                    ic2(cv, TI_IC[J[k][0]], x + 5, 20, 1);
                if (J[k][2])
                    v2_R(cv, x + 5, 46, 21, 2, 1), ic(cv, TI_IC[J[k][2]], x + 10, 50, 1);
            }
        else
            v2_TC(cv, 64, 30, "Steps: sequencer", 1, 1);
        return 64;
    }
    if (!rfmv_loop_to_steps(m))
        return strip(m, cv);
    for (l = 0; l < LANES && !(t->to_down >> (4 * l) & 15); l++) {}
    if (l < LANES && t->to_lvl) {                       /* (the lane's level) */
        mr_gfx_clear(cv, 0);
        level_screen(m, cv, KL_LVL0 + t->to_lvl - 1);
        return 64;
    }
    if (l >= LANES && t->to_ms && now(m) - t->to_ms < TO_OVL_MS)   /* (a key just used: its lane 2 s longer) */
        l = t->to_ev[1][0] ? t->to_ev[1][0] - 1 : t->to_ev[0][0] ? t->to_ev[0][0] - 1 : LANES;
    if (l < LANES) {
        mr_gfx_clear(cv, 0);
        panel(m, cv, l);
        return PANEL_H;
    }
    return strip(m, cv);
}
int rfmv_loop_to_timed(const rfm_move_t *m)
{
    const rfm_move_loop_t *t = &m->loop;
    int l;
    if (!rfmv_loop_cap(m))
        return 0;
    if ((t->card_ms && now(m) - t->card_ms < TO_CARD_MS + 100) || (t->to_ms && now(m) - t->to_ms < TO_OVL_MS + 100))
        return 1;
    for (l = 0; l < LANES; l++)
        if (t->to_fl[l] && now(m) - t->to_fl_ms[l] < TO_FL_MS + 100)
            return 1;
    if (strip_lanes(m, NULL))                           /* (the recording strip: in every view) */
        return 1;
    if (!rfmv_loop_to_steps(m))
        return 0;
    if (t->to_down)                                     /* (a key held: its hold's bar) */
        return 1;
    for (l = 0; l < LANES; l++)
        if (lane_next(m, l) >= 0 || (lane_play(m, l) >= 0 && running(m)))
            return 1;
    return 0;
}
