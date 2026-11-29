/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 RemoteFM1 contributors */
/* rfm_move's sequencer: the data (sorted note and lock arrays, clip lengths, tracks), the undo journal, the
 * clipboard, the clock (internal, or the firmware's MIDI clock) and the engine that plays the clips. Portable C99,
 * no allocation: everything is in rfm_move_t.seq. README.md, "Sequencer", has the decisions.
 *
 * Time: a tick is 1/24 of a step (96 PPQN). `tl` counts every tick the clock gives (playing or not); `T` is the
 * song position while playing. A note sits at step*24 + micro in its clip; a clip of len steps loops every
 * len*24 ticks from its start t0. */
#include <stdio.h>
#include <string.h>

#include "move_int.h"

#define TPS RFM_MOVE_SEQ_TPS
#define BAR RFM_MOVE_SEQ_BAR
#define clampi rfmv_clampi

/* ================================================================ the data === */
static uint32_t nkey(int clip, int step, int note) { return (uint32_t)clip << 16 | (uint32_t)step << 8 | (uint32_t)note; }
static uint32_t note_key(const rfm_move_note_t *n) { return nkey(n->clip, n->step, n->note); }
static uint32_t lock_key(const rfm_move_lock_t *l) { return nkey(l->clip, l->step, l->cc); }

/* the first note whose key is >= key */
static int note_lower(const rfm_move_seq_t *q, uint32_t key)
{
    int lo = 0, hi = q->nnotes;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (note_key(&q->notes[mid]) < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}
static int lock_lower(const rfm_move_seq_t *q, uint32_t key)
{
    int lo = 0, hi = q->nlocks;
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (lock_key(&q->locks[mid]) < key)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

int rfmv_seq_range(const rfm_move_t *m, int clip, int step, int *lo)
{
    *lo = note_lower(&m->seq, nkey(clip, step, 0));
    return note_lower(&m->seq, nkey(clip, step, 0) + 256);
}
int rfmv_seq_clip_range(const rfm_move_t *m, int clip, int *lo)
{
    *lo = note_lower(&m->seq, nkey(clip, 0, 0));
    return note_lower(&m->seq, nkey(clip + 1, 0, 0));
}
int rfmv_seq_lock_range(const rfm_move_t *m, int clip, int step, int *lo)
{
    *lo = lock_lower(&m->seq, nkey(clip, step, 0));
    return lock_lower(&m->seq, nkey(clip, step, 0) + 256);
}
int rfmv_seq_clip_lock_range(const rfm_move_t *m, int clip, int *lo)
{
    *lo = lock_lower(&m->seq, nkey(clip, 0, 0));
    return lock_lower(&m->seq, nkey(clip + 1, 0, 0));
}
int rfmv_seq_find(const rfm_move_t *m, int clip, int step, int note)
{
    const uint32_t k = nkey(clip, step, note);
    const int i = note_lower(&m->seq, k);
    return i < m->seq.nnotes && note_key(&m->seq.notes[i]) == k ? i : -1;
}
int rfmv_seq_lock_get(const rfm_move_t *m, int clip, int step, int cc)
{
    const uint32_t k = nkey(clip, step, cc);
    const int i = lock_lower(&m->seq, k);
    return i < m->seq.nlocks && lock_key(&m->seq.locks[i]) == k ? m->seq.locks[i].val : -1;
}
int rfmv_seq_clip_used(const rfm_move_t *m, int clip)
{
    int lo, hi = rfmv_seq_clip_range(m, clip, &lo), llo, lhi = rfmv_seq_clip_lock_range(m, clip, &llo);
    return hi > lo || lhi > llo;
}
int rfmv_seq_clip_has(const rfm_move_t *m, int clip)
{
    return (m->seq.made[clip >> 3] >> (clip & 7) & 1) || rfmv_seq_clip_used(m, clip);
}
static void jot(rfm_move_t *m, int type, const rfm_move_note_t *n, int old, int nu);
void rfmv_seq_clip_make(rfm_move_t *m, int clip, int on)
{
    const uint8_t b = (uint8_t)(1u << (clip & 7));
    if (on != !!(m->seq.made[clip >> 3] & b)) {
        rfm_move_note_t n;
        m->seq.made[clip >> 3] = (uint8_t)(on ? m->seq.made[clip >> 3] | b : m->seq.made[clip >> 3] & ~b);
        memset(&n, 0, sizeof n);                        /* (0.12.0: journaled: an undone paste or delete leaves the slot
                                                         * as it was, not a clip with no notes) */
        n.clip = (uint8_t)clip;
        jot(m, OP_MADE, &n, !on, !!on);
    }
}
int rfmv_seq_loop_lo(const rfm_move_t *m, int clip) { return m->seq.lstart[clip]; }
int rfmv_seq_loop_hi(const rfm_move_t *m, int clip)
{
    const int h = m->seq.lstart[clip] + m->seq.len[clip];
    return h > RFM_MOVE_SEQ_MAXLEN ? RFM_MOVE_SEQ_MAXLEN : h;
}
/* (0.14.0, the owner's: "Track settings needs more rates. Look at the rates we have available in Elasticat. I'd add a
 * separate parameter for doing straight, dotted, or triplet rates") the base rates: Elasticat's tempo-synced list
 * (1/32 .. 4BAR), each Straight, Dotted (x 3/2) or Triplet (x 2/3); was 1/32T .. 1/2 */
static const uint16_t RATE_TPS[RFM_MOVE_SEQ_RATES] = { 12, 24, 48, 96, 192, 384, 768, 1536 };
static const char *const RATE_NAMES[RFM_MOVE_SEQ_RATES] = { "1/32", "1/16", "1/8", "1/4", "1/2", "1 Bar", "2 Bars",
                                                            "4 Bars" };
static const char *const FEEL_NAMES[RFM_MOVE_FEELS] = { "Straight", "Dotted", "Triplet" };
int rfmv_seq_tps(int rate, int feel)
{
    const int t = RATE_TPS[rate >= 0 && rate < RFM_MOVE_SEQ_RATES ? rate : RFM_MOVE_SEQ_RATE_16];
    return feel == RFM_MOVE_FEEL_DOTTED ? t * 3 / 2 : feel == RFM_MOVE_FEEL_TRIPLET ? t * 2 / 3 : t;
}
const char *rfm_move_seq_rate_name(int rate) { return rate >= 0 && rate < RFM_MOVE_SEQ_RATES ? RATE_NAMES[rate] : "?"; }
const char *rfm_move_seq_feel_name(int feel) { return feel >= 0 && feel < RFM_MOVE_FEELS ? FEEL_NAMES[feel] : "?"; }
void rfmv_seq_rate_label(int rate, int feel, char *o, int cap)   /* "1/16", "1/8D", "1/16T", "1 Bar T" */
{
    const char *n = rfm_move_seq_rate_name(rate);
    snprintf(o, (size_t)cap, "%s%s%s", n, feel && strchr(n, ' ') ? " " : "",
             feel == RFM_MOVE_FEEL_DOTTED ? "D" : feel == RFM_MOVE_FEEL_TRIPLET ? "T" : "");
}
void rfmv_seq_feel_set(rfm_move_t *m, int track, int feel)
{
    rfm_move_track_t *t = &m->seq.tr[track];
    if (feel == t->feel)
        return;
    t->feel = (uint8_t)feel;
    t->next = -1, t->nrsrc = -1, t->nrleft = 0;        /* (the next step chosen again with it, at the step's end) */
}
/* ---- (0.14.0, the owner's: "add a layout for triplets which disables to 4th step in each group of 4 steps, So each
 * group is the 3 notes of a triplet") a Triplet track's step keys: in each group of four (absolute steps 4k .. 4k+3)
 * the fourth is dead: it takes no time, never plays, takes no input; what is stored there stays (back when the feel
 * changes). The clip keeps its 256 steps, 16 a page: a page holds 12 live steps. The engine counts time in live steps
 * (rfmv_seq_live_below, rfmv_seq_live_key); a straight track's are its steps */
int rfmv_seq_dead(const rfm_move_t *m, int track, int step)
{
    return m->seq.tr[track % RFM_MOVE_SEQ_TRACKS].feel == RFM_MOVE_FEEL_TRIPLET && (step & 3) == 3;
}
int rfmv_seq_live_below(int tri, int k) { return tri ? k - k / 4 : k; }   /* live steps in [0, k) */
int rfmv_seq_live_key(int tri, int i) { return tri ? i + i / 3 : i; }     /* the i-th live step */
/* the layout in a loop [lo, hi): a Triplet track's, unless the loop holds no live step (then its steps as they are,
 * the dead ones silent) */
static int tri_loop(const rfm_move_seq_t *q, int track, int lo, int hi)
{
    return q->tr[track].feel == RFM_MOVE_FEEL_TRIPLET && rfmv_seq_live_below(1, hi) > rfmv_seq_live_below(1, lo);
}
static int skip_dead(const rfm_move_seq_t *q, int track, int s, int dir, int lo, int hi, int *pass)   /* (s in [lo, hi)) */
{
    while (tri_loop(q, track, lo, hi) && (s & 3) == 3) {
        s += dir;
        if (s >= hi)
            s = lo, *pass += 1;
        else if (s < lo)
            s = hi - 1, *pass += 1;
    }
    return s;
}
int rfmv_seq_trig(const rfm_move_t *m, int clip, int step, int id) { return rfmv_seq_lock_get(m, clip, step, id); }

int rfmv_seq_track_used(const rfm_move_t *m, int track)
{
    int lo, hi, llo, lhi;
    lo = note_lower(&m->seq, nkey(SEQ_CLIP(track, 0), 0, 0));
    hi = note_lower(&m->seq, nkey(SEQ_CLIP(track + 1, 0), 0, 0));
    llo = lock_lower(&m->seq, nkey(SEQ_CLIP(track, 0), 0, 0));
    lhi = lock_lower(&m->seq, nkey(SEQ_CLIP(track + 1, 0), 0, 0));
    return hi > lo || lhi > llo;
}

/* raw edits (no journal): 0 done, -1 no room / nothing there */
static int raw_put(rfm_move_seq_t *q, const rfm_move_note_t *n)
{
    const uint32_t k = note_key(n);
    const int i = note_lower(q, k);
    if (i < q->nnotes && note_key(&q->notes[i]) == k) {
        q->notes[i] = *n;
        return 0;
    }
    if (q->nnotes >= RFM_MOVE_SEQ_NOTES)
        return -1;
    memmove(&q->notes[i + 1], &q->notes[i], (size_t)(q->nnotes - i) * sizeof q->notes[0]);
    q->notes[i] = *n;
    q->nnotes++;
    q->made[n->clip >> 3] = (uint8_t)(q->made[n->clip >> 3] | 1u << (n->clip & 7));   /* (a clip with notes is made) */
    return 0;
}
static int raw_del(rfm_move_seq_t *q, int clip, int step, int note)
{
    const uint32_t k = nkey(clip, step, note);
    const int i = note_lower(q, k);
    if (i >= q->nnotes || note_key(&q->notes[i]) != k)
        return -1;
    memmove(&q->notes[i], &q->notes[i + 1], (size_t)(q->nnotes - i - 1) * sizeof q->notes[0]);
    q->nnotes--;
    return 0;
}
static int raw_lock(rfm_move_seq_t *q, int clip, int step, int cc, int val)
{
    rfm_move_lock_t l;
    const uint32_t k = nkey(clip, step, cc);
    const int i = lock_lower(q, k);
    const int there = i < q->nlocks && lock_key(&q->locks[i]) == k;
    if (val < 0) {
        if (!there)
            return -1;
        memmove(&q->locks[i], &q->locks[i + 1], (size_t)(q->nlocks - i - 1) * sizeof q->locks[0]);
        q->nlocks--;
        return 0;
    }
    l.clip = (uint8_t)clip, l.step = (uint8_t)step, l.cc = (uint8_t)cc, l.val = (uint8_t)val;
    if (there) {
        q->locks[i] = l;
        return 0;
    }
    if (q->nlocks >= RFM_MOVE_SEQ_LOCKS)
        return -1;
    memmove(&q->locks[i + 1], &q->locks[i], (size_t)(q->nlocks - i) * sizeof q->locks[0]);
    q->locks[i] = l;
    q->nlocks++;
    return 0;
}

/* ================================================================ the journal === */
void rfmv_seq_group(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    if (++q->group == 0)
        q->group = 1;
}
void rfmv_seq_dirty(rfm_move_t *m)
{
    m->seq.dirty = 1;
    m->seq.dirty_us = m->seq.now_us;
}

static void jot(rfm_move_t *m, int type, const rfm_move_note_t *n, int old, int nu)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_op_t *o;
    rfmv_seq_dirty(m);
    if (q->broken && q->broken == q->group)
        return;                                         /* this group overflowed the journal: not undoable */
    q->utop = q->un;                                    /* a new edit: no redo */
    if (q->un >= RFM_MOVE_SEQ_UNDO) {                   /* full: the oldest group goes */
        const uint16_t g = q->ops[0].group;
        int i = 0;
        while (i < q->un && q->ops[i].group == g)
            i++;
        if (i >= q->un || g == q->group) {
            q->un = q->utop = 0;
            q->broken = q->group;
            return;
        }
        memmove(&q->ops[0], &q->ops[i], (size_t)(q->un - i) * sizeof q->ops[0]);
        q->un = (uint16_t)(q->un - i);
    }
    o = &q->ops[q->un++];
    memset(o, 0, sizeof *o);
    o->group = q->group, o->type = (uint8_t)type, o->old = (uint16_t)old, o->nu = (uint16_t)nu;
    if (n)
        o->n = *n;
    q->utop = q->un;
}

/* (2026-11-26) kw: a kit track's note under its pad's pitch (-32, rfm_move_kit_note), 0; 1: the note it replaces' */
int rfmv_seq_note_put_w(rfm_move_t *m, int clip, int step, int note, int vel, int len, int micro, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_note_t n;
    int i, lo, hi;
    if (clip < 0 || clip >= RFM_MOVE_SEQ_CLIPS || step < 0 || step >= RFM_MOVE_SEQ_MAXLEN || note < 0 || note > 127)
        return -1;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)clip, n.step = (uint8_t)step, n.note = (uint8_t)note, n.vel = (uint8_t)clampi(vel, 1, 127);
    n.micro = (int8_t)clampi(micro, -TPS / 2, TPS / 2 - 1);
    n.len = (uint16_t)clampi(len, 1, RFM_MOVE_SEQ_MAXLEN * TPS);
    i = rfmv_seq_find(m, clip, step, note);
    if (kw == 1)
        kw = i >= 0 ? q->notes[i].kw : 0;
    {
        const int tr = clip / RFM_MOVE_SEQ_SCENES;
        int semis;
        n.kw = (int8_t)(kw == -32 && tr >= RFM_MOVE_KIT_TRACK0 && tr < RFM_MOVE_KIT_TRACK0 + 4 &&
                        rfm_move_kit_pad_of(tr, note, &semis) >= 0 && semis + kw >= RFM_MOVE_KIT_SEMIS_LO && semis + kw < 0
                        ? -32 : 0);
    }
    if (i >= 0) {
        if (!memcmp(&q->notes[i], &n, sizeof n))
            return 0;
        jot(m, OP_NOTE_DEL, &q->notes[i], 0, 0);
    } else {
        hi = rfmv_seq_range(m, clip, step, &lo);
        if (hi - lo >= RFM_MOVE_SEQ_POLY || q->nnotes >= RFM_MOVE_SEQ_NOTES)
            return -1;
    }
    raw_put(q, &n);
    jot(m, OP_NOTE_ADD, &n, 0, 0);
    return 0;
}
int rfmv_seq_note_put(rfm_move_t *m, int clip, int step, int note, int vel, int len, int micro)
{
    return rfmv_seq_note_put_w(m, clip, step, note, vel, len, micro, 1);
}
int rfmv_seq_note_copy(rfm_move_t *m, int clip, int step, const rfm_move_note_t *n)
{
    return rfmv_seq_note_put_w(m, clip, step, n->note, n->vel, n->len, n->micro, n->kw);
}
int rfmv_seq_note_del(rfm_move_t *m, int clip, int step, int note)
{
    const int i = rfmv_seq_find(m, clip, step, note);
    rfm_move_note_t n;
    if (i < 0)
        return -1;
    n = m->seq.notes[i];
    raw_del(&m->seq, clip, step, note);
    jot(m, OP_NOTE_DEL, &n, 0, 0);
    return 0;
}
int rfmv_seq_lock_set(rfm_move_t *m, int clip, int step, int cc, int val)
{
    const int old = rfmv_seq_lock_get(m, clip, step, cc);
    rfm_move_note_t n;
    if (clip < 0 || clip >= RFM_MOVE_SEQ_CLIPS || step < 0 || step >= RFM_MOVE_SEQ_MAXLEN || cc < 0 ||
        (cc > RFM_MOVE_TRIG_LAST && (cc < RFM_MOVE_KIT_LOCK0 || cc > RFM_MOVE_KIT_LOCK_LAST)))
        return -1;                                      /* (round B: the kit pads' step locks too) */
    val = val < 0 ? -1 : clampi(val, 0, cc < 128 ? 127 : 254);   /* (255: SEQ_NOLOCK) */
    if (old == val)
        return 0;
    if (raw_lock(&m->seq, clip, step, cc, val) < 0)
        return -1;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)clip, n.step = (uint8_t)step, n.note = (uint8_t)cc;
    jot(m, OP_LOCK, &n, old < 0 ? SEQ_NOLOCK : old, val < 0 ? SEQ_NOLOCK : val);
    return 0;
}
void rfmv_seq_len_set(rfm_move_t *m, int clip, int len)
{
    rfm_move_note_t n;
    const int old = m->seq.len[clip];
    len = clampi(len, 1, RFM_MOVE_SEQ_MAXLEN - m->seq.lstart[clip]);
    if (old == len)
        return;
    m->seq.len[clip] = (uint16_t)len;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)clip;
    jot(m, OP_LEN, &n, old, len);
}
static void lstart_set(rfm_move_t *m, int clip, int lo)
{
    rfm_move_note_t n;
    const int old = m->seq.lstart[clip];
    lo = clampi(lo, 0, RFM_MOVE_SEQ_MAXLEN - 1);
    if (old == lo)
        return;
    m->seq.lstart[clip] = (uint8_t)lo;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)clip;
    jot(m, OP_LSTART, &n, old, lo);
}
void rfmv_seq_loop_set(rfm_move_t *m, int clip, int lo, int len)
{
    lo = clampi(lo, 0, RFM_MOVE_SEQ_MAXLEN - 1);
    len = clampi(len, 1, RFM_MOVE_SEQ_MAXLEN - lo);
    if (lo + m->seq.len[clip] > RFM_MOVE_SEQ_MAXLEN)   /* (the order keeps lstart + len in range) */
        rfmv_seq_len_set(m, clip, len), lstart_set(m, clip, lo);
    else
        lstart_set(m, clip, lo), rfmv_seq_len_set(m, clip, len);
}

/* (0.12.0) a clip's own launch settings (its launch, after its loop), journaled: one undo with its gesture */
void rfmv_seq_cset_set(rfm_move_t *m, int clip, int v)
{
    rfm_move_note_t n;
    const int old = m->seq.cset[clip];
    if (clip < 0 || clip >= RFM_MOVE_SEQ_CLIPS || old == (v & 0xFF))
        return;
    m->seq.cset[clip] = (uint8_t)v;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)clip;
    jot(m, OP_CSET, &n, old, v & 0xFF);
}
void rfmv_seq_step_clear(rfm_move_t *m, int clip, int step)
{
    int lo, hi = rfmv_seq_range(m, clip, step, &lo);
    while (hi-- > lo)
        rfmv_seq_note_del(m, clip, step, m->seq.notes[hi].note);
    hi = rfmv_seq_lock_range(m, clip, step, &lo);
    while (hi-- > lo)
        rfmv_seq_lock_set(m, clip, step, m->seq.locks[hi].cc, -1);
}
void rfmv_seq_clip_clear(rfm_move_t *m, int clip)
{
    int lo, hi = rfmv_seq_clip_range(m, clip, &lo);
    while (hi-- > lo)
        rfmv_seq_note_del(m, clip, m->seq.notes[hi].step, m->seq.notes[hi].note);
    hi = rfmv_seq_clip_lock_range(m, clip, &lo);
    while (hi-- > lo)
        rfmv_seq_lock_set(m, clip, m->seq.locks[hi].step, m->seq.locks[hi].cc, -1);
    rfmv_seq_loop_set(m, clip, 0, RFM_MOVE_SEQ_PAGE);
    rfmv_seq_cset_set(m, clip, 0);                      /* (0.12.0: its launch settings: the defaults) */
}
void rfmv_seq_clip_quantize(rfm_move_t *m, int clip)
{
    int lo, hi = rfmv_seq_clip_range(m, clip, &lo), i;
    for (i = lo; i < hi; i++) {                         /* (a replace keeps every index) */
        const rfm_move_note_t n = m->seq.notes[i];
        if (n.micro)                                    /* (Workflow Settings' amount) */
            rfmv_seq_note_put(m, clip, n.step, n.note, n.vel, n.len, n.micro * (100 - m->seq.qstrength) / 100);
    }
}
int rfmv_seq_clip_double(rfm_move_t *m, int clip)
{
    rfm_move_seq_t *q = &m->seq;
    const int L = q->len[clip], a = q->lstart[clip];
    int lo, hi, i, s;
    if (a + L * 2 > RFM_MOVE_SEQ_MAXLEN)
        return -1;
    for (s = a + L; s < a + 2 * L; s++)                 /* whatever was hidden past the end goes */
        rfmv_seq_step_clear(m, clip, s);
    hi = rfmv_seq_clip_range(m, clip, &lo);
    for (i = lo; i < hi && q->notes[i].step < a + L; i++) {   /* (the copies sort after: indices hold) */
        const rfm_move_note_t n = q->notes[i];
        if (n.step >= a)
            rfmv_seq_note_copy(m, clip, n.step + L, &n);
    }
    hi = rfmv_seq_clip_lock_range(m, clip, &lo);
    for (i = lo; i < hi && q->locks[i].step < a + L; i++) {
        const rfm_move_lock_t l = q->locks[i];
        if (l.step >= a)
            rfmv_seq_lock_set(m, clip, l.step + L, l.cc, l.val);
    }
    rfmv_seq_len_set(m, clip, 2 * L);
    return 0;
}
void rfmv_seq_note_remove_all(rfm_move_t *m, int clip, int note)
{
    int lo, hi = rfmv_seq_clip_range(m, clip, &lo);
    while (hi-- > lo)
        if (m->seq.notes[hi].note == note)
            rfmv_seq_note_del(m, clip, m->seq.notes[hi].step, note);
}

static void op_apply(rfm_move_t *m, const rfm_move_op_t *o, int forward)
{
    rfm_move_seq_t *q = &m->seq;
    switch (o->type) {
    case OP_NOTE_ADD:
    case OP_NOTE_DEL:
        if ((o->type == OP_NOTE_ADD) == !!forward)
            raw_put(q, &o->n);
        else
            raw_del(q, o->n.clip, o->n.step, o->n.note);
        break;
    case OP_LOCK: {
        const int v = forward ? o->nu : o->old;
        raw_lock(q, o->n.clip, o->n.step, o->n.note, v == SEQ_NOLOCK ? -1 : v);
        break;
    }
    case OP_LEN: q->len[o->n.clip] = forward ? o->nu : o->old; break;
    case OP_LSTART: q->lstart[o->n.clip] = (uint8_t)(forward ? o->nu : o->old); break;
    case OP_CSET: q->cset[o->n.clip] = (uint8_t)(forward ? o->nu : o->old); break;
    case OP_ARP:                                        /* (0.14.0: the arp menu's reset and random lanes) */
        if (o->n.step < sizeof(rfm_move_arp_t))
            ((uint8_t *)&q->tr[o->n.clip % RFM_MOVE_SEQ_TRACKS].arp)[o->n.step] = (uint8_t)(forward ? o->nu : o->old);
        break;
    case OP_MADE: {
        const uint8_t b = (uint8_t)(1u << (o->n.clip & 7));
        q->made[o->n.clip >> 3] = (uint8_t)((forward ? o->nu : o->old) ? q->made[o->n.clip >> 3] | b : q->made[o->n.clip >> 3] & ~b);
        break;
    }
    default: break;
    }
}
/* (0.14.0) track tr's arp set to a, byte by byte into the undo journal (each changed byte an OP_ARP) */
void rfmv_seq_arp_put(rfm_move_t *m, int tr, const rfm_move_arp_t *a)
{
    uint8_t *o = (uint8_t *)&m->seq.tr[tr % RFM_MOVE_SEQ_TRACKS].arp;
    const uint8_t *s = (const uint8_t *)a;
    rfm_move_note_t n;
    size_t i;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)(tr % RFM_MOVE_SEQ_TRACKS);
    for (i = 0; i < sizeof *a; i++)
        if (o[i] != s[i]) {
            n.step = (uint8_t)i;
            jot(m, OP_ARP, &n, o[i], s[i]);
            o[i] = s[i];
        }
}
int rfmv_seq_undo(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    uint16_t g;
    if (!q->un)
        return 0;
    g = q->ops[q->un - 1].group;
    while (q->un && q->ops[q->un - 1].group == g)
        op_apply(m, &q->ops[--q->un], 0);
    rfmv_seq_group(m);                                  /* (what follows is a new gesture) */
    rfmv_seq_dirty(m);
    return 1;
}
int rfmv_seq_redo(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    uint16_t g;
    if (q->un >= q->utop)
        return 0;
    g = q->ops[q->un].group;
    while (q->un < q->utop && q->ops[q->un].group == g)
        op_apply(m, &q->ops[q->un++], 1);
    rfmv_seq_group(m);
    rfmv_seq_dirty(m);
    return 1;
}

/* ================================================================ the clipboard === */
void rfmv_seq_copy_step(rfm_move_t *m, int clip, int step)
{
    rfm_move_seq_t *q = &m->seq;
    int lo, hi = rfmv_seq_range(m, clip, step, &lo), i;
    q->clip_kind = 1, q->cut = 0, q->clip_nn = q->clip_nl = 0;
    for (i = lo; i < hi; i++)
        q->clip_notes[q->clip_nn++] = q->notes[i];
    hi = rfmv_seq_lock_range(m, clip, step, &lo);
    for (i = lo; i < hi; i++)
        q->clip_locks[q->clip_nl++] = q->locks[i];
}
void rfmv_seq_copy_clip(rfm_move_t *m, int clip)
{
    rfm_move_seq_t *q = &m->seq;
    int lo, hi = rfmv_seq_clip_range(m, clip, &lo), i;
    q->clip_kind = 2, q->cut = 0, q->clip_nn = q->clip_nl = 0, q->clip_len = q->len[clip];
    q->clip_lstart = q->lstart[clip], q->clip_cset = q->cset[clip];
    for (i = lo; i < hi && q->clip_nn < RFM_MOVE_SEQ_POLY * RFM_MOVE_SEQ_MAXLEN; i++)
        q->clip_notes[q->clip_nn++] = q->notes[i];
    hi = rfmv_seq_clip_lock_range(m, clip, &lo);
    for (i = lo; i < hi && q->clip_nl < RFM_MOVE_SEQ_LOCKS; i++)
        q->clip_locks[q->clip_nl++] = q->locks[i];
}
/* (0.6.3) one more step into a step clipboard (a group cut or copied in one hold): its first step the lowest */
void rfmv_seq_copy_step_add(rfm_move_t *m, int clip, int step)
{
    rfm_move_seq_t *q = &m->seq;
    int lo, hi = rfmv_seq_range(m, clip, step, &lo), i;
    for (i = lo; i < hi && q->clip_nn < RFM_MOVE_SEQ_POLY * RFM_MOVE_SEQ_MAXLEN; i++)
        q->clip_notes[q->clip_nn++] = q->notes[i];
    hi = rfmv_seq_lock_range(m, clip, step, &lo);
    for (i = lo; i < hi && q->clip_nl < RFM_MOVE_SEQ_LOCKS; i++)
        q->clip_locks[q->clip_nl++] = q->locks[i];
    if (step < q->clip_step)
        q->clip_step = (uint8_t)step;
}
/* the step clipboard pasted with its first step at step (a group keeps its gaps; past the clip's 256 steps: dropped).
 * The clipboard stays: it pastes again until something else is cut or copied */
void rfmv_seq_paste_step(rfm_move_t *m, int clip, int step)
{
    rfm_move_seq_t *q = &m->seq;
    uint8_t done[RFM_MOVE_SEQ_MAXLEN / 8];
    int i;
    if (q->clip_kind != 1)
        return;
    memset(done, 0, sizeof done);
    for (i = 0; i < q->clip_nn + q->clip_nl; i++) {     /* the steps it lands on: emptied first */
        const int d = step + (i < q->clip_nn ? q->clip_notes[i].step : q->clip_locks[i - q->clip_nn].step) - q->clip_step;
        if (d >= 0 && d < RFM_MOVE_SEQ_MAXLEN && !(done[d >> 3] >> (d & 7) & 1)) {
            done[d >> 3] = (uint8_t)(done[d >> 3] | 1u << (d & 7));
            rfmv_seq_step_clear(m, clip, d);
        }
    }
    for (i = 0; i < q->clip_nn; i++) {
        const rfm_move_note_t n = q->clip_notes[i];
        const int d = step + n.step - q->clip_step;
        if (d >= 0 && d < RFM_MOVE_SEQ_MAXLEN)
            rfmv_seq_note_copy(m, clip, d, &n);
    }
    for (i = 0; i < q->clip_nl; i++) {
        const rfm_move_lock_t l = q->clip_locks[i];
        const int d = step + l.step - q->clip_step;
        if (d >= 0 && d < RFM_MOVE_SEQ_MAXLEN && rfmv_inst_lock_ok(m, l.clip, clip, l.cc))
            rfmv_seq_lock_set(m, clip, d, l.cc, l.val);
    }
}
void rfmv_seq_paste_clip(rfm_move_t *m, int clip)
{
    rfm_move_seq_t *q = &m->seq;
    int i;
    if (q->clip_kind != 2)
        return;
    rfmv_seq_clip_clear(m, clip);
    rfmv_seq_loop_set(m, clip, q->clip_lstart, q->clip_len);
    rfmv_seq_clip_make(m, clip, 1);
    for (i = 0; i < q->clip_nn; i++) {
        const rfm_move_note_t *n = &q->clip_notes[i];
        rfmv_seq_note_copy(m, clip, n->step, n);
    }
    for (i = 0; i < q->clip_nl; i++)
        if (rfmv_inst_lock_ok(m, q->clip_locks[i].clip, clip, q->clip_locks[i].cc))
            rfmv_seq_lock_set(m, clip, q->clip_locks[i].step, q->clip_locks[i].cc, q->clip_locks[i].val);
    rfmv_seq_cset_set(m, clip, q->clip_cset);           /* (0.12.0) */
}
void rfmv_seq_track_copy(rfm_move_t *m, int from, int to)
{
    int s;
    if (from == to || from < 0 || to < 0 || from >= RFM_MOVE_SEQ_TRACKS || to >= RFM_MOVE_SEQ_TRACKS)
        return;
    rfmv_seq_release(m, to);
    for (s = 0; s < RFM_MOVE_SEQ_SCENES; s++) {         /* clip by clip through the clipboard */
        rfmv_seq_copy_clip(m, SEQ_CLIP(from, s));
        rfmv_seq_paste_clip(m, SEQ_CLIP(to, s));
    }
    m->seq.clip_kind = 0;
}
/* a clip's notes, locks and length onto another (cleared first), not through the clipboard */
void rfmv_seq_clip_dup(rfm_move_t *m, int from, int to)
{
    rfm_move_seq_t *q = &m->seq;
    int lo, hi, k, n;
    if (from == to || from < 0 || to < 0 || from >= RFM_MOVE_SEQ_CLIPS || to >= RFM_MOVE_SEQ_CLIPS)
        return;
    rfmv_seq_clip_clear(m, to);
    rfmv_seq_loop_set(m, to, q->lstart[from], q->len[from]);
    rfmv_seq_cset_set(m, to, q->cset[from]);            /* (0.12.0) */
    rfmv_seq_clip_make(m, to, 1);
    n = rfmv_seq_clip_range(m, from, &lo) - lo;
    for (k = 0; k < n; k++) {                           /* (the range moves when `to` sorts before it) */
        rfm_move_note_t c;
        rfmv_seq_clip_range(m, from, &lo);
        c = q->notes[lo + k];
        rfmv_seq_note_copy(m, to, c.step, &c);
    }
    n = rfmv_seq_clip_lock_range(m, from, &lo) - lo;
    for (k = 0; k < n; k++) {
        rfm_move_lock_t c;
        rfmv_seq_clip_lock_range(m, from, &lo);
        c = q->locks[lo + k];
        if (rfmv_inst_lock_ok(m, from, to, c.cc))
            rfmv_seq_lock_set(m, to, c.step, c.cc, c.val);
    }
    (void)hi;
}

/* ---- (0.12.0, the owner's) the scene buffer: a row across the 16 tracks, its own (not the clipboard). Copied: each
 * track's clip there (notes, locks, loop, launch settings; none: a hole); pasted: onto a row, every track (a hole
 * there: that track's clip deleted) */
int rfmv_seq_scene_has(const rfm_move_t *m, int scene)
{
    int t;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (rfmv_seq_clip_has(m, SEQ_CLIP(t, scene)))
            return 1;
    return 0;
}
void rfmv_seq_scene_copy(rfm_move_t *m, int scene)
{
    rfm_move_seq_t *q = &m->seq;
    int t, lo, hi, i;
    q->sb_has = 0, q->sb_nn = q->sb_nl = 0;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        const int clip = SEQ_CLIP(t, scene);
        q->sb_len[t] = q->len[clip], q->sb_lstart[t] = q->lstart[clip], q->sb_cset[t] = q->cset[clip];
        if (!rfmv_seq_clip_has(m, clip))
            continue;
        q->sb_has = (uint16_t)(q->sb_has | 1u << t);
        hi = rfmv_seq_clip_range(m, clip, &lo);         /* (past the buffer's room: dropped) */
        for (i = lo; i < hi && q->sb_nn < sizeof q->sb_notes / sizeof q->sb_notes[0]; i++)
            q->sb_notes[q->sb_nn] = q->notes[i], q->sb_notes[q->sb_nn++].clip = (uint8_t)t;
        hi = rfmv_seq_clip_lock_range(m, clip, &lo);
        for (i = lo; i < hi && q->sb_nl < sizeof q->sb_locks / sizeof q->sb_locks[0]; i++)
            q->sb_locks[q->sb_nl] = q->locks[i], q->sb_locks[q->sb_nl++].clip = (uint8_t)t;
    }
    q->sc_src = (uint8_t)scene;
}
void rfmv_seq_scene_paste(rfm_move_t *m, int scene)
{
    rfm_move_seq_t *q = &m->seq;
    int t, i;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        const int clip = SEQ_CLIP(t, scene);
        if (!(q->sb_has >> t & 1)) {
            if (rfmv_seq_clip_has(m, clip))
                rfmv_seq_clip_delete(m, clip);          /* (a hole in the buffer: that track's clip goes) */
            continue;
        }
        if (q->tr[t].active == scene)
            rfmv_seq_release(m, t);                     /* (the replaced clip's sounding notes let go; it plays on) */
        rfmv_seq_clip_clear(m, clip);
        rfmv_seq_loop_set(m, clip, q->sb_lstart[t], q->sb_len[t]);
        rfmv_seq_cset_set(m, clip, q->sb_cset[t]);
        rfmv_seq_clip_make(m, clip, 1);
    }
    for (i = 0; i < q->sb_nn; i++) {
        const rfm_move_note_t *n = &q->sb_notes[i];
        rfmv_seq_note_copy(m, SEQ_CLIP(n->clip, scene), n->step, n);
    }
    for (i = 0; i < q->sb_nl; i++)
        rfmv_seq_lock_set(m, SEQ_CLIP(q->sb_locks[i].clip, scene), q->sb_locks[i].step, q->sb_locks[i].cc, q->sb_locks[i].val);
}

void rfmv_seq_track_clear(rfm_move_t *m, int track)
{
    int s;
    rfmv_seq_release(m, track);
    for (s = 0; s < RFM_MOVE_SEQ_SCENES; s++)
        rfmv_seq_clip_clear(m, SEQ_CLIP(track, s));
}

/* ================================================================ init === */
void rfmv_seq_project_clear(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    int t, c;
    q->bpm10 = 1200, q->clock_mode = RFM_MOVE_CLOCK_INTERNAL, q->sel_track = 0;   /* (0.5.5: its own clock) */
    q->rec_mode = RFM_MOVE_RM_CAPTURE, q->rec_style = RFM_MOVE_RS_OVERDUB;
    q->groove = 0, q->color = 0;
    q->root = q->in_seq ? m->seq.stash_root : m->s.root;   /* (a new project: MIDI mode's key and scale) */
    q->scale = q->in_seq ? m->seq.stash_scale : m->s.scale;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        memset(&q->tr[t], 0, sizeof q->tr[t]);
        q->tr[t].ch = (uint8_t)t, q->tr[t].active = 0, q->tr[t].sel = 0, q->tr[t].queued = SEQ_NONE;
        q->tr[t].rate = RFM_MOVE_SEQ_RATE_16, q->tr[t].pos = q->tr[t].next = -1, q->tr[t].dir = 1;
        q->tr[t].rsrc = q->tr[t].nrsrc = -1;
        rfmv_seq_arp_default(&q->tr[t].arp);
        q->tr[t].layout = RFM_MOVE_LAYOUT_SCALE;
        rfmv_seq_tdef_default(q->tr[t].tdef);
        {
            rfm_move_settings_t d;
            rfm_move_settings_default(&d);
            memcpy(q->tr[t].cc, d.cc, sizeof d.cc);
        }
    }
    for (c = 0; c < RFM_MOVE_SEQ_CLIPS; c++)
        q->len[c] = RFM_MOVE_SEQ_PAGE, q->lstart[c] = 0;
    memset(q->made, 0, sizeof q->made);
    q->launch_q = RFM_MOVE_LQ_BAR;                      /* (0.12.0) */
    memset(q->cset, 0, sizeof q->cset);
    q->nnotes = q->nlocks = 0;
    q->un = q->utop = 0, q->broken = 0;
    q->clip_kind = 0, q->cut = 0;
    q->page = 0, q->scene_off = 0, q->track_page = 0, q->bank = 0;
    rfmv_fxset_default(&q->fx);                         /* (FX setup: the project's) */
    q->dirty = 0;
}

void rfmv_seq_init(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    memset(q, 0, sizeof *q);
    rfmv_seq_project_clear(m);
    q->tl = -1, q->ext_clocks = -1, q->ext_win_n = -1;
    q->den_rate = 0;
    q->proj_cur = 0, q->proj_pending = -1;
    q->nlast = 0;
    q->step_first = -1;
    q->loop_first = -1, q->loop_tap = -1, q->tstep_tap = -1, q->pad_tap = -1, q->proj_held = -1;
    q->tk_pend = -1, q->sm_k = -1, q->cs_step = -1, q->cs_k = -1;
    q->rng = 0x9E3779B9u;
    q->qstrength = 100;
    q->group = 1;
}

/* ================================================================ the engine === */
/* Each track has a playhead (pos, sub ticks into the step, tps ticks a step at its rate) that walks the active
 * clip's loop [lo, hi). Half way through a step the next one is chosen (the step's function, if it fired: FIZZ's
 * RESTART, REVERSE, FORWARD, FLIP, RANDOM, RANDOM FUNCTION, LEAP n, JUMP n) and its condition and chance decided,
 * so that notes played early (negative micro) sound in the second half of the step before theirs. */
static void snd_off(rfm_move_t *m, int i)
{
    rfm_move_seq_t *q = &m->seq;
    rfmv_emit_midi_t(m, q->snd[i].track + 1, 0x80 | q->snd[i].ch, q->snd[i].note, 0);
    rfmv_kit_seq_note(m, q->snd[i].track, q->snd[i].note, 0, q->snd[i].kw);   /* (stage 3a: a track routed to the kit) */
    q->snd[i] = q->snd[--q->nsnd];
}
static void arp_clip_drop(rfm_move_t *m, int tr);
void rfmv_seq_release(rfm_move_t *m, int track)
{
    rfm_move_seq_t *q = &m->seq;
    int i = 0;
    arp_clip_drop(m, track);                            /* (0.14.0: what its clip held in its arp too) */
    while (i < q->nsnd)
        if (track < 0 || q->snd[i].track == track)
            snd_off(m, i);
        else
            i++;
}
static void note_on(rfm_move_t *m, int track, int note, int vel, int len, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    const int ch = q->tr[track].ch;
    int i, old = 0;
    if (q->hush)                                        /* (0.5.5: a skipped step sounds nothing) */
        return;
    for (i = 0; i < q->nsnd; i++)
        if (q->snd[i].ch == ch && q->snd[i].note == note) {
            snd_off(m, i);                              /* the same note again: off first */
            break;
        }
    if (q->nsnd >= RFM_MOVE_SEQ_SOUNDING) {             /* full: the one due to end first ends now */
        for (i = 1; i < q->nsnd; i++)
            if (q->snd[i].off < q->snd[old].off)
                old = i;
        snd_off(m, old);
    }
    rfmv_emit_midi_t(m, track + 1, 0x90 | ch, note, vel);
    rfmv_kit_seq_note(m, track, note, vel, kw);         /* (stage 3a: a track routed to the kit plays its pad) */
    q->snd[q->nsnd].ch = (uint8_t)ch, q->snd[q->nsnd].note = (uint8_t)note, q->snd[q->nsnd].track = (uint8_t)track;
    q->snd[q->nsnd].kw = (int8_t)kw;
    q->snd[q->nsnd].off = q->tl + (len < 1 ? 1 : len);
    q->nsnd++;
}

static uint32_t rnd(rfm_move_seq_t *q)
{
    uint32_t x = q->rng ? q->rng : 0x9E3779B9u;
    x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    return q->rng = x;
}

/* a note's micro (24ths of a step) in ticks of a tps-tick step */
static int micro_ticks(int micro, int tps)
{
    int t = (micro * tps + (micro >= 0 ? 12 : -12)) / 24;
    return clampi(t, -(tps / 2), tps - tps / 2 - 1);
}

/* the groove (Move's): an off step (the 2nd, 4th .. 16th of a beat) late; 100 % a triplet swing (a third of a step
 * late), up to 150 % */
int rfmv_seq_groove_of(const rfm_move_t *m, int track)   /* the track's own (Track) or the project's (Global) */
{
    const rfm_move_track_t *t = &m->seq.tr[track];
    return (t->own & 1) ? t->groove : m->seq.groove;
}
static int groove_at(const rfm_move_t *m, int tr, int step, int mt)
{
    const rfm_move_track_t *t = &m->seq.tr[tr];
    const int g = rfmv_seq_groove_of(m, tr);
    if (!g || !(step & 1) || t->feel == RFM_MOVE_FEEL_TRIPLET)   /* (0.14.0: a triplet track has no off 16ths) */
        return mt;
    mt += g * t->tps / 300;
    return mt > t->tps - 1 ? t->tps - 1 : mt;
}

/* the track's loop now (a recording clip grows: to the end) */
static void loop_of(const rfm_move_seq_t *q, int track, int clip, int *lo, int *hi)
{
    *lo = q->lstart[clip];
    *hi = q->tr[track].grow == 1 ? RFM_MOVE_SEQ_MAXLEN : *lo + q->len[clip];
    if (*hi > RFM_MOVE_SEQ_MAXLEN)
        *hi = RFM_MOVE_SEQ_MAXLEN;
}

/* condition c (RFM_MOVE_COND_*) on loop pass `pass` */
static int cond_ok(const rfm_move_seq_t *q, int track, int c, int pass)
{
    if (c >= 1 && c <= RFM_MOVE_COND_AB_N) {
        int b = 2, a = c;
        while (a > b)
            a -= b, b++;
        return (pass - 1) % b == a - 1;
    }
    switch (c) {
    case RFM_MOVE_COND_FILL: return q->fill;
    case RFM_MOVE_COND_NFILL: return !q->fill;
    case RFM_MOVE_COND_PRE: return q->tr[track].pre;
    case RFM_MOVE_COND_NPRE: return !q->tr[track].pre;
    case RFM_MOVE_COND_NEI: return q->tr[(track + RFM_MOVE_SEQ_TRACKS - 1) % RFM_MOVE_SEQ_TRACKS].pre;
    case RFM_MOVE_COND_NNEI: return !q->tr[(track + RFM_MOVE_SEQ_TRACKS - 1) % RFM_MOVE_SEQ_TRACKS].pre;
    case RFM_MOVE_COND_1ST: return pass == 1;
    case RFM_MOVE_COND_N1ST: return pass != 1;
    default: return 1;
    }
}

/* the step plays (its condition, then its chance); PRE remembers the result (not PRE's own) */
static int decide(rfm_move_t *m, int track, int clip, int step, int pass)
{
    rfm_move_seq_t *q = &m->seq;
    const int c = rfmv_seq_lock_get(m, clip, step, RFM_MOVE_TRIG_COND);
    const int ch = rfmv_seq_lock_get(m, clip, step, RFM_MOVE_TRIG_CHANCE);
    int ok = 1, upd = 0;
    if (c > 0) {
        ok = cond_ok(q, track, c, pass);
        upd = c != RFM_MOVE_COND_PRE && c != RFM_MOVE_COND_NPRE;
    }
    if (ch >= 0) {
        const int r = (int)(rnd(q) % 100u);
        ok = ok && r < ch;
        upd = 1;
    }
    if (upd)
        q->tr[track].pre = (uint8_t)ok;
    return ok;
}

/* the next step after pos (its function, if it fired), with the pass it is in; it is decided now */
static void choose(rfm_move_t *m, int track)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[track];
    const int clip = SEQ_CLIP(track, t->active), pos = t->pos;
    int lo, hi, L, f = 0, next = -1, pass = t->pass, rep = 0, tri, b, nat;
    loop_of(q, track, clip, &lo, &hi);
    tri = tri_loop(q, track, lo, hi), b = rfmv_seq_live_below(tri, lo);
    L = rfmv_seq_live_below(tri, hi) - b;               /* (0.14.0: live steps; a triplet layout's fourth steps none) */
    if (t->rsrc >= 0)
        f = 0;                                          /* (a repeat: the step under it does nothing) */
    else if (t->fire && t->grow != 1 && (f = rfmv_seq_lock_get(m, clip, pos, RFM_MOVE_TRIG_FUNC)) < 0)
        f = 0;
    if (f == RFM_MOVE_FN_RFUNC)
        f = (int)(rnd(q) % 5u);                         /* none, restart, reverse, forward, flip */
    switch (f) {
    case RFM_MOVE_FN_RESTART: next = lo, pass = 1; break;
    case RFM_MOVE_FN_REVERSE: t->dir = -1; break;
    case RFM_MOVE_FN_FORWARD: t->dir = 1; break;
    case RFM_MOVE_FN_FLIP: t->dir = (int8_t)-t->dir; break;
    case RFM_MOVE_FN_RANDOM: next = rfmv_seq_live_key(tri, b + (int)(rnd(q) % (uint32_t)L)); break;
    case RFM_MOVE_FN_LEAP: {
        const int v = rfmv_seq_lock_get(m, clip, pos, RFM_MOVE_TRIG_LEAP), n = (v < 0 ? 2 : v - 15) * t->dir;
        const int r = rfmv_seq_live_below(tri, pos) - b + n;
        if (pos >= lo && pos < hi) {
            next = rfmv_seq_live_key(tri, b + ((r % L) + L) % L);
            if (r >= L || r < 0)
                pass++;
        }
        break;
    }
    case RFM_MOVE_FN_JUMP: {
        const int v = rfmv_seq_lock_get(m, clip, pos, RFM_MOVE_TRIG_JUMP);
        next = v >= lo && v < hi ? v : lo;
        break;
    }
    case RFM_MOVE_FN_REPEAT: {
        const int v = rfmv_seq_lock_get(m, clip, pos, RFM_MOVE_TRIG_REPEAT);
        rep = v < 1 ? 1 : v;
        break;
    }
    default: break;
    }
    if (t->rsrc < 0 && !t->fire && t->grow != 1 && rfmv_seq_lock_get(m, clip, pos, RFM_MOVE_TRIG_FUNC) == RFM_MOVE_FN_REPEAT) {
        const int v = rfmv_seq_lock_get(m, clip, pos, RFM_MOVE_TRIG_REPEAT);   /* (it did not play: its copies are
                                                         * silent too, as copies of it would be) */
        rep = v < 1 ? 1 : v;
    }
    if (next < 0) {                                     /* the natural step */
        next = pos + t->dir;
        if (pos < lo || pos >= hi)                      /* (the loop moved away) */
            next = t->dir > 0 ? lo : hi - 1, pass++;
        else if (next >= hi)
            next = lo, pass++;
        else if (next < lo)
            next = hi - 1, pass++;
        next = skip_dead(q, track, next, t->dir, lo, hi, &pass);   /* (0.14.0: past a dead fourth step) */
    } else {
        int p0 = 0;
        next = skip_dead(q, track, clampi(next, lo, hi - 1), 1, lo, hi, &p0);   /* (RESTART, JUMP onto one: the next) */
    }
    nat = pos + 1 + (tri && ((pos + 1) & 3) == 3);      /* (REPEAT's next: the next live step) */
    t->next = (int16_t)next, t->npass = (uint16_t)clampi(pass, 1, 60000);
    t->nrsrc = -1, t->nrleft = 0;
    if ((t->rsrc >= 0 ? t->rleft > 0 : rep > 0) && pass == t->pass && t->dir > 0 && next == nat) {
        /* REPEAT: the next step plays the source's content (its condition and chance as decided for it), until the
         * count is done or the loop's end (no wrap) */
        t->nrsrc = (int16_t)(t->rsrc >= 0 ? t->rsrc : pos);
        t->nrleft = (uint8_t)(t->rsrc >= 0 ? t->rleft - 1 : rep - 1);
        t->nfire = t->fire;
        return;
    }
    t->nfire = (uint8_t)decide(m, track, clip, next, t->npass);
}

/* the playhead at song tick T of a clip that started at t0 (launch, Capture, a recording joining in phase) */
static void seek(rfm_move_t *m, int track, int32_t T)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[track];
    const int clip = SEQ_CLIP(track, t->active);
    int lo, hi, tri, b, L;
    int32_t d = T - t->t0, st;
    loop_of(q, track, clip, &lo, &hi);
    tri = tri_loop(q, track, lo, hi), b = rfmv_seq_live_below(tri, lo), L = rfmv_seq_live_below(tri, hi) - b;
    t->tps = (uint16_t)rfmv_seq_tps(t->rate, t->feel);
    st = d / t->tps;                                    /* (0.14.0: live steps, the triplet layout's) */
    t->pos = (int16_t)rfmv_seq_live_key(tri, b + st % L), t->sub = (uint16_t)(d % t->tps);
    t->pass = (uint16_t)clampi(1 + st / L, 1, 60000);
    t->dir = 1, t->next = -1, t->rsrc = t->nrsrc = -1, t->rleft = t->nrleft = 0;
    t->fire = (uint8_t)decide(m, track, clip, t->pos, t->pass);
}

static void grow_finish(rfm_move_t *m, int track, int bars)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[track];
    const int clip = SEQ_CLIP(track, t->active < 0 ? t->sel : t->active), lo = q->lstart[clip];
    const uint16_t g = q->group;
    rfm_move_note_t n;
    int i, L;
    bars = clampi(bars, 1, (RFM_MOVE_SEQ_MAXLEN - lo) / RFM_MOVE_SEQ_PAGE);
    L = bars * RFM_MOVE_SEQ_PAGE;
    t->grow = 0, t->grow_stop = 0;
    q->group = q->rec_group;                            /* (part of the take) */
    q->len[clip] = RFM_MOVE_SEQ_PAGE;
    memset(&n, 0, sizeof n);
    n.clip = (uint8_t)clip;
    if (L != RFM_MOVE_SEQ_PAGE) {
        q->len[clip] = (uint16_t)L;
        jot(m, OP_LEN, &n, RFM_MOVE_SEQ_PAGE, L);
    }
    /* past the end: a note played just before the loop came round is the first step's; the rest go */
    for (;;) {
        int lo2, hi2 = rfmv_seq_clip_range(m, clip, &lo2);
        for (i = lo2; i < hi2 && q->notes[i].step < lo + L; i++) {}
        if (i >= hi2)
            break;
        n = q->notes[i];
        rfmv_seq_note_del(m, clip, n.step, n.note);
        if (n.step == lo + L && n.micro < 0 && rfmv_seq_find(m, clip, lo, n.note) < 0)
            rfmv_seq_note_copy(m, clip, lo, &n);
    }
    q->group = g;
}

static int rec_held(const rfm_move_seq_t *q, int clip, int note)   /* being recorded from a pad now (or the
                                                                   * arp's, this tick) */
{
    int p;
    for (p = 0; p < q->jr_n; p++)
        if (q->jr_clip[p] == clip && q->jr_note[p] == note)
            return 1;
    for (p = 0; p < RFM_MOVE_NPADS; p++)
        if (q->recn[p].on && q->recn[p].clip == clip && q->recn[p].note == note)
            return 1;
    return 0;
}

static void launch_now(rfm_move_t *m, int track, int scene, int32_t T)
{
    rfm_move_track_t *t = &m->seq.tr[track];
    rfmv_seq_release(m, track);
    rfmv_inst_release(m, track);                        /* (2026-11-29: the clip's locks with its notes) */
    t->queued = SEQ_NONE;
    if (scene < 0) {
        if (t->grow == 1 && t->pos >= 0)
            grow_finish(m, track, (t->pos - m->seq.lstart[SEQ_CLIP(track, t->active)]) / RFM_MOVE_SEQ_PAGE + 1);
        t->active = -1, t->grow = 0, t->pos = -1;
        return;
    }
    t->active = (int8_t)scene, t->sel = (int8_t)scene, t->t0 = T, t->pos = -1;
    if (t->grow == 2) {                                 /* recording into an empty clip starts here */
        t->grow = 1;
        m->seq.len[SEQ_CLIP(track, scene)] = RFM_MOVE_SEQ_PAGE;
    }
}

static void clip_note(rfm_move_t *m, int tr, int note, int vel, int len, int kw);
/* (2026-11-29, instr.c) when a step's first note sounds, ticks from its start (its locks are due then; none: its
 * swung grid's time) */
static int step_at(const rfm_move_t *m, int tr, int clip, int grid, int ps)
{
    int lo, hi = rfmv_seq_range(m, clip, ps, &lo), i, at = groove_at(m, tr, grid, 0);
    for (i = lo; i < hi; i++) {
        const int mt = groove_at(m, tr, grid, micro_ticks(m->seq.notes[i].micro, m->seq.tr[tr].tps));
        if (i == lo || mt < at)
            at = mt;
    }
    return at;
}
/* a track's tick: the playhead on, then what is due now */
static void track_tick(rfm_move_t *m, int tr, int32_t T)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[tr];
    int clip, i, lo, hi;
    if (t->active < 0 || T < t->t0) {
        rfmv_inst_enter(m, tr, -1, 0);                  /* (2026-11-29: nothing sounds: an instrument's locks go) */
        return;
    }
    rfmv_inst_check(m, tr);                             /* (.. or the track plays another slot now) */
    clip = SEQ_CLIP(tr, t->active);
    if (t->pos < 0) {
        seek(m, tr, T);
        rfmv_inst_moved(m, tr);
    } else if (++t->sub >= t->tps) {                    /* the next step */
        int old = t->pos, llo, lhi;
        rfmv_inst_moved(m, tr);
        if (t->next < 0)
            choose(m, tr);
        t->pos = t->next, t->pass = t->npass, t->fire = t->nfire, t->sub = 0, t->next = -1;
        t->rsrc = t->nrsrc, t->rleft = t->nrleft, t->nrsrc = -1, t->nrleft = 0;
        t->tps = (uint16_t)rfmv_seq_tps(t->rate, t->feel);
        loop_of(q, tr, clip, &llo, &lhi);
        if (t->grow == 1 && (old + 1 - llo) % RFM_MOVE_SEQ_PAGE && rfmv_seq_dead(m, tr, old + 1))
            old++;                                      /* (0.14.0: a page's last step dead: crossed with it) */
        if (t->grow == 1 && (old + 1 - llo) % RFM_MOVE_SEQ_PAGE == 0) {   /* a recording clip: a page more, or done */
            const int k = (old + 1 - llo) / RFM_MOVE_SEQ_PAGE;
            if (t->grow_stop || llo + k * RFM_MOVE_SEQ_PAGE >= RFM_MOVE_SEQ_MAXLEN) {
                grow_finish(m, tr, k);
                t->pos = (int16_t)(llo + rfmv_seq_dead(m, tr, llo)), t->pass++;
                t->fire = (uint8_t)decide(m, tr, clip, t->pos, t->pass);
            } else
                q->len[clip] = (uint16_t)((k + 1) * RFM_MOVE_SEQ_PAGE);
        }
    }
    if (t->sub == 0 && q->rec && q->rec_style == RFM_MOVE_RS_REPLACE && tr == q->sel_track && t->grow != 1 &&
        q->srec != 2) {                                 /* Replace: what was there goes as the take passes over it */
        const uint16_t g = q->group;
        q->group = q->rec_group;
        hi = rfmv_seq_range(m, clip, t->pos, &lo);
        while (hi-- > lo)
            if (q->notes[hi].rsv != q->take && !rec_held(q, clip, q->notes[hi].note))
                rfmv_seq_note_del(m, clip, t->pos, q->notes[hi].note);
        q->group = g;
    }
    if (t->sub == t->tps / 2 && t->next < 0)
        choose(m, tr);
    if (!rfmv_seq_audible(m, tr)) {                     /* (muted, or another track soloed) */
        rfmv_inst_release(m, tr);
        return;
    }
    if (!m->inst.lk_done[tr]) {                         /* (2026-11-29) an instrument's locks: the step entered at its
                                                         * first note's time (none: the swung grid's), one that does
                                                         * not play then too (nothing locked) */
        const int live = t->fire && !rfmv_seq_dead(m, tr, t->pos), ps = t->rsrc >= 0 ? t->rsrc : t->pos;
        if (t->sub >= (live ? step_at(m, tr, clip, t->pos, ps) : groove_at(m, tr, t->pos, 0))) {
            m->inst.lk_done[tr] = 1;
            rfmv_inst_enter(m, tr, live ? clip : -1, ps);
        }
    }
    if (t->fire && !rfmv_seq_dead(m, tr, t->pos)) {    /* (0.14.0: a dead fourth step never plays) */
        const int ps = t->rsrc >= 0 ? t->rsrc : t->pos; /* (a repeat: the source's content) */
        const int r = rfmv_seq_lock_get(m, clip, ps, RFM_MOVE_TRIG_RATCHET), nr = r < 2 ? 1 : r;
        hi = rfmv_seq_range(m, clip, ps, &lo);
        q->kit_cok = 1, q->kit_cclip = (uint8_t)clip, q->kit_cstep = (uint16_t)ps;   /* (round B: a kit pad's locks) */
        for (i = lo; i < hi; i++) {
            const rfm_move_note_t n = q->notes[i];      /* (note_on cannot change the notes) */
            const int mt = groove_at(m, tr, t->pos, micro_ticks(n.micro, t->tps));
            int k, len = n.len * t->tps / RFM_MOVE_SEQ_TPS;
            if (nr > 1 && len > t->tps / nr)
                len = t->tps / nr;
            for (k = 0; k < nr; k++)
                if (mt + k * t->tps / nr == t->sub && !rec_held(q, clip, n.note)) {
                    rfmv_inst_enter(m, tr, clip, ps);   /* (2026-11-29: its locks before it, whatever was entered
                                                         * since: the next step's early note) */
                    clip_note(m, tr, n.note, n.vel, len, n.kw);   /* (0.14.0: the track's arp, while on) */
                }
        }
        q->kit_cok = 0;
        if (t->sub == 0) {
            hi = rfmv_seq_lock_range(m, clip, ps, &lo);
            for (i = lo; i < hi && q->locks[i].cc < 128; i++)
                rfmv_emit_midi_t(m, tr + 1, 0xB0 | t->ch, q->locks[i].cc, q->locks[i].val);
            rfmv_kit_seq_ghosts(m, tr, clip, ps);       /* (2026-11-26: a kit pad's locks without its hit) */
        }
    }
    if (t->next >= 0 && t->nfire && t->sub >= t->tps / 2 && !rfmv_seq_dead(m, tr, t->next)) {   /* the next step's
                                                         * early notes */
        hi = rfmv_seq_range(m, clip, t->nrsrc >= 0 ? t->nrsrc : t->next, &lo);
        q->kit_cok = 1, q->kit_cclip = (uint8_t)clip, q->kit_cstep = (uint16_t)(t->nrsrc >= 0 ? t->nrsrc : t->next);
        for (i = lo; i < hi; i++) {
            const rfm_move_note_t n = q->notes[i];
            const int mt = groove_at(m, tr, t->next, micro_ticks(n.micro, t->tps));
            if (mt < 0 && t->tps + mt == t->sub && !rec_held(q, clip, n.note)) {
                rfmv_inst_enter(m, tr, clip, t->nrsrc >= 0 ? t->nrsrc : t->next);   /* (2026-11-29) */
                clip_note(m, tr, n.note, n.vel, n.len * t->tps / RFM_MOVE_SEQ_TPS, n.kw);
            }
        }
        q->kit_cok = 0;
    }
}

/* ---- (0.12.0, the owner's) launch quantization: a waiting launch (or stop) takes effect at its clip's own Launch, else
 * the project's (Global settings, Launch): the next beat, bar, 2 or 4 bars (from the song's start), or the end of the
 * loop the track plays (none: the next bar). Instant: at once (rfmv_seq_launch). A recording's start: the bar */
int rfmv_seq_lq_of(const rfm_move_t *m, int track, int scene)
{
    const rfm_move_seq_t *q = &m->seq;
    if (scene >= 0 && (q->cset[SEQ_CLIP(track, scene)] & 7))
        return (q->cset[SEQ_CLIP(track, scene)] & 7) - 1;
    return q->launch_q < RFM_MOVE_LQ_N ? q->launch_q : RFM_MOVE_LQ_BAR;
}
static int32_t loop_ticks(const rfm_move_t *m, int track)   /* the active clip's loop, ticks (0: none) */
{
    const rfm_move_seq_t *q = &m->seq;
    const rfm_move_track_t *t = &q->tr[track];
    int lo, hi, tri;
    if (t->active < 0)
        return 0;
    loop_of(q, track, SEQ_CLIP(track, t->active), &lo, &hi);
    tri = tri_loop(q, track, lo, hi);
    return (int32_t)(rfmv_seq_live_below(tri, hi) - rfmv_seq_live_below(tri, lo)) * rfmv_seq_tps(t->rate, t->feel);
}
static int launch_due(const rfm_move_t *m, int tr, int32_t T)
{
    const rfm_move_track_t *t = &m->seq.tr[tr];
    const int lq = t->grow ? RFM_MOVE_LQ_BAR : rfmv_seq_lq_of(m, tr, t->queued);
    if (T == 0)
        return 1;
    switch (lq) {
    case RFM_MOVE_LQ_INSTANT: return 1;
    case RFM_MOVE_LQ_BEAT: return T % (BAR / 4) == 0;
    case RFM_MOVE_LQ_2BARS: return T % (2 * BAR) == 0;
    case RFM_MOVE_LQ_4BARS: return T % (4 * BAR) == 0;
    case RFM_MOVE_LQ_CLIP: {
        const int32_t L = loop_ticks(m, tr);
        if (L > 0 && T >= t->t0 && rfmv_seq_clip_has(m, SEQ_CLIP(tr, t->active)))
            return T > t->t0 && (T - t->t0) % L == 0;
        return T % BAR == 0;
    }
    default: return T % BAR == 0;
    }
}
/* (0.12.0) a clip's After = Next: the clip below it in its track, or (none) the top of the run of clips it is in */
int rfmv_seq_after_next(const rfm_move_t *m, int track, int scene)
{
    int s = scene;
    if (scene + 1 < RFM_MOVE_SEQ_SCENES && rfmv_seq_clip_has(m, SEQ_CLIP(track, scene + 1)))
        return scene + 1;
    while (s > 0 && rfmv_seq_clip_has(m, SEQ_CLIP(track, s - 1)))
        s--;
    return s;
}

static void play_tick(rfm_move_t *m, int32_t T)
{
    rfm_move_seq_t *q = &m->seq;
    int tr;
    if (q->metro && T % (BAR / 4) == 0)
        rfmv_emit(m, RFM_MOVE_ACT_CLICK, 0, 0, 0, T % BAR == 0);
    if (T % BAR == 0 && q->arec == 1)                   /* Sample's loop: from this bar line .. */
        rfmv_emit(m, RFM_MOVE_ACT_AUDIO_REC, 0, 0, 0, 1), q->arec = 2, q->arec_T = T;
    else if (T % BAR == 0 && q->arec == 3 && T > q->arec_T) {   /* .. to this one: whole bars */
        rfmv_emit(m, RFM_MOVE_ACT_AUDIO_REC, (int)((T - q->arec_T) / BAR), 0, 0, 0);
        q->arec = 0;
    }
    for (tr = 0; tr < RFM_MOVE_SEQ_TRACKS; tr++) {
        rfm_move_track_t *t = &q->tr[tr];
        if (t->queued != SEQ_NONE) {
            if (launch_due(m, tr, T))                   /* (0.12.0: its launch quantization; was the bar) */
                launch_now(m, tr, t->queued, T);
        } else if (t->active >= 0 && !t->grow && T > t->t0 && (q->cset[SEQ_CLIP(tr, t->active)] & RFM_MOVE_CS_AFTER_NEXT)) {
            const int32_t L = loop_ticks(m, tr);        /* (0.12.0) After = Next: at its loop's end, the next clip */
            if (L > 0 && (T - t->t0) % L == 0) {
                const int nx = rfmv_seq_after_next(m, tr, t->active);
                if (nx != t->active)
                    launch_now(m, tr, nx, T);
            }
        }
    }
    for (tr = 0; tr < RFM_MOVE_SEQ_TRACKS; tr++)
        track_tick(m, tr, T);
}

/* a held step's notes, once (the track's channel; the clock ends them) */
void rfmv_seq_preview(rfm_move_t *m, int clip, int step)
{
    rfm_move_seq_t *q = &m->seq;
    const int track = clip / RFM_MOVE_SEQ_SCENES, tps = rfmv_seq_tps(q->tr[track].rate, q->tr[track].feel);
    int lo, hi = rfmv_seq_range(m, clip, step, &lo), i;
    for (i = lo; i < hi; i++) {
        const rfm_move_note_t n = q->notes[i];
        note_on(m, track, n.note, n.vel, n.len * tps / RFM_MOVE_SEQ_TPS, n.kw);
    }
}

/* (0.9.0, the owner's) the sequencer's clock to every firmware: Start as it begins, a clock every 4 ticks (24 PPQN)
 * while it plays, Stop as it stops; never while it follows a firmware's clock. MIDI actions, dest RFM_MOVE_DEST_ALL,
 * frame-stamped */
static void clk_to(rfm_move_t *m, uint8_t st, uint8_t dest)
{
    rfm_move_act_t a;
    memset(&a, 0, sizeof a);
    a.frame = m->seq.frame;
    a.kind = RFM_MOVE_ACT_MIDI, a.n = 1, a.bytes[0] = st, a.dest = dest;
    if (m->fn)
        m->fn(m->ctx, &a);
}
static void clk_out(rfm_move_t *m, uint8_t st) { clk_to(m, st, RFM_MOVE_DEST_ALL); }
static void begin(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    int t;
    if (!q->following)
        clk_out(m, 0xFA), m->clk_on = 1;
    q->playing = 1, q->start_pending = 0, q->T = -1;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        q->tr[t].t0 = 0, q->tr[t].pos = -1;
        if (q->tr[t].grow == 2 && q->tr[t].active >= 0 && q->tr[t].queued == SEQ_NONE)
            q->tr[t].queued = q->tr[t].active;          /* (so the launch at T 0 starts the recording) */
    }
}

/* ---- the arp (FIZZ's ARP: its 17 patterns, RATE, RANGE, CHANCE, MODE, GATE, OCT DIST; not its lanes): the
 * selected track's pads go into it instead of out; it runs on the clock, playing or not */
static const uint8_t ARP_RATES[RFM_MOVE_ARP_RATES] = { 1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 20, 24, 32, 40, 48, 64 };
int rfmv_seq_arp_rate_of(int i) { return ARP_RATES[clampi(i, 0, RFM_MOVE_ARP_RATES - 1)]; }
void rfmv_seq_arp_default(rfm_move_arp_t *a)
{
    memset(a, 0, sizeof *a);                            /* (FIZZ's defaults; OFF: it is every track's) */
    a->pat = RFM_MOVE_AP_UP, a->rate = 6, a->range = 2, a->chance = 100, a->mode = RFM_MOVE_AM_OFF, a->gate = 90;
    a->odist = 12, a->quant = 10, a->reset = RFM_MOVE_AR_NORM, a->mlen = 16, a->tlen = 16;
}
/* a pattern's walk over n notes (by pitch): FIZZ's qd_mfx_arp_order */
static int arp_order(int pat, int n, uint8_t *out)
{
    int i, k = 0;
#define PUT(x) (out[k++] = (uint8_t)(x))
    switch (pat) {
    case RFM_MOVE_AP_UP: case RFM_MOVE_AP_RAND: case RFM_MOVE_AP_ROTH: case RFM_MOVE_AP_ASP: case RFM_MOVE_AP_RONC:
        for (i = 0; i < n; i++) PUT(i);
        break;
    case RFM_MOVE_AP_DN:
        for (i = n - 1; i >= 0; i--) PUT(i);
        break;
    case RFM_MOVE_AP_UPDN:
        for (i = 0; i < n; i++) PUT(i);
        for (i = n - 2; i >= 1; i--) PUT(i);
        break;
    case RFM_MOVE_AP_DNUP:
        for (i = n - 1; i >= 0; i--) PUT(i);
        for (i = 1; i <= n - 2; i++) PUT(i);
        break;
    case RFM_MOVE_AP_UANDD:
        for (i = 0; i < n; i++) PUT(i);
        for (i = n - 1; i >= 0; i--) PUT(i);
        break;
    case RFM_MOVE_AP_DANDU:
        for (i = n - 1; i >= 0; i--) PUT(i);
        for (i = 0; i < n; i++) PUT(i);
        break;
    case RFM_MOVE_AP_CON: case RFM_MOVE_AP_DIV: case RFM_MOVE_AP_CONDIV: {
        uint8_t c[8];
        int lo = 0, hi = n - 1, nc = 0;
        while (lo <= hi) {
            c[nc++] = (uint8_t)lo++;
            if (lo <= hi)
                c[nc++] = (uint8_t)hi--;
        }
        if (pat == RFM_MOVE_AP_DIV)
            for (i = nc - 1; i >= 0; i--) PUT(c[i]);
        else
            for (i = 0; i < nc; i++) PUT(c[i]);
        if (pat == RFM_MOVE_AP_CONDIV)
            for (i = nc - 2; i >= 1; i--) PUT(c[i]);
        break;
    }
    case RFM_MOVE_AP_HI1: case RFM_MOVE_AP_HI2:
        if (n == 1) {
            PUT(0);
            break;
        }
        for (i = n - 2; i >= 0; i--) PUT(n - 1), PUT(i);
        if (pat == RFM_MOVE_AP_HI2)
            for (i = 1; i <= n - 3; i++) PUT(n - 1), PUT(i);
        break;
    case RFM_MOVE_AP_LO1: case RFM_MOVE_AP_LO2:
        if (n == 1) {
            PUT(0);
            break;
        }
        for (i = 1; i < n; i++) PUT(0), PUT(i);
        if (pat == RFM_MOVE_AP_LO2)
            for (i = n - 2; i >= 2; i--) PUT(0), PUT(i);
        break;
    default: break;
    }
#undef PUT
    return k;
}
static void arp_build(rfm_move_t *m, int tr)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_arpst_t *s = &q->arps[tr];
    const int pat = q->tr[tr].arp.pat, n = s->n;
    int i, j;
    for (i = 0; i < n; i++)
        s->ord[i] = (uint8_t)i;
    for (i = 1; i < n; i++)                             /* by pitch */
        for (j = i; j > 0 && s->pitch[s->ord[j]] < s->pitch[s->ord[j - 1]]; j--) {
            const uint8_t x = s->ord[j];
            s->ord[j] = s->ord[j - 1], s->ord[j - 1] = x;
        }
    s->nseq = (uint8_t)arp_order(pat, n, s->seq);
    if (pat == RFM_MOVE_AP_RONC)
        for (i = n - 1; i > 0; i--) {                   /* (a shuffle: every note once) */
            const int x = (int)(rnd(q) % (uint32_t)(i + 1));
            const uint8_t t = s->seq[i];
            s->seq[i] = s->seq[x], s->seq[x] = t;
        }
}
static void arp_del(rfm_move_arpst_t *s, int i)         /* held note i out */
{
    const size_t k = (size_t)(s->n - i - 1);
    memmove(&s->pitch[i], &s->pitch[i + 1], k), memmove(&s->vel[i], &s->vel[i + 1], k);
    memmove(&s->src[i], &s->src[i + 1], k), memmove(&s->cnt[i], &s->cnt[i + 1], k);
    memmove(&s->coff[i], &s->coff[i + 1], k * sizeof s->coff[0]);
    s->n--;
}
/* (0.14.0, the owner's 2026-11-24: "Arp does not work for the sequenced notes") a note into track tr's arp: from a pad
 * (src 1) or the track's clip (src 2, held until coff); now: the tick the run would start from. 1: the arp took it */
static int arp_in(rfm_move_t *m, int tr, int note, int vel, int src, int32_t coff, int32_t now)
{
    rfm_move_seq_t *q = &m->seq;
    const rfm_move_arp_t *a = &q->tr[tr].arp;
    rfm_move_arpst_t *s = &q->arps[tr];
    int i;
    if (a->mode == RFM_MOVE_AM_OFF)
        return 0;
    if ((a->mode == RFM_MOVE_AM_HOLD || a->mode == RFM_MOVE_AM_1ST) && !s->down && s->n)
        s->n = 0, s->run = 0;                           /* (a latched set: the next note after every key is up) */
    for (i = 0; i < s->n && s->pitch[i] != note; i++) {}
    if (i == s->n && s->n < 8) {
        s->pitch[i] = (uint8_t)note, s->vel[i] = (uint8_t)vel, s->src[i] = 0, s->cnt[i] = 0, s->coff[i] = 0;
        s->n++;
    }
    if (i < s->n) {
        if (src == 1)
            s->src[i] |= 1;
        else {
            s->src[i] |= 2, s->fromclip = 1;
            if (s->cnt[i] < 255)
                s->cnt[i]++;
            if (s->cnt[i] == 1 || coff > s->coff[i])
                s->coff[i] = coff;
        }
    }
    s->down++;
    arp_build(m, tr);
    if (a->reset == RFM_MOVE_AR_NOTE)                   /* RESET NOTE: a new note starts it again */
        s->pos = s->oct = s->mpos = s->tpos = 0;
    if (!s->run) {                                      /* starts on QUANT's grid (0: at now; the song's bars while
                                                         * playing) */
        const int32_t ref = q->playing ? q->tl - q->T : 0;
        s->run = 1, s->pos = s->oct = s->steps = s->mpos = s->tpos = 0, s->last = 0xFF;
        s->lastn = 0, s->rate = a->rate;
        if (a->quant) {
            const int32_t Q = BAR / rfmv_seq_arp_rate_of(a->quant - 1), d = now - ref;
            s->t0 = ref + (d >= 0 ? (d + Q - 1) / Q * Q : -((-d) / Q) * Q);
        } else
            s->t0 = now;
        s->k = 0, s->next = s->t0;
    }
    return 1;
}
/* a holder of note let go (src 1 a pad, 2 the clip's notes) */
static void arp_let(rfm_move_t *m, int tr, int note, int src)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_arpst_t *s = &q->arps[tr];
    const int mode = q->tr[tr].arp.mode;
    int i, k = 1;
    for (i = 0; i < s->n && s->pitch[i] != note; i++) {}
    if (i < s->n) {
        if (src == 1)
            s->src[i] &= (uint8_t)~1;
        else
            k = s->cnt[i] ? s->cnt[i] : 1, s->cnt[i] = 0;
    }
    s->down = (uint8_t)(s->down > k ? s->down - k : 0);
    if (mode == RFM_MOVE_AM_ON || mode == RFM_MOVE_AM_ONCE || mode == RFM_MOVE_AM_OFF) {
        if (i < s->n && !(s->src[i] & 1) && !s->cnt[i])
            arp_del(s, i);
        arp_build(m, tr);
        if (!s->n)
            s->run = 0;
    }
}
int rfmv_seq_arp_on(rfm_move_t *m, int note, int vel)   /* the selected track's pads: 1, the arp took it */
{
    return arp_in(m, m->seq.sel_track, note, vel, 1, 0, m->seq.tl + 1);
}
void rfmv_seq_arp_off(rfm_move_t *m, int track, int note) { arp_let(m, track % RFM_MOVE_SEQ_TRACKS, note, 1); }
/* track tr's arp stopped: everything it holds let go, latched too (tr < 0: every track's) */
void rfmv_seq_arp_stop_t(rfm_move_t *m, int tr)
{
    int t;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (tr < 0 || t == tr)
            memset(&m->seq.arps[t], 0, sizeof m->seq.arps[t]);
}
/* every arp's pad notes let go, a set the pads latched too (0.14.0: what the clips hold plays on) */
void rfmv_seq_arp_stop(rfm_move_t *m)
{
    int t, i;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        rfm_move_arpst_t *s = &m->seq.arps[t];
        for (i = s->n - 1; i >= 0; i--) {
            s->src[i] &= (uint8_t)~1;
            if (!(s->src[i] & 2))
                arp_del(s, i);
        }
        for (i = 0, s->down = 0; i < s->n; i++)
            s->down = (uint8_t)(s->down + s->cnt[i]);
        arp_build(m, t);
        if (!s->n)
            s->run = 0;
    }
}
/* the clip's notes of track tr (tr < 0: every track's) out of its arp: the transport stopped, the clip launched or
 * stopped. A set they latched goes too; the pads' notes stay */
static void arp_clip_drop(rfm_move_t *m, int tr)
{
    int t, i;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        rfm_move_arpst_t *s = &m->seq.arps[t];
        if ((tr >= 0 && t != tr) || !s->fromclip)
            continue;
        for (i = s->n - 1; i >= 0; i--) {
            s->cnt[i] = 0, s->src[i] &= (uint8_t)~2;
            if (!s->src[i])
                arp_del(s, i);
        }
        s->down = 0, s->fromclip = 0;
        for (i = 0; i < s->n; i++)
            s->down = (uint8_t)(s->down + (s->src[i] & 1));
        arp_build(m, t);
        if (!s->n)
            s->run = 0;
    }
}
/* a clip's note (track_tick): to the firmware, or (0.14.0) into the track's arp while it is on, held for its length */
static void clip_note(rfm_move_t *m, int tr, int note, int vel, int len, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    if (q->hush)
        return;
    if (!arp_in(m, tr, note, vel, 2, q->tl + (len < 1 ? 1 : len), q->tl))   /* (an arp's notes: kw 0) */
        note_on(m, tr, note, vel, len, kw);
}

/* one step (FIZZ's arp_step): the pattern's next note through the MOD lane (play, rest, tie, repeat, low, high,
 * power chord, chord, the n-th played) and the TRANSPOSE lane, each its own length; RESET MPAT / TPAT start the
 * pattern again as a lane comes round */
static void arp_step(rfm_move_t *m, int atr)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_arpst_t *s = &q->arps[atr];
    const rfm_move_arp_t *a = &q->tr[atr].arp;
    const int n = s->n, range = clampi(a->range, 1, 8), mlen = clampi(a->mlen, 1, 16), tlen = clampi(a->tlen, 1, 16);
    int idx, mod, tr, ties = 0, i, np = 0, pitch[8 + 2], pads = 0;
    if (!n || !s->nseq) {
        s->run = 0;
        return;
    }
    if ((a->mode == RFM_MOVE_AM_ONCE || a->mode == RFM_MOVE_AM_1ST) && s->steps >= s->nseq * range) {
        s->run = 0;
        return;
    }
    s->steps++;
    if (s->pos >= s->nseq) {                            /* a pass ends: the next octave */
        s->pos = 0;
        if (++s->oct >= range)
            s->oct = 0;
        if (a->pat == RFM_MOVE_AP_RONC)
            arp_build(m, atr);
    }
    mod = a->lane[0][s->mpos % mlen], tr = a->lane[1][s->tpos % tlen];
    for (i = 1; i < mlen && a->lane[0][(s->mpos + i) % mlen] == RFM_MOVE_AL_TIE; i++)
        ties++;
    switch (a->pat) {
    case RFM_MOVE_AP_RAND: idx = (int)(rnd(q) % (uint32_t)n); break;
    case RFM_MOVE_AP_ROTH:
        idx = (int)(rnd(q) % (uint32_t)n);
        if (n > 1 && idx == s->last)
            idx = (idx + 1 + (int)(rnd(q) % (uint32_t)(n - 1))) % n;
        break;
    case RFM_MOVE_AP_ASP: idx = -1 - (s->pos % n); break;   /* (as played) */
    default: idx = s->seq[s->pos % s->nseq]; break;
    }
    s->last = (uint8_t)idx;
    {
        const int lo = s->pitch[s->ord[0]], hi = s->pitch[s->ord[n - 1]], hp = n == 1 ? hi + 12 : hi;
        const int dir = a->down ? -1 : 1;               /* (0.14.0: Octaves down) */
        const int e = idx < 0 ? s->pitch[-1 - idx] : s->pitch[s->ord[idx]], on = s->oct * a->odist * dir;
        switch (mod) {
        case RFM_MOVE_AL_PLAY: pitch[np++] = e + on + tr; break;
        case RFM_MOVE_AL_REST: case RFM_MOVE_AL_TIE: break;
        case RFM_MOVE_AL_REPEAT:
            for (i = 0; i < s->lastn; i++)
                pitch[np++] = s->lastp[i];
            break;
        case RFM_MOVE_AL_LO: pitch[np++] = lo - 12 + tr; break;
        case RFM_MOVE_AL_HI: pitch[np++] = hp + 12 + tr; break;
        case RFM_MOVE_AL_PWR: pitch[np++] = lo + 12 * s->oct * dir + tr, pitch[np++] = hp + 12 * s->oct * dir + tr; break;
        case RFM_MOVE_AL_CHORD:
            for (i = 0; i < n; i++)
                pitch[np++] = s->pitch[s->ord[i]] + 12 * s->oct * dir + tr;
            break;
        default:                                        /* the n-th note played */
            if (mod - RFM_MOVE_AL_N1 < n)
                pitch[np++] = s->pitch[mod - RFM_MOVE_AL_N1] + on + tr;
            break;
        }
    }
    s->pos++;
    s->mpos = (uint16_t)((s->mpos + 1) % mlen);
    s->tpos = (uint16_t)((s->tpos + 1) % tlen);
    if ((a->reset == RFM_MOVE_AR_MPAT && s->mpos == 0) || (a->reset == RFM_MOVE_AR_TPAT && s->tpos == 0))
        s->pos = 0, s->oct = 0;
    for (i = 0; i < n; i++)
        pads |= s->src[i] & 1;
    if (!np || (!pads && !rfmv_seq_audible(m, atr)))   /* (0.14.0, the owner's: no CHANCE: every step plays; the
                                                         * clip's notes on a muted track: silent, as the clip) */
        return;
    {
        const int steplen = BAR / rfmv_seq_arp_rate_of(a->rate);
        const int len = steplen * clampi(a->gate, 2, 200) / 100 * (1 + ties), vel = s->vel[0];
        if (mod != RFM_MOVE_AL_REPEAT)
            s->lastn = 0;
        for (i = 0; i < np; i++) {
            if (pitch[i] < 0 || pitch[i] > 127)
                continue;
            if (mod != RFM_MOVE_AL_REPEAT && s->lastn < 8)
                s->lastp[s->lastn++] = (uint8_t)pitch[i];
            note_on(m, atr, pitch[i], vel, len < 1 ? 1 : len, 0);   /* (0.14.0: never recorded: the clip takes what was
                                                         * played, the arp plays it back) */
        }
    }
}
/* the clip's notes that end now let go of their arps (before this tick's notes come in, as note offs before ons) */
static void arp_ends(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    int t, i;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        rfm_move_arpst_t *s = &q->arps[t];
        for (i = s->n - 1; i >= 0; i--)
            if (i < s->n && s->cnt[i] && s->coff[i] <= q->tl)
                arp_let(m, t, s->pitch[i], 2);
    }
}
/* (0.14.0: every track's arp, after the clips' notes of this tick came in) */
static void arp_tick(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    int t;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        rfm_move_arpst_t *s = &q->arps[t];
        const rfm_move_arp_t *a = &q->tr[t].arp;
        if (!s->n && !s->run)
            continue;
        if (a->mode == RFM_MOVE_AM_OFF) {               /* (switched off: nothing of it left) */
            memset(s, 0, sizeof *s);
            continue;
        }
        if (!s->run)
            continue;
        if (s->rate != a->rate) {                       /* (0.14.0, the owner's "Changing Arp rate breaks the arp from
                                                         * working right until you retrigger the notes") RATE turned
                                                         * while it runs: the walk goes on from the run's start at the
                                                         * new rate, the next note the first of that grid after now.
                                                         * Was: its k notes counted at the new rate (k x BAR / rate):
                                                         * slower, the next note bars away; faster, one every tick */
            const int r = rfmv_seq_arp_rate_of(a->rate);
            const int64_t k = q->tl >= s->t0 ? (int64_t)(q->tl - s->t0) * r / BAR + 1 : 0;
            s->rate = a->rate, s->k = (int32_t)k;
            s->next = s->t0 + (int32_t)(k * BAR / r);
        }
        if (q->tl < s->next)
            continue;
        arp_step(m, t);
        s->k++;
        s->next = s->t0 + (int32_t)((int64_t)s->k * BAR / rfmv_seq_arp_rate_of(s->rate));
    }
}

static void tick(rfm_move_t *m, uint32_t frame)
{
    rfm_move_seq_t *q = &m->seq;
    int i = 0;
    q->frame = frame;
    q->tl++;
    if (q->start_pending == 1 || (q->start_pending == 2 && q->tl % BAR == 0) ||
        (q->start_pending == 3 && --q->count_in <= 0))
        begin(m);
    while (i < q->nsnd)                                 /* note offs before note ons */
        if (q->snd[i].off <= q->tl)
            snd_off(m, i);
        else
            i++;
    arp_ends(m);                                        /* (0.14.0: the clips' notes ending now leave their arps) */
    if (q->metro && q->start_pending == 3 && q->count_in > 0 && (q->count_in - 1) % (BAR / 4) == 0)
        rfmv_emit(m, RFM_MOVE_ACT_CLICK, 0, 0, 0, (q->count_in - 1) % BAR == 0);   /* (the count-in's beats; each bar's
                                                         * first accented) */
    if (q->playing && m->clk_on && !q->following && (q->T + 1) % 4 == 0)
        clk_out(m, 0xF8);                               /* (0.9.0: 24 PPQN, the first with Start) */
    else if (!q->playing && !q->following && q->tl % 4 == 0 && rfmv_tk_on(m))
        clk_to(m, 0xF8, (uint8_t)(rfm_move_tk_shown(m) + 1));   /* (0.17.0) a takeover shown, stopped: the clock
                                                         * goes on to its firmware alone, so it follows the Move's tempo
                                                         * (shown, and ready at Play) and knows the Move leads */
    if (q->playing)
        play_tick(m, ++q->T);
    arp_tick(m);                                        /* (0.14.0: after the clips, so their notes feed it this tick) */
    q->jr_n = 0;
}

void rfmv_seq_start(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    if (q->playing || q->start_pending)
        return;
    q->start_pending = q->following ? 2 : 1;            /* following: at the external clock's next bar */
}

/* Rec from stopped (Move's count-in): the transport starts a bar from now; following an external clock, at its
 * next bar (as Play) */
void rfmv_seq_count_in(rfm_move_t *m) { rfmv_seq_count_in_bars(m, 1); }
/* (looper round 2) the looper's Count-in: 1 or 2 bars */
void rfmv_seq_count_in_bars(rfm_move_t *m, int bars)
{
    rfm_move_seq_t *q = &m->seq;
    if (q->playing || q->start_pending)
        return;
    if (q->following) {
        rfmv_seq_start(m);
        return;
    }
    q->start_pending = 3, q->count_in = (int16_t)((bars > 1 ? 2 : 1) * BAR + 1), q->cin_go = 1;   /* (the first tick is due at once:
                                                         * the bars of ticks to T 0) */
}

static void rec_finish(rfm_move_t *m, int pad);

/* Shift + Play (Move's retrigger): every playing clip from its start, at once (following: the clock's next bar) */
void rfmv_seq_restart(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    const uint8_t rec = q->rec;
    if (!q->playing) {
        rfmv_seq_start(m);
        return;
    }
    rfmv_seq_stop(m);
    q->rec = rec;
    rfmv_seq_start(m);
}

void rfmv_seq_stop(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    int t, p;
    rfmv_inst_release(m, -1);                           /* (2026-11-29: the knobs' own values) */
    for (p = 0; p < RFM_MOVE_NPADS; p++)
        if (q->recn[p].on)
            rec_finish(m, p);
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        rfm_move_track_t *tr = &q->tr[t];
        if (tr->grow == 1) {                            /* (the pages it reached; a page just begun counts) */
            const int lo = tr->active >= 0 ? q->lstart[SEQ_CLIP(t, tr->active)] : 0;
            grow_finish(m, t, q->playing && tr->pos >= 0 ? (tr->pos - lo) / RFM_MOVE_SEQ_PAGE + 1 : 1);
        }
        tr->grow = 0, tr->grow_stop = 0, tr->pos = -1;
        if (tr->queued != SEQ_NONE) {                   /* a pending launch happens now */
            tr->active = tr->queued == SEQ_STOP ? -1 : tr->queued;
            if (tr->active >= 0)
                tr->sel = tr->active;
            tr->queued = SEQ_NONE;
        }
    }
    if (q->arec >= 2)                                   /* (a loop being recorded ends with the transport) */
        rfmv_emit(m, RFM_MOVE_ACT_AUDIO_REC, (int)((q->T - q->arec_T + BAR - 1) / BAR), 0, 0, 0);
    if (m->clk_on)
        clk_out(m, 0xFC), m->clk_on = 0;                /* (0.9.0: Stop to every firmware) */
    q->playing = 0, q->start_pending = 0, q->rec = 0, q->srec = 0, q->arec = 0;
    rfmv_seq_release(m, -1);
}

void rfmv_seq_launch(rfm_move_t *m, int track, int scene)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[track];
    if (scene >= 0)
        t->sel = (int8_t)scene;
    if (!q->playing && !q->start_pending) {
        rfmv_seq_release(m, track);
        t->active = (int8_t)scene, t->queued = SEQ_NONE, t->t0 = 0, t->pos = -1;
        if (scene < 0)
            t->grow = 0;
        return;
    }
    if (q->playing && !t->grow && rfmv_seq_lq_of(m, track, scene) == RFM_MOVE_LQ_INSTANT) {
        rfmv_seq_launch_now(m, track, scene);           /* (0.12.0: Instant: nothing waits) */
        return;
    }
    t->queued = (int8_t)(scene < 0 ? SEQ_STOP : scene);
}
/* a clip launched now, not at the bar: in phase with the bar the song is in (stopped: as a launch) */
void rfmv_seq_launch_now(rfm_move_t *m, int track, int scene)   /* (0.11.0) scene -1: the track stops now */
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[track];
    if (!q->playing) {
        rfmv_seq_launch(m, track, scene);
        return;
    }
    rfmv_seq_release(m, track);
    t->queued = SEQ_NONE, t->grow = 0;
    if (scene < 0) {
        t->active = -1, t->pos = -1;
        return;
    }
    t->active = (int8_t)scene, t->sel = (int8_t)scene;
    t->t0 = q->T - q->T % BAR, t->pos = -1;
    seek(m, track, q->T);
}
/* a scene (a row across the 16 tracks): its clips launched, the tracks with none there stopped; now: not at the bar */
static void launch_scene(rfm_move_t *m, int scene, int now)
{
    int t;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        const int to = rfmv_seq_clip_has(m, SEQ_CLIP(t, scene)) ? scene : -1;
        if (now)
            rfmv_seq_launch_now(m, t, to);
        else
            rfmv_seq_launch(m, t, to);
    }
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        m->seq.tr[t].sel = (int8_t)scene;
}
void rfmv_seq_launch_scene(rfm_move_t *m, int scene) { launch_scene(m, scene, 0); }
void rfmv_seq_launch_scene_now(rfm_move_t *m, int scene) { launch_scene(m, scene, 1); }
/* (0.11.0) a scene stopped: every track that plays its clip, or is about to (at the bar; now: at once). Tracks stopped */
int rfmv_seq_stop_scene(rfm_move_t *m, int scene, int now)
{
    rfm_move_seq_t *q = &m->seq;
    int t, n = 0;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++) {
        const rfm_move_track_t *tr = &q->tr[t];
        if (tr->queued == scene || (tr->active == scene && rfmv_seq_clip_has(m, SEQ_CLIP(t, scene)) && tr->queued != SEQ_STOP) ||
            (now && tr->active == scene && tr->queued == SEQ_STOP)) {
            if (now)
                rfmv_seq_launch_now(m, t, -1);
            else
                rfmv_seq_launch(m, t, -1);
            n++;
        }
    }
    return n;
}
/* solo: while any track is soloed only the soloed ones sound */
void rfmv_seq_solo(rfm_move_t *m, int track, int on)
{
    rfm_move_seq_t *q = &m->seq;
    int t;
    q->tr[track].solo = (uint8_t)!!on;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (!rfmv_seq_audible(m, t))
            rfmv_seq_release(m, t);
    rfmv_seq_dirty(m);
}
int rfmv_seq_audible(const rfm_move_t *m, int track)
{
    const rfm_move_seq_t *q = &m->seq;
    int t, any = 0;
    if (q->tr[track].mute)
        return 0;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS && !any; t++)
        any = q->tr[t].solo;
    return !any || q->tr[track].solo;
}
void rfmv_seq_mute(rfm_move_t *m, int track, int on)
{
    m->seq.tr[track].mute = (uint8_t)!!on;
    if (on)
        rfmv_seq_release(m, track);
    rfmv_seq_dirty(m);
}

double rfm_move_seq_pos(const rfm_move_t *m, double *per_frame)
{
    const rfm_move_seq_t *q = &m->seq;
    const double den = (double)q->den_rate * 600.0;
    if (per_frame)
        *per_frame = den > 0 ? q->num_last / den : 0.0;
    if (!q->playing || den <= 0)
        return -1.0;
    return q->T + (double)q->ph / den;
}

int rfmv_seq_now_tick(const rfm_move_t *m)
{
    const rfm_move_seq_t *q = &m->seq;
    const uint64_t den = (uint64_t)q->den_rate * 600u;
    if (!q->playing)
        return -1;
    return q->T + (den && q->ph * 2 >= den ? 1 : 0);
}
int rfmv_seq_clip_pos(const rfm_move_t *m, int track)
{
    const rfm_move_seq_t *q = &m->seq;
    const rfm_move_track_t *t = &q->tr[track];
    return q->playing && t->active >= 0 && t->pos >= 0 ? t->pos : -1;
}
int rfmv_seq_clip_tick(const rfm_move_t *m, int track)   /* (24 a step, whatever the rate) */
{
    const rfm_move_seq_t *q = &m->seq;
    const rfm_move_track_t *t = &q->tr[track];
    return q->playing && t->active >= 0 && t->pos >= 0 && t->tps ? t->pos * TPS + t->sub * TPS / t->tps : -1;
}
/* ================================================================ the clock === */
static int ext_bpm10(const rfm_move_seq_t *q)
{
    return q->ext_period_us ? (int)(25000000u / q->ext_period_us) : q->bpm10;
}
int rfm_move_seq_bpm10(const rfm_move_t *m) { return m->seq.following ? ext_bpm10(&m->seq) : m->seq.bpm10; }
int rfm_move_seq_following(const rfm_move_t *m) { return m->seq.following; }

void rfm_move_seq_set_bpm(rfm_move_t *m, int bpm10)
{
    bpm10 = clampi(bpm10, RFM_MOVE_SEQ_BPM10_MIN, RFM_MOVE_SEQ_BPM10_MAX);
    if (bpm10 != m->seq.bpm10) {
        m->seq.bpm10 = (uint16_t)bpm10;
        rfmv_seq_dirty(m);
    }
}

static void follow(rfm_move_seq_t *q)
{
    q->ext_arm = 0, q->ext_arm_n = 0;
    if (q->following)
        return;
    q->following = 1, q->ext_stall = 0;
    q->ext_clocks = q->tl >= 0 ? q->tl / 4 - 1 : -1;    /* the next clock is the next 4 ticks */
    q->ext_win_n = -1;
}

/* (0.5.5) AUTO follows a clock master only: a start, then EXT_ARM_CLOCKS steady clocks at a tempo from 20 to 300
 * BPM. A firmware's own FA / FC (a looper's play and stop) with no clock stream never takes the transport. */
#define EXT_ARM_CLOCKS 24
#define EXT_GAP_MAX_US 125000u                          /* 20 BPM */
#define EXT_GAP_MIN_US 8333u                            /* 300 BPM (the average over the clocks) */
#define EXT_STALL_US 500000u
#define EXT_CATCHUP_MAX 12                              /* ticks (3 clocks) a block may catch up out loud */

void rfm_move_seq_set_clock(rfm_move_t *m, int mode)
{
    rfm_move_seq_t *q = &m->seq;
    if (mode < 0 || mode > RFM_MOVE_CLOCK_EXTERNAL)
        return;
    q->clock_mode = (uint8_t)mode;
    q->ext_arm = 0, q->ext_arm_n = 0;
    if (mode != RFM_MOVE_CLOCK_EXTERNAL)                /* (0.5.5: AUTO waits for a master's clocks again) */
        q->following = 0;
    else if (mode == RFM_MOVE_CLOCK_EXTERNAL)
        follow(q);
    rfmv_seq_dirty(m);
}

void rfm_move_seq_play(rfm_move_t *m, int on)
{
    if (on)
        rfmv_seq_start(m);
    else
        rfmv_seq_stop(m);
    rfmv_say_check(m);
}

/* the clock jumps (start, song position): what sounds ends, the capture's times are void */
static void relocate(rfm_move_t *m, int32_t tl, int32_t clocks)
{
    rfm_move_seq_t *q = &m->seq;
    rfmv_seq_release(m, -1);
    q->tl = tl, q->ext_clocks = clocks, q->ext_win_n = -1;
    q->ncap = 0;
}

/* (0.17.0, the owner's "ChoralRoot takeover should always match the RemoteFM1 tempo and sync the playhead") a takeover
 * shown, the clock not EXT: the Move leads. Its firmware gets the sequencer's clock (Start, 24 PPQN, Stop; stopped,
 * the clock alone: tick), and what it sends asks the Move's transport: Start (from stopped: Play; playing: from the
 * top, Shift + Play), Continue (Play), Stop; its own clock and song position are not followed (0.8.1 .. 0.16: they
 * led, and the looper's and the kit's time, the Move's, fought them). RFM_MOVE_TEMPO_REQ: the tempo it asks for */
static void tk_transport(rfm_move_t *m, const uint8_t *msg, int n)
{
    rfm_move_seq_t *q = &m->seq;
    if (msg[0] >= 0xFA && msg[0] <= 0xFC && m->tk_play_tl && q->tl - m->tk_play_tl < BAR / 8)
        return;                                         /* (FW Play on Both did it: its own answer to that Play) */
    switch (msg[0]) {
    case 0xFA:
        if (!q->playing) {
            rfm_move_seq_play(m, 1);
            break;
        }
        rfmv_seq_restart(m);
        rfmv_say_check(m);
        break;
    case 0xFB: rfm_move_seq_play(m, 1); break;
    case 0xFC:
        if (q->playing || q->start_pending)
            rfm_move_seq_play(m, 0);
        break;
    case 0xF0:
        if (n == RFM_MOVE_TEMPO_REQ_LEN && !memcmp(msg, RFM_MOVE_TEMPO_REQ, 4) && msg[6] == 0xF7)
            rfm_move_seq_set_bpm(m, (msg[4] & 127) << 7 | (msg[5] & 127));
        break;
    default: break;                                     /* (F8, F2: the Move's clock is the one) */
    }
}

void rfm_move_seq_midi_in(rfm_move_t *m, const uint8_t *msg, int n)
{
    rfm_move_seq_t *q = &m->seq;
    if (msg && n >= 1 && q->clock_mode != RFM_MOVE_CLOCK_EXTERNAL && rfmv_tk_on(m)) {
        tk_transport(m, msg, n);
        return;
    }
    if (!msg || n < 1 || q->clock_mode == RFM_MOVE_CLOCK_INTERNAL || msg[0] == 0xF0)
        return;
    q->frame = 0;
    switch (msg[0]) {
    case 0xF8: {
        int32_t target;
        if (q->clock_mode == RFM_MOVE_CLOCK_AUTO && !q->following) {
            if (!q->ext_arm)
                break;                                  /* (0.5.1) AUTO: a clock with no start (FA / FB) is not
                                                         * followed: a firmware that sends clock unasked, at its own
                                                         * tempo, does not take the sequencer over */
            if (q->ext_arm_n > 0 && q->now_us - q->ext_arm_last_us > EXT_GAP_MAX_US)
                q->ext_arm_n = 0;                       /* (0.5.5: a gap: the count starts again) */
            if (q->ext_arm_n++ == 0)
                q->ext_arm_us = q->now_us;
            q->ext_arm_last_us = q->now_us;
            if (q->ext_arm_n < EXT_ARM_CLOCKS)
                break;
            {
                const uint64_t per = (q->now_us - q->ext_arm_us) / (uint64_t)(EXT_ARM_CLOCKS - 1);
                const int32_t k = q->ext_arm_n, kind = q->ext_arm;
                if (per < EXT_GAP_MIN_US) {             /* a burst, not a tempo: count again */
                    q->ext_arm_n = 0;
                    break;
                }
                follow(q);                              /* a master: its transport, from its next bar */
                rfmv_seq_stop(m);
                if (kind == 2)
                    relocate(m, (int32_t)q->spp * TPS + (k - 1) * 4, (int32_t)q->spp * 6 + k - 1);
                else
                    relocate(m, (k - 1) * 4, k - 1);
                q->ext_period_us = (uint32_t)per, q->ext_last_us = q->now_us;
                q->ext_win_n = k - 1, q->ext_win_us = q->now_us;
                q->start_pending = 2;
            }
            break;
        }
        follow(q);
        if (q->ext_stall)                               /* (0.5.5: the clock is back) */
            q->ext_stall = 0;
        q->ext_last_us = q->now_us;
        q->ext_clocks++;
        if (q->ext_win_n < 0 || q->ext_clocks < q->ext_win_n)
            q->ext_win_n = q->ext_clocks, q->ext_win_us = q->now_us;
        else if (q->ext_clocks - q->ext_win_n >= (q->ext_period_us ? 24 : 6) && q->now_us > q->ext_win_us) {
            q->ext_period_us = (uint32_t)((q->now_us - q->ext_win_us) / (uint64_t)(q->ext_clocks - q->ext_win_n));
            q->ext_win_n = q->ext_clocks, q->ext_win_us = q->now_us;
        }
        target = q->ext_clocks * 4;
        while (q->tl < target) {                        /* catch up: this clock is due now */
            q->hush = q->ext_cu >= EXT_CATCHUP_MAX;     /* (0.5.5: a burst jumps ahead without sounding the
                                                         * steps it skips) */
            if (!q->hush)
                q->ext_cu++;
            tick(m, 0);
        }
        q->hush = 0;
        q->ph = 0;
        break;
    }
    case 0xFA:                                          /* start: bar 1 on the next clock */
        if (q->clock_mode == RFM_MOVE_CLOCK_AUTO && !q->following) {
            q->ext_arm = 1, q->ext_arm_n = 0;           /* (0.5.5: a master only once its clocks come) */
            break;
        }
        follow(q);
        q->ext_run = 1;
        rfmv_seq_stop(m);
        relocate(m, -1, -1);
        q->start_pending = 2;
        break;
    case 0xFB:                                          /* continue: from the song position, at its next bar */
        if (q->clock_mode == RFM_MOVE_CLOCK_AUTO && !q->following) {
            q->ext_arm = 2, q->ext_arm_n = 0;
            break;
        }
        follow(q);
        q->ext_run = 1;
        if (!q->playing) {
            relocate(m, (int32_t)q->spp * TPS - 1, (int32_t)q->spp * 6 - 1);
            q->start_pending = 2;
        }
        break;
    case 0xFC:
        q->ext_run = 0, q->ext_arm = 0, q->ext_arm_n = 0;
        if (q->following)
            rfmv_seq_stop(m);
        if (q->clock_mode == RFM_MOVE_CLOCK_AUTO)
            q->following = 0;                           /* (0.5.1: AUTO, stopped: ours again at once) */
        break;
    case 0xF2:
        if (n >= 3) {
            q->spp = (uint16_t)((msg[1] & 127) | (msg[2] & 127) << 7);
            if (q->following && !q->playing)
                relocate(m, (int32_t)q->spp * TPS - 1, (int32_t)q->spp * 6 - 1);
        }
        break;
    default: break;
    }
}

void rfm_move_seq_advance(rfm_move_t *m, uint32_t frames, uint32_t rate)
{
    rfm_move_seq_t *q = &m->seq;
    uint64_t den, num, cur = 0;
    int32_t cap;
    if (!rate)
        return;
    rfmv_fwp_ctx(m);                                    /* (0.14.0: a host's load or slot change ends the FM-1 page's
                                                         * lock too) */
    rfmv_inst_flush(m);                                 /* (2026-11-29: an instrument's knobs, the same way) */
    rfmv_ep_flush(m);                                   /* (0.14.0: the ENGINE knobs' turns since the last call, one SET
                                                         * per parameter, at frame 0) */
    if (q->den_rate != rate) {                          /* a new rate: the progress kept in proportion */
        if (q->den_rate)
            q->ph = q->ph * rate / q->den_rate;
        q->den_rate = rate;
    }
    den = (uint64_t)rate * 600u;
    num = (uint64_t)(q->following ? clampi(ext_bpm10(q), 10, 30000) : q->bpm10) * 96u;
    q->num_last = (uint32_t)num;
    cap = q->following ? q->ext_clocks * 4 + 3 : INT32_MAX;
    if (q->start_pending == 1 || (q->start_pending == 3 && q->cin_go))
        q->ph = den, q->cin_go = 0;                     /* Play (or a count-in): the first tick is due at once */
    for (;;) {
        uint64_t need;
        if (q->ph >= den) {
            if (q->tl >= cap) {                         /* following: wait for the next clock */
                q->ph = den;
                break;
            }
            tick(m, (uint32_t)cur);
            q->ph -= den;
            continue;
        }
        need = (den - q->ph + num - 1) / num;
        if (cur + need >= frames) {                     /* (a tick at `frames` is the next call's frame 0) */
            q->ph += (frames - cur) * num;
            break;
        }
        cur += need;
        q->ph += need * num;
    }
    q->frame = 0;
    q->us_rem += (uint64_t)frames * 1000000u;
    q->now_us += q->us_rem / rate;
    q->us_rem %= rate;
    q->ext_cu = 0;
    if (q->following && q->now_us - q->ext_last_us > EXT_STALL_US) {
        if (q->clock_mode == RFM_MOVE_CLOCK_AUTO)
            q->following = 0, q->ext_run = 0;           /* the external clock is gone: ours again */
        else if (!q->ext_stall && (q->playing || q->start_pending)) {
            q->ext_stall = 1;                           /* (0.5.5) EXT: nothing hangs; the position holds until
                                                         * the clocks come back */
            rfmv_seq_release(m, -1), rfmv_inst_release(m, -1);
        }
    }
    rfmv_seq_ui_poll(m);
    rfmv_pfw_poll(m);                                   /* (0.13.0: a project's firmwares: the time limit, its edits) */
    rfmv_proj_poll(m);
    rfmv_fw_poll(m);                                    /* (0.4.0: the library's FW_LIBRARY, debounced) */
    rfmv_inst_sync(m);                                  /* (2026-11-29) */
    rfmv_ep_sync(m, 1);                                 /* (0.14.0: the ENGINE page after the host's ep1 calls) */
    rfmv_smp_poll(m);                                   /* (0.15.0, stage 2: the sampler's Trim zoom, timed) */
    rfmv_kit_poll(m);                                   /* (stage 3a: the kit's timed parts) */
    rfmv_loop_poll(m);                                  /* (looper stage 1) */
    rfmv_say_tick(m);                                  /* (0.6.0: speech: the transport, popups the clock brings up) */
}

/* ================================================================ recording, capture, tap === */
void rfm_move_seq_set_lead_us(rfm_move_t *m, uint32_t us) { m->seq.lead_us = us > 1000000u ? 1000000u : us; }

/* the host's lead in 16ths of a tick at the tempo in use */
static int32_t lead16(const rfm_move_t *m)
{
    return (int32_t)((uint64_t)m->seq.lead_us * (uint64_t)rfm_move_seq_bpm10(m) * 96u * 16u / 600000000u);
}
/* the fraction of the tick in progress, in 16ths */
static int32_t frac16(const rfm_move_seq_t *q)
{
    const uint64_t den = (uint64_t)q->den_rate * 600u;
    return den ? (int32_t)(q->ph * 16u / den) : 0;
}
/* the timeline tick of what is heard now (the host's lead taken off), rounded */
static int32_t tl_now(const rfm_move_t *m)
{
    return (int32_t)(((int64_t)m->seq.tl * 16 + frac16(&m->seq) - lead16(m) + 8) >> 4);
}
/* .. the song tick (-1 not playing) */
static int32_t T_now(const rfm_move_t *m)
{
    const rfm_move_seq_t *q = &m->seq;
    int32_t T;
    if (!q->playing)
        return -1;
    T = (int32_t)(((int64_t)q->T * 16 + frac16(q) - lead16(m) + 8) >> 4);
    return T < 0 ? 0 : T;
}

static void cap_push(rfm_move_t *m, int note, int vel, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_cap_t *c = &q->cap[q->cap_head];
    c->t = tl_now(m), c->note = (uint8_t)note, c->vel = (uint8_t)vel, c->kw = (int8_t)kw;
    q->cap_head = (uint16_t)((q->cap_head + 1) % RFM_MOVE_SEQ_CAPTURE);
    if (q->ncap < RFM_MOVE_SEQ_CAPTURE)
        q->ncap++;
}

/* where a note played now goes in the track's playing clip: the step nearest what was heard and its micro */
static void rec_pos_r(rfm_move_t *m, int tr, int arp, int *step, int *micro)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[tr];
    int32_t r;
    if (t->pos < 0)
        seek(m, tr, q->T < t->t0 ? t->t0 : q->T);
    r = arp ? ((int32_t)t->sub + 1) * 16                /* (the arp's note: the tick about to play, exactly) */
            : (int32_t)t->sub * 16 + frac16(q) - lead16(m);
    if (r * 2 >= (int32_t)t->tps * 16) {                /* nearer the next step: early for it */
        if (t->next < 0)
            choose(m, tr);
        *step = t->next;
        r -= (int32_t)t->tps * 16;
    } else
        *step = t->pos;
    *micro = clampi((int)((r * 24 + (r >= 0 ? 1 : -1) * t->tps * 8) / ((int32_t)t->tps * 16)), -TPS / 2, TPS / 2 - 1);
}

static void rec_pos(rfm_move_t *m, int tr, int *step, int *micro) { rec_pos_r(m, tr, 0, step, micro); }

static void rec_start_note(rfm_move_t *m, int pad, int clip, int step, int micro, int note, int vel, int32_t T, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_recnote_t *r = &q->recn[pad];
    const uint16_t g = q->group;
    q->group = q->rec_group;
    {
        int lo;
        const int e = rfmv_seq_range(m, clip, step, &lo) == lo;
        rfmv_seq_note_put_w(m, clip, step, note, vel, TPS, micro, kw);   /* (its length at the release) */
        if (e)
            rfmv_seq_tdef_apply(m, clip, step, 0);     /* (a new step: the track's default trigs) */
    }
    q->group = g;
    {
        const int i = rfmv_seq_find(m, clip, step, note);
        if (i >= 0)
            q->notes[i].rsv = q->take;                  /* (this take's: Replace keeps it) */
    }
    r->t = T, r->clip = (uint8_t)clip, r->step = (uint8_t)step, r->micro = (int8_t)micro;
    r->note = (uint8_t)note, r->vel = (uint8_t)vel, r->on = 1, r->kw = (int8_t)kw;
}

/* Sample armed: the first note starts the take (the selected clip cleared; stopped: the transport from it) */
static void srec_start(rfm_move_t *m, int pad, int note, int vel, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    const int tr = q->sel_track;
    rfm_move_track_t *t = &q->tr[tr];
    const int clip = SEQ_CLIP(tr, t->sel);
    const uint16_t g = (rfmv_seq_group(m), q->group);
    q->rec_group = g;
    rfmv_seq_release(m, tr);
    rfmv_seq_clip_clear(m, clip);
    rfmv_seq_clip_make(m, clip, 1);
    q->rec = 1, q->srec = 2;
    t->queued = SEQ_NONE, t->grow = 1, t->grow_stop = 0, t->active = t->sel, t->pos = -1, t->next = -1;
    if (!q->playing) {                                  /* the note is the clip's first step, the transport starts */
        t->t0 = 0;
        rfmv_seq_start(m);
        rec_start_note(m, pad, clip, 0, 0, note, vel, 0, kw);
        return;
    }
    {
        const int32_t T = T_now(m);
        int step, micro;
        t->t0 = T - T % BAR;                            /* playing: from this bar */
        rec_pos(m, tr, &step, &micro);
        rec_start_note(m, pad, clip, step, micro, note, vel, T, kw);
    }
}

void rfmv_seq_pad_on(rfm_move_t *m, int pad, int note, int vel) { rfmv_seq_pad_on_w(m, pad, note, vel, 0); }
void rfmv_seq_pad_on_w(rfm_move_t *m, int pad, int note, int vel, int kw)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_track_t *t = &q->tr[q->sel_track];
    int step, micro, clip;
    cap_push(m, note, vel, kw);
    if (pad < 0 || pad >= RFM_MOVE_NPADS)
        return;
    if (q->srec == 1) {
        srec_start(m, pad, note, vel, kw);
        return;
    }
    if (!q->rec || !q->playing)
        return;
    if (t->active < 0) {                                /* no clip playing: the edited one starts, on the bar */
        const int32_t T = T_now(m);
        t->active = t->sel, t->t0 = T - T % BAR, t->pos = -1, t->queued = SEQ_NONE;
    }
    clip = SEQ_CLIP(q->sel_track, t->active);
    rec_pos(m, q->sel_track, &step, &micro);
    rec_start_note(m, pad, clip, step, micro, note, vel, T_now(m), kw);
}

/* the note's length, at its release (it went in at the press) */
static void rec_finish(rfm_move_t *m, int pad)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_recnote_t *r = &q->recn[pad];
    const int track = r->clip / RFM_MOVE_SEQ_SCENES, tps = rfmv_seq_tps(q->tr[track].rate, q->tr[track].feel);
    int32_t now = T_now(m);
    int i;
    uint16_t g;
    r->on = 0;
    if (now < 0)
        now = q->T + 1;
    if ((i = rfmv_seq_find(m, r->clip, r->step, r->note)) < 0)
        return;                                         /* (deleted meanwhile) */
    g = q->group;
    q->group = q->rec_group;
    rfmv_seq_note_put(m, r->clip, r->step, r->note, q->notes[i].vel, clampi((now - r->t) * TPS / tps, 1, RFM_MOVE_SEQ_MAXLEN * TPS),
                      q->notes[i].micro);
    q->group = g;
    if ((i = rfmv_seq_find(m, r->clip, r->step, r->note)) >= 0)
        q->notes[i].rsv = q->take;
}

void rfmv_seq_pad_off(rfm_move_t *m, int pad, int note)
{
    rfm_move_seq_t *q = &m->seq;
    cap_push(m, note, 0, 0);
    if (pad >= 0 && pad < RFM_MOVE_NPADS && q->recn[pad].on)
        rec_finish(m, pad);
}

/* Sample: the audio loop. A press arms it: it records from the next bar line (stopped: the first note played starts
 * the transport, the loop from its first bar); a press while recording ends it at the next bar line (whole bars);
 * a press while armed disarms it */
void rfmv_seq_audio_rec(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    q->arec = (uint8_t)(q->arec == 0 ? 1 : q->arec == 1 ? 0 : 3);
    if (q->arec == 1)
        q->samp_n = 0, q->samp_head = 0;                /* (a new take: its waveform from none) */
}

int rfm_move_sample_levels(rfm_move_t *m, const uint8_t *peaks, int n)
{
    rfm_move_seq_t *q = &m->seq;
    int i;
    if (q->arec < 2 || !peaks || n <= 0)
        return 0;                                       /* (armed, waiting for the bar: flat) */
    for (i = 0; i < n; i++) {
        q->samp[q->samp_head] = (uint8_t)((peaks[i] * 16 + 127) / 255 + 1);
        q->samp_head = (uint8_t)((q->samp_head + 1) % RFM_MOVE_SAMPLE_BARS);
        if (q->samp_n < RFM_MOVE_SAMPLE_BARS)
            q->samp_n++;
    }
    return n;
}

/* Record in Capture mode, stopped (the owner's intentional capture): a press arms it (again: disarmed); the first
 * note played clears the selected clip and records into it from there (the transport starts with that note); a press
 * while recording ends the take at the nearest bar, the clip as long as the bars played */
/* Capture mode, playing, the clip empty (the owner's): Rec records at once, as from stopped but with no first note to
 * wait for: the take from the bar line at or before now (notes keep their place in the bar); the next Rec ends it at
 * the nearest bar line, the clip that many pages from there */
void rfmv_seq_srec_now(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    const int tr = q->sel_track;
    rfm_move_track_t *t = &q->tr[tr];
    const int clip = SEQ_CLIP(tr, t->sel);
    const int32_t T = T_now(m);
    if (!++q->take)
        q->take = 1;
    rfmv_seq_group(m);
    q->rec_group = q->group;
    rfmv_seq_release(m, tr);
    rfmv_seq_clip_clear(m, clip);
    rfmv_seq_clip_make(m, clip, 1);
    q->rec = 1, q->srec = 2;
    t->queued = SEQ_NONE, t->grow = 1, t->grow_stop = 0, t->active = t->sel, t->pos = -1, t->next = -1;
    t->t0 = T - T % BAR;
}

void rfmv_seq_sample(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    const int tr = q->sel_track;
    rfm_move_track_t *t = &q->tr[tr];
    if (q->srec < 2) {
        q->srec = (uint8_t)!q->srec;
        if (q->srec && !++q->take)
            q->take = 1;
        return;
    }
    q->srec = 0, q->rec = 0;
    if (t->grow == 1 && t->pos >= 0 && t->active >= 0) {
        const int lo = q->lstart[SEQ_CLIP(tr, t->active)], tri = t->feel == RFM_MOVE_FEEL_TRIPLET;
        const int page = (RFM_MOVE_SEQ_PAGE - (tri ? RFM_MOVE_SEQ_PAGE / 4 : 0)) * t->tps;   /* (0.14.0: a triplet
                                                         * page: 12 live steps) */
        const int32_t passed = (int32_t)(rfmv_seq_live_below(tri, t->pos) - rfmv_seq_live_below(tri, lo)) * t->tps + t->sub;
        const int k = (int)(passed / page);
        if (k >= 1 && (passed % page) * 2 < page) {     /* just past a bar line: done at it, the loop goes on */
            grow_finish(m, tr, k);
            t->pos = (int16_t)(t->pos - k * RFM_MOVE_SEQ_PAGE), t->next = -1;
            if (t->sub >= t->tps / 2)
                choose(m, tr);
        } else
            t->grow_stop = 1;                           /* else at the next one */
    }
}

/* ---- Capture (Move's): the last phrase played on the pads becomes a clip on the selected track */
typedef struct { int32_t on, off; uint8_t note, vel; int8_t kw; } cnote_t;

/* the tempo a phrase was played at (BPM x 10, 70..140: Move's range, so no octave errors), from its onsets
 * (timeline ticks at bpm10) */
static int detect_bpm10(const cnote_t *c, int n, int bpm10)
{
    static double ms[RFM_MOVE_SEQ_CAPTURE];             /* (32 KB: not on the stack) */
    double best = 1e18, ioi = 0;
    int i, b, best_b = 0;
    if (n < 3)
        return 0;
    for (i = 0; i < n; i++)
        ms[i] = (double)(c[i].on - c[0].on) * 600000.0 / (bpm10 * 96.0);
    {                                                   /* the typical gap between onsets (the median) */
        double g[64];
        int k = 0, j, x;
        for (i = 1; i < n && k < 64; i++)
            if (ms[i] - ms[i - 1] > 40)
                g[k++] = ms[i] - ms[i - 1];
        for (j = 1; j < k; j++)                         /* (insertion sort: a few) */
            for (x = j; x > 0 && g[x - 1] > g[x]; x--) {
                const double tmp = g[x];
                g[x] = g[x - 1], g[x - 1] = tmp;
            }
        ioi = k ? g[k / 2] : 0;
    }
    for (b = 700; b <= 1400; b += 5) {
        const double s16 = 150000.0 / b;
        double e = 0, nb, d;
        for (i = 0; i < n; i++) {
            const double x = ms[i] / s16;
            d = x - (double)(long)(x + 0.5);
            e += d * d;
        }
        e /= n;
        nb = (ms[n - 1] + ioi) / (16 * s16);            /* the phrase, to the next onset it implies: whole bars */
        d = nb - (double)(long)(nb + 0.5);
        e = e * 4 + (nb < 0.5 ? 1 : d * d) + 0.05 * (b > 1200 ? b - 1200 : 1200 - b) / 1200.0;
        if (e < best)
            best = e, best_b = b;
    }
    {                                                   /* the grid's spacing, least squares */
        const double s16 = 150000.0 / best_b;
        double sk = 0, skk = 0;
        for (i = 0; i < n; i++) {
            const double k = (double)(long)(ms[i] / s16 + 0.5);
            sk += ms[i] * k, skk += k * k;
        }
        if (skk > 0 && sk > 0)
            best_b = (int)(150000.0 / (sk / skk) + 0.5);
    }
    while (best_b > 1400)
        best_b /= 2;                                    /* (the least squares past 140: half) */
    return clampi(best_b, 700, 1400);
}

int rfmv_seq_capture(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    const int tr = q->sel_track;
    rfm_move_track_t *t = &q->tr[tr];
    static cnote_t c[RFM_MOVE_SEQ_CAPTURE];
    const int32_t now = tl_now(m), tl0 = q->tl - q->T;
    int i, j, n = 0, first, scene = -1, clip, L, pages, tps = rfmv_seq_tps(t->rate, t->feel), any_clip = 0;
    const int tri = t->feel == RFM_MOVE_FEEL_TRIPLET, live = tri ? RFM_MOVE_SEQ_PAGE * 3 / 4 : RFM_MOVE_SEQ_PAGE;   /* (0.14.0:
                                                         * the live steps a page) */
    int32_t origin, oT = 0, start_t;
    const int start = (q->cap_head - q->ncap + RFM_MOVE_SEQ_CAPTURE) % RFM_MOVE_SEQ_CAPTURE;
    for (i = 0; i < q->ncap; i++) {                     /* the notes, on .. off */
        const rfm_move_cap_t *e = &q->cap[(start + i) % RFM_MOVE_SEQ_CAPTURE];
        if (!e->vel)
            continue;
        c[n].on = e->t, c[n].off = now, c[n].note = e->note, c[n].vel = e->vel, c[n].kw = e->kw;
        for (j = i + 1; j < q->ncap; j++) {
            const rfm_move_cap_t *f = &q->cap[(start + j) % RFM_MOVE_SEQ_CAPTURE];
            if (f->note == e->note) {
                if (!f->vel)
                    c[n].off = f->t;
                break;
            }
        }
        n++;
    }
    if (!n)
        return -1;
    /* the last phrase: back from the last note, until a silence of more than RFM_MOVE_SEQ_CAPTURE_GAP bars (or
     * the phrase would pass 16 bars) */
    first = n - 1, start_t = c[n - 1].on;
    for (i = n - 2; i >= 0; i--) {
        int32_t end = c[i].off;
        for (j = 0; j < i; j++)                         /* (a note held across: the silence is shorter) */
            if (c[j].off > end)
                end = c[j].off;
        if (start_t - end > RFM_MOVE_SEQ_CAPTURE_GAP * BAR || c[n - 1].on - c[i].on >= RFM_MOVE_SEQ_CAPTURE_BARS * BAR)
            break;
        first = i, start_t = c[i].on;
    }
    for (i = 0; i < RFM_MOVE_SEQ_CLIPS && !any_clip; i++)
        any_clip = rfmv_seq_clip_has(m, i);
    if (!q->playing && !any_clip && !q->following) {    /* an empty project: the phrase's own tempo */
        const int b = detect_bpm10(c + first, n - first, q->bpm10);
        if (b && b != q->bpm10) {
            for (i = first; i < n; i++) {
                c[i].on = c[first].on + (int32_t)((int64_t)(c[i].on - c[first].on) * b / q->bpm10);
                c[i].off = c[first].on + (int32_t)((int64_t)(c[i].off - c[first].on) * b / q->bpm10);
            }
            rfm_move_seq_set_bpm(m, b);
        }
    }
    if (q->playing && c[first].on - tl0 >= 0) {         /* played along: the song's bars */
        oT = (c[first].on - tl0) - (c[first].on - tl0) % BAR;
        origin = oT + tl0;
    } else
        origin = c[first].on;
    pages = clampi((c[n - 1].on - origin) / (live * tps) + 1, 1, RFM_MOVE_SEQ_PAGES);
    if (!rfmv_seq_clip_has(m, SEQ_CLIP(tr, t->sel)))
        scene = t->sel;
    for (i = 0; i < RFM_MOVE_SEQ_SCENES && scene < 0; i++)
        if (!rfmv_seq_clip_has(m, SEQ_CLIP(tr, i)))
            scene = i;
    if (scene < 0)
        return -1;
    clip = SEQ_CLIP(tr, scene);
    L = pages * RFM_MOVE_SEQ_PAGE;
    rfmv_seq_group(m);
    rfmv_seq_loop_set(m, clip, 0, L);
    rfmv_seq_clip_make(m, clip, 1);
    for (i = first; i < n; i++) {
        const int32_t rel = c[i].on - origin;
        int s, micro;
        if (rel < 0)
            continue;
        s = (int)((rel + tps / 2) / tps);               /* (a live step: 0.14.0, a triplet's its key below) */
        micro = (int)((rel - (int32_t)s * tps) * TPS / tps);
        if (s >= pages * live)
            s -= pages * live;                          /* (early for the loop's first step) */
        if (s >= pages * live)
            continue;
        s = rfmv_seq_live_key(tri, s);
        rfmv_seq_note_put_w(m, clip, s, c[i].note, c[i].vel,
                            clampi((c[i].off - c[i].on) * TPS / tps, 1, L * TPS), micro, c[i].kw);
    }
    rfmv_seq_release(m, tr);
    t->queued = SEQ_NONE, t->grow = 0;
    t->active = (int8_t)scene, t->sel = (int8_t)scene;
    t->t0 = q->playing ? oT : 0, t->pos = -1;
    if (q->playing && q->T >= t->t0)
        seek(m, tr, q->T);                              /* (in phase now) */
    q->ncap = 0;
    return scene;
}

void rfmv_seq_tap(rfm_move_t *m, uint32_t now_ms)
{
    rfm_move_seq_t *q = &m->seq;
    if (q->ntap && now_ms - q->tap_ms[q->ntap - 1] > 2000)
        q->ntap = 0;
    if (q->ntap == 4) {
        memmove(q->tap_ms, q->tap_ms + 1, 3 * sizeof q->tap_ms[0]);
        q->ntap = 3;
    }
    q->tap_ms[q->ntap++] = now_ms;
    if (q->ntap >= 2) {
        const uint32_t avg = (q->tap_ms[q->ntap - 1] - q->tap_ms[0]) / (uint32_t)(q->ntap - 1);
        if (q->following)
            rfmv_seq_msg(m, SEQ_MSG_EXTTAP);
        else if (avg)
            rfm_move_seq_set_bpm(m, (int)(600000u / avg));
    }
}

