/* SPDX-License-Identifier: MPL-2.0
 * Copyright (C) 2026 RemoteFM1 contributors */
/* (2026-11-29, the owner's: "it would be cool if you could also instead of loading a FM-1 firmware on a track instead
 * load a schwung instrument") Schwung instruments on the firmware slots (README "Instruments"; the approved mock-ups:
 * AbletonMove/instruments-design-r1). Only with RFM_MOVE_CAP_INST. What says a slot holds one is its id
 * (RFM_MOVE_INST_ID): a module that is missing, or a list not given yet, never makes it a firmware's. Here: the slot's
 * own layout (always a note layout; the firmware's is kept apart), its knob pages (their screen, lights and words), the
 * knobs' SETs, and the step locks' values in effect. The browser's second list is fw.c's. */
#include <stdio.h>
#include <string.h>

#include "move_int.h"
#include "v2.h"

#define clampi rfmv_clampi
typedef rfmv_rgb_t rgb_t;
#define NP RFM_MOVE_FX_PARAMS
#define NL RFM_MOVE_INST_LOCKS
#define LOCK0 RFM_MOVE_INST_LOCK0
#define BIT(a, k) ((a)[(k) >> 3] >> ((k) & 7) & 1)
#define PUT(a, k, v) ((a)[(k) >> 3] = (uint8_t)((v) ? (a)[(k) >> 3] | 1u << ((k) & 7) : (a)[(k) >> 3] & ~(1u << ((k) & 7))))
typedef char inst_lock_range[LOCK0 == RFM_MOVE_KIT_LOCK0 && LOCK0 + NL - 1 == RFM_MOVE_KIT_LOCK_LAST ? 1 : -1];
                                                        /* (the numbers a project's lock may have: project.c) */

/* ================================================================ which slots hold one === */
int rfmv_inst_cap(const rfm_move_t *m) { return (m->fw.caps & RFM_MOVE_CAP_INST) != 0; }
int rfmv_inst_id(const rfm_move_t *m, const char *id)
{
    return rfmv_inst_cap(m) && id && !strncmp(id, RFM_MOVE_INST_ID, sizeof RFM_MOVE_INST_ID - 1);
}
/* for the layout: a slot whose project's firmware is on its way is already what it will be (the FM-1 layout never
 * shows while an instrument loads) */
int rfmv_inst(const rfm_move_t *m, int s)
{
    const char *id;
    if (!rfmv_inst_cap(m) || s < 0 || s >= RFM_MOVE_FW_SLOTS)
        return 0;
    id = rfmv_pfw_coming(m, s);
    return rfmv_inst_id(m, id ? id : m->fw.slot_id[s]);
}
int rfm_move_inst_slot(const rfm_move_t *m, int slot)
{
    return slot >= 0 && slot < RFM_MOVE_FW_SLOTS && rfmv_inst_id(m, m->fw.slot_id[slot]);
}
/* a track's target: the slot played if the track reaches it and something is there, else the lowest such slot (as the
 * ENGINE page's, SPEC.md 9); the instrument there, or -1 (a firmware, none, a track the kit plays) */
int rfmv_inst_target(const rfm_move_t *m, int track)
{
    const int a = m->fw.active % RFM_MOVE_FW_SLOTS;
    int k, t = -1;
    if (!rfmv_inst_cap(m))
        return -1;
    track &= 15;
    if (rfmv_kit_routed(m, track))
        return -1;
    if ((m->seq.fx.ffilt[a] >> track & 1) && m->fw.slot_id[a][0])
        t = a;
    for (k = 0; t < 0 && k < RFM_MOVE_FW_SLOTS; k++)
        if ((m->seq.fx.ffilt[k] >> track & 1) && m->fw.slot_id[k][0])
            t = k;
    return t >= 0 && rfm_move_inst_slot(m, t) ? t : -1;
}

/* ================================================================ the slot's layout === */
int rfmv_lay(const rfm_move_t *m, int t)                /* a slot's layout as stored: an instrument's own, always a
                                                         * note layout */
{
    const int l = m->s.slot[t % RFM_MOVE_FW_SLOTS].lay, il = m->inst.il[t % RFM_MOVE_FW_SLOTS];
    if (!rfmv_inst(m, t % RFM_MOVE_FW_SLOTS))
        return l;
    return il >= RFM_MOVE_LAY_SCALE && il < RFM_MOVE_LAY_N ? il : l >= RFM_MOVE_LAY_SCALE ? l : RFM_MOVE_LAY_SCALE;
}
void rfmv_lay_put(rfm_move_t *m, int t, int lay)
{
    if (rfmv_inst(m, t))
        m->inst.il[t] = (uint8_t)lay;
    else
        m->s.slot[t].lay = (uint8_t)lay;
}
/* a project's slots applied (projfw.c, its firmwares asked for): an instrument's layout is its track's, as it was left */
void rfmv_inst_project(rfm_move_t *m)
{
    int s;
    for (s = 0; s < RFM_MOVE_FW_SLOTS; s++) {
        m->inst.il[s] = 0;
        if (rfmv_inst(m, s)) {
            m->inst.il[s] = (uint8_t)(RFM_MOVE_LAY_SCALE + (m->seq.tr[m->s.lock[s] % RFM_MOVE_SEQ_TRACKS].layout & 3));
            m->inst.mask = (uint8_t)(m->inst.mask | 1u << s);
        }
    }
}
static void forget(rfm_move_t *m, int slot)             /* its locks and turns: gone, nothing sent */
{
    rfm_move_inst_t *x = &m->inst;
    int t;
    memset(x->set[slot], 0, sizeof x->set[slot]);
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (x->lk_slot[t] == slot) {
            memset(x->lk_on[t], 0, sizeof x->lk_on[t]);
            x->lk_slot[t] = -1, x->lk_done[t] = 0;
        }
}
/* after an input, an advance and the host's calls: a slot that became an instrument's (or a firmware's again) plays the
 * layout it has now; a knob page that is not there any more is left */
void rfmv_inst_sync(rfm_move_t *m)
{
    rfm_move_inst_t *x = &m->inst;
    const int a = m->fw.active % RFM_MOVE_FW_SLOTS;
    int s, mask = 0, ch;
    if (!rfmv_inst_cap(m) && !x->mask)
        return;
    for (s = 0; s < RFM_MOVE_FW_SLOTS; s++) {
        mask |= rfmv_inst(m, s) << s;
        if (x->md[s] && !rfm_move_inst_slot(m, s))
            forget(m, s), x->md[s] = NULL;
    }
    ch = mask ^ x->mask;
    x->mask = (uint8_t)mask;
    for (s = 0; s < RFM_MOVE_FW_SLOTS; s++) {
        if (!(ch >> s & 1))
            continue;
        x->il[s] = 0;
        if (mask >> s & 1) {                            /* (loaded by hand: the slot's own layout, else Scale) */
            if (x->tkback >> s & 1)
                m->s.slot[s].lay = RFM_MOVE_LAY_TK;     /* (its firmware's takeover went just now, for this one: the
                                                         * firmware comes back to it) */
            const int tr = m->s.lock[s] % RFM_MOVE_SEQ_TRACKS;
            x->il[s] = (uint8_t)rfmv_lay(m, s);
            if (!(m->seq.in_seq && tr == m->seq.sel_track))
                m->seq.tr[tr].layout = (uint8_t)(x->il[s] - RFM_MOVE_LAY_SCALE);
        }
    }
    x->tkback = 0;
    if (ch >> a & 1)
        rfmv_slot_replay(m);                            /* (the slot played: its layout) */
    rfmv_kpage_check(m);
}

/* ================================================================ its parameters === */
static int nparams(const rfm_move_fx_module_t *md) { return !md || !md->params ? 0 : clampi(md->nparams, 0, NP); }
static int pmax(const rfm_move_fx_param_t *p) { return p->nwords > 0 ? (p->nwords > 32767 ? 32767 : p->nwords) - 1 : p->imax ? p->imax : 127; }
static const rfm_move_fx_param_t *par(const rfm_move_t *m, int slot, int k)
{
    const rfm_move_fx_module_t *md = slot >= 0 && slot < RFM_MOVE_FW_SLOTS ? m->inst.md[slot] : NULL;
    return k >= 0 && k < nparams(md) ? &md->params[k] : NULL;
}
static int lockable(const rfm_move_t *m, int track, int slot, int k)   /* parameter k may be locked on this track */
{
    const rfm_move_fx_param_t *p = par(m, slot, k);
    return p && k < NL && track < RFM_MOVE_KIT_TRACK0 && !p->nolock && pmax(p) <= 254 && !BIT(m->inst.nolock[slot], k);
}
static void ptext(const rfm_move_fx_param_t *p, int v, char *o, int cap)
{
    if (p->nwords > 0) {
        if (p->words && v < p->nwords && p->words[v])
            rfmv_asc(p->words[v], o, cap);
        else
            snprintf(o, (size_t)cap, "%d", v);
    } else if (p->lo < p->hi || p->lo > p->hi) {
        char u[12];
        rfmv_asc(p->unit ? p->unit : "", u, sizeof u);
        snprintf(o, (size_t)cap, "%.*f%s", p->decimals < 4 ? p->decimals : 4, p->lo + (double)(p->hi - p->lo) * v / pmax(p), u);
        if (!strncmp(o, "-0", 2) && strspn(o + 1, "0.") == strlen(o + 1) - strlen(u))   /* ("-0.0": no minus) */
            memmove(o, o + 1, strlen(o));
    } else
        snprintf(o, (size_t)cap, "%d", v);
}
static void act(rfm_move_t *m, int slot, int op, int k, int v, uint32_t frame)
{
    rfm_move_act_t a;
    memset(&a, 0, sizeof a);
    a.kind = RFM_MOVE_ACT_INST, a.index = a.slot = (uint8_t)slot, a.op = (uint8_t)op;
    a.param = (uint8_t)k, a.value = (int16_t)v, a.frame = frame;
    if (m->fn)
        m->fn(m->ctx, &a);
}
void rfmv_inst_flush(rfm_move_t *m)                     /* (rfm_move_seq_advance, first) the knobs' turns */
{
    rfm_move_inst_t *x = &m->inst;
    int s, k;
    for (s = 0; s < RFM_MOVE_FW_SLOTS; s++)
        for (k = 0; x->md[s] && k < NP; k++)
            if (BIT(x->set[s], k)) {
                PUT(x->set[s], k, 0);
                act(m, s, RFM_MOVE_INST_SET, k, x->val[s][k], 0);
            }
}

/* ================================================================ the locks in effect === */
/* parameter k of the slot let go by track tr: another track's lock on it, else the knob's own value */
static void let_go(rfm_move_t *m, int tr, int k)
{
    rfm_move_inst_t *x = &m->inst;
    const int slot = x->lk_slot[tr];
    int t;
    PUT(x->lk_on[tr], k, 0);
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (t != tr && x->lk_slot[t] == slot && BIT(x->lk_on[t], k)) {
            act(m, slot, RFM_MOVE_INST_LOCK, k, x->lk_val[t][k], m->seq.frame);
            return;
        }
    act(m, slot, RFM_MOVE_INST_FREE, k, x->val[slot][k], m->seq.frame);
}
static void let_all(rfm_move_t *m, int tr)
{
    rfm_move_inst_t *x = &m->inst;
    int k;
    if (x->lk_slot[tr] < 0)
        return;
    for (k = 0; k < NL; k++)
        if (BIT(x->lk_on[tr], k))
            let_go(m, tr, k);
    x->lk_slot[tr] = -1;
}
/* step `step` of clip `clip` is what sounds on this track now (clip -1: nothing): its locks, and only its, in effect.
 * seq.c calls it before the step's notes, at its own time when it has none, and wherever a track stops sounding */
void rfmv_inst_enter(rfm_move_t *m, int tr, int clip, int step)
{
    rfm_move_inst_t *x = &m->inst;
    uint8_t want[NL / 8 + 1], val[NL];
    const int slot = clip >= 0 ? rfmv_inst_target(m, tr) : -1;
    int k, i, lo, hi;
    if (x->lk_slot[tr] >= 0 && x->lk_slot[tr] != slot)
        let_all(m, tr);
    if (slot < 0)
        return;
    memset(want, 0, sizeof want);
    hi = rfmv_seq_lock_range(m, clip, step, &lo);
    for (i = lo; i < hi; i++) {
        k = m->seq.locks[i].cc - LOCK0;
        if (k >= 0 && k < NL && lockable(m, tr, slot, k)) {
            PUT(want, k, 1);
            val[k] = (uint8_t)clampi(m->seq.locks[i].val, 0, pmax(par(m, slot, k)));
        }
    }
    x->lk_slot[tr] = (int8_t)slot;
    for (k = 0; k < NL; k++) {
        if (BIT(x->lk_on[tr], k) && !BIT(want, k))
            let_go(m, tr, k);
        else if (BIT(want, k) && !(BIT(x->lk_on[tr], k) && x->lk_val[tr][k] == val[k])) {
            PUT(x->lk_on[tr], k, 1);
            x->lk_val[tr][k] = val[k];
            act(m, slot, RFM_MOVE_INST_LOCK, k, val[k], m->seq.frame);
        }
    }
}
/* a track's step changed (its entry is due again); the target may have changed under it: what it held there let go */
void rfmv_inst_moved(rfm_move_t *m, int tr) { m->inst.lk_done[tr] = 0; }
void rfmv_inst_check(rfm_move_t *m, int tr)
{
    if (m->inst.lk_slot[tr] >= 0 && m->inst.lk_slot[tr] != rfmv_inst_target(m, tr))
        let_all(m, tr);
}
void rfmv_inst_release(rfm_move_t *m, int tr)           /* (-1: every track) the knobs' own values */
{
    int t;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (tr < 0 || t == tr)
            let_all(m, t), m->inst.lk_done[t] = 0;
}
/* a lock may go from one track's clip to another's (a paste, a copy): 136..251 are an instrument's on tracks 1..12 and
 * the kit's on 13..16, so never across that border (a project that can hold an instrument's) */
int rfmv_inst_lock_ok(const rfm_move_t *m, int from_clip, int to_clip, int cc)
{
    const int a = from_clip / RFM_MOVE_SEQ_SCENES >= RFM_MOVE_KIT_TRACK0, b = to_clip / RFM_MOVE_SEQ_SCENES >= RFM_MOVE_KIT_TRACK0;
    return cc < LOCK0 || a == b || !(rfmv_inst_cap(m) || m->seq.ilk);
}
/* a project read (project.c): one that never had an instrument's locks may hold a kit clip's on tracks 1..12 (copied
 * there; nothing read them): not an instrument's, so out */
void rfmv_inst_loaded(rfm_move_t *m)
{
    rfm_move_seq_t *q = &m->seq;
    int i, j;
    if (q->ilk || !rfmv_inst_cap(m))
        return;
    for (i = j = 0; i < q->nlocks; i++)
        if (q->locks[i].cc < LOCK0 || q->locks[i].clip / RFM_MOVE_SEQ_SCENES >= RFM_MOVE_KIT_TRACK0)
            q->locks[j++] = q->locks[i];
    q->nlocks = (uint16_t)j;
}

/* ================================================================ its knob pages === */
int rfmv_inst_npages(const rfm_move_t *m, int slot)
{
    return slot >= 0 && slot < RFM_MOVE_FW_SLOTS ? rfmv_fx_npages(m->inst.md[slot]) : 0;
}
/* the page shown (track view, the page's own), -1 none */
int rfmv_inst_page(const rfm_move_t *m)
{
    const rfm_move_seq_t *q = &m->seq;
    const int s = q->ipg && m->s.mode == RFM_MOVE_MODE_SEQ && !q->trig && !q->view && !q->projects
                ? rfmv_inst_target(m, q->sel_track) : -1;
    return s >= 0 && q->ipg <= rfmv_inst_npages(m, s) ? q->ipg - 1 : -1;
}
static int knob_par(const rfm_move_t *m, int k, int *slot)   /* knob k's parameter on the page shown, -1 */
{
    const int pg = rfmv_inst_page(m);
    *slot = pg >= 0 ? rfmv_inst_target(m, m->seq.sel_track) : -1;
    return pg >= 0 ? rfmv_fx_page_param(m->inst.md[*slot], pg, k) : -1;
}
static int edit_clip(const rfm_move_t *m) { return SEQ_CLIP(m->seq.sel_track, m->seq.tr[m->seq.sel_track].sel); }
/* a step held: the lock on parameter k on the first held step that has one, -1 none */
static int held_lock(const rfm_move_t *m, int slot, int k)
{
    const rfm_move_seq_t *q = &m->seq;
    int s, v = -1;
    if (!lockable(m, q->sel_track, slot, k))
        return -1;
    for (s = 0; s < RFM_MOVE_NSTEPS && v < 0; s++)
        if (q->step_held >> s & 1)
            v = rfmv_seq_lock_get(m, edit_clip(m), q->page * RFM_MOVE_SEQ_PAGE + s, LOCK0 + k);
    return v < 0 ? -1 : clampi(v, 0, pmax(par(m, slot, k)));
}
/* what the page shows for parameter k: 0 the knob's own, 1 a held step's lock, 2 a held step without one, 3 a held
 * step, no locks on this parameter; *v the value */
static int shown(const rfm_move_t *m, int slot, int k, int *v)
{
    int l;
    *v = clampi(m->inst.val[slot][k], 0, pmax(par(m, slot, k)));
    if (!m->seq.step_held)
        return 0;
    if (!lockable(m, m->seq.sel_track, slot, k))
        return 3;
    if ((l = held_lock(m, slot, k)) < 0)
        return 2;
    *v = l;
    return 1;
}
/* a turn in values: a list a word every RFM_MOVE_LIST_TICKS, round; a few whole numbers the same, to its ends; else a
 * value a tick, a range over 1023 in 256 turns (Shift: 1) */
static int turned(rfm_move_t *m, const rfm_move_fx_param_t *p, int k, int v, int d)
{
    const int mx = pmax(p);
    if (p->nwords > 0 || mx <= 16) {
        int8_t *acc = &m->inst.acc[k];
        int a = (*acc > 0 && d < 0) || (*acc < 0 && d > 0) ? 0 : *acc, n;
        a += d;
        n = a / RFM_MOVE_LIST_TICKS;
        *acc = (int8_t)(a - n * RFM_MOVE_LIST_TICKS);
        return p->nwords > 0 ? ((v + n) % (mx + 1) + mx + 1) % (mx + 1) : clampi(v + n, 0, mx);
    }
    return clampi(v + d * (mx > 1023 && !(m->seq.mods & SEQ_M_SHIFT) ? mx / 256 : 1), 0, mx);
}
void rfmv_inst_knob(rfm_move_t *m, int k, int d)
{
    rfm_move_seq_t *q = &m->seq;
    rfm_move_inst_t *x = &m->inst;
    int slot, v, s;
    const int p = knob_par(m, k, &slot), clip = edit_clip(m);
    if (p < 0 || !d)
        return;
    if (q->mods & SEQ_M_SHIFT)
        q->mods_used |= SEQ_M_SHIFT;                    /* (Shift's release: no latch) */
    if (q->step_held && !lockable(m, q->sel_track, slot, p)) {
        rfmv_pop(m, POP_IPK, k);                        /* (no locks on it: shown dim, nothing changes) */
        return;
    }
    if (!(rfmv_pop_up(m, POP_IPK) && m->pop_i == k) || q->step_held)
        rfmv_pop(m, POP_IPK, k);
    else
        m->pop_ms = rfmv_now_ms(m);
    if (q->step_held) {                                 /* held steps: their locks (Delete held: gone) */
        const int own = clampi(x->val[slot][p], 0, pmax(par(m, slot, p)));
        const int8_t acc0 = x->acc[k];                  /* (a list's ticks are the knob's: one count for all of them) */
        for (s = 0; s < RFM_MOVE_NSTEPS; s++)
            if (q->step_held >> s & 1) {
                const int abs = q->page * RFM_MOVE_SEQ_PAGE + s, old = rfmv_seq_lock_get(m, clip, abs, LOCK0 + p);
                q->step_edit |= (uint16_t)(1u << s);
                if (q->mods & SEQ_M_DELETE) {
                    rfmv_seq_lock_set(m, clip, abs, LOCK0 + p, -1);
                    continue;
                }
                v = old >= 0 ? clampi(old, 0, pmax(par(m, slot, p))) : own;
                x->acc[k] = acc0;
                rfmv_seq_lock_set(m, clip, abs, LOCK0 + p, turned(m, par(m, slot, p), k, v, d));
            }
        if (q->mods & SEQ_M_DELETE)
            q->mods_used |= SEQ_M_DELETE;
        return;
    }
    v = turned(m, par(m, slot, p), k, clampi(x->val[slot][p], 0, pmax(par(m, slot, p))), d);
    if (v != x->val[slot][p]) {
        x->val[slot][p] = (uint16_t)v;
        x->own_ms[slot][p] = rfmv_now_ms(m) ? rfmv_now_ms(m) : 1;
        PUT(x->set[slot], p, 1);
    }
}
int rfmv_inst_touch(rfm_move_t *m, int k)               /* R5: its name and value (nothing there: nothing); 1 taken */
{
    int slot;
    if (rfmv_inst_page(m) < 0)
        return 0;
    m->inst.acc[k & 7] = 0;
    if (knob_par(m, k, &slot) >= 0)
        rfmv_pop(m, POP_IPK, k);
    return 1;
}
/* knob k's lock number and name, for the gestures the CC locks have (Delete and the knob); 0 it has none */
int rfmv_inst_lock_id(const rfm_move_t *m, int k, int *id, char *name, int cap)
{
    int slot;
    const int p = knob_par(m, k, &slot);
    name[0] = 0;
    if (p < 0)
        return 0;
    rfmv_asc(par(m, slot, p)->name ? par(m, slot, p)->name : "", name, cap);
    *id = LOCK0 + p;
    return lockable(m, m->seq.sel_track, slot, p);
}

/* ================================================================ the host's calls === */
void rfmv_inst_init(rfm_move_t *m)
{
    int t;
    memset(&m->inst, 0, sizeof m->inst);
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        m->inst.lk_slot[t] = -1;
}
void rfm_move_inst_module(rfm_move_t *m, int slot, const rfm_move_fx_module_t *md, const uint16_t *val, int n)
{
    rfm_move_inst_t *x = &m->inst;
    int k;
    if (slot < 0 || slot >= RFM_MOVE_FW_SLOTS || !rfmv_inst_cap(m))
        return;
    forget(m, slot);
    x->md[slot] = rfm_move_inst_slot(m, slot) ? md : NULL;
    memset(x->nolock[slot], 0, sizeof x->nolock[slot]);
    memset(x->own_ms[slot], 0, sizeof x->own_ms[slot]);
    for (k = 0; k < NP; k++) {
        const rfm_move_fx_param_t *p = par(m, slot, k);
        x->val[slot][k] = (uint16_t)(!p ? 0 : clampi(val && k < n ? val[k] : p->def, 0, pmax(p)));
    }
    if (m->pop == POP_IPK)
        m->pop = POP_NONE;
    rfmv_inst_sync(m);
    rfmv_say_check(m);
}
int rfm_move_inst_values(rfm_move_t *m, int slot, const uint16_t *val, int n)
{
    rfm_move_inst_t *x = &m->inst;
    int k, any = 0;
    if (slot < 0 || slot >= RFM_MOVE_FW_SLOTS || !val)
        return 0;
    for (k = 0; k < n && k < nparams(x->md[slot]); k++) {
        const int v = clampi(val[k], 0, pmax(par(m, slot, k)));
        if (BIT(x->set[slot], k) || (x->own_ms[slot][k] && rfmv_now_ms(m) - x->own_ms[slot][k] < RFM_MOVE_INST_OWN_MS))
            continue;                                   /* (turned here just now: its own) */
        any |= x->val[slot][k] != v;
        x->val[slot][k] = (uint16_t)v;
    }
    return any && rfmv_inst_page(m) >= 0 && rfmv_inst_target(m, m->seq.sel_track) == slot;
}
void rfm_move_inst_nolock(rfm_move_t *m, int slot, int param)
{
    int t;
    if (slot < 0 || slot >= RFM_MOVE_FW_SLOTS || param < 0 || param >= NP || BIT(m->inst.nolock[slot], param))
        return;
    for (t = 0; t < RFM_MOVE_SEQ_TRACKS; t++)
        if (param < NL && m->inst.lk_slot[t] == slot && BIT(m->inst.lk_on[t], param))
            let_go(m, t, param);
    PUT(m->inst.nolock[slot], param, 1);
}
int rfm_move_inst_value(const rfm_move_t *m, int slot, int k) { return par(m, slot, k) ? m->inst.val[slot][k] : -1; }
void rfm_move_inst_refused(rfm_move_t *m, int slot, const char *why)
{
    char nm[32], t[48];
    if (slot < 0 || slot >= RFM_MOVE_FW_SLOTS || !rfm_move_inst_slot(m, slot))
        return;
    rfmv_fw_slot_name(m, slot, nm, sizeof nm);
    forget(m, slot);
    m->inst.md[slot] = NULL;
    rfmv_pfw_lost(m, slot);                             /* (the slot empty; the open project still wants it) */
    rfmv_inst_sync(m);
    snprintf(t, sizeof t, "%.20s: %.20s", nm, why && why[0] ? why : "stopped");
    rfm_move_popup(m, t);
}

/* ================================================================ the screens === */
static void cutw(char *s, int w)                        /* to w pixels at 1x */
{
    int n;
    for (n = (int)strlen(s); n > 0 && v2_tw(s, 1) > w; n--)
        s[n - 1] = 0;
}
static void title(mr_canvas_t *cv, const char *l, const char *r)
{
    char t[24];
    snprintf(t, sizeof t, "%.21s", l);
    cutw(t, 125 - (r[0] ? v2_tw(r, 1) + 6 : 0));
    v2_R(cv, 0, 0, 128, 9, 1);
    v2_T(cv, 1, 1, t, 1, 0);
    if (r[0])
        v2_T(cv, 127 - v2_tw(r, 1), 1, r, 1, 0);
}
/* the page at rest (the mock-up's 5): its name and "1/2", the eight knobs, the pages. A step held: that step's values,
 * a padlock before a locked one (a 1x value is never drawn hollow: it could not be read), a dotted line for a parameter
 * that has no locks */
int rfmv_inst_screen(const rfm_move_t *m, mr_canvas_t *cv)
{
    const int pg = rfmv_inst_page(m);
    int slot, k, n;
    char nm[32], t[16];
    if (pg < 0)
        return 0;
    slot = rfmv_inst_target(m, m->seq.sel_track), n = rfmv_inst_npages(m, slot);
    mr_gfx_clear(cv, 0);
    if (m->seq.step_held && m->seq.step_first >= 0)
        snprintf(nm, sizeof nm, "Step %d", m->seq.page * RFM_MOVE_SEQ_PAGE + m->seq.step_first + 1);
    else
        rfmv_fw_slot_name(m, slot, nm, sizeof nm);
    snprintf(t, sizeof t, "%d/%d", pg + 1, n);
    title(cv, nm, t);
    for (k = 0; k < RFM_MOVE_FX_KNOBS; k++) {
        const int x0 = (k % 4) * 32, y0 = 12 + (k / 4) * 24, p = rfmv_fx_page_param(m->inst.md[slot], pg, k);
        const rfm_move_fx_param_t *pa = par(m, slot, p);
        char v[48], lab[24];
        int st, val, w;
        if (!pa) {                                      /* (a gap: a dash) */
            v2_R(cv, x0 + 12, y0 + 9, 7, 1, 1);
            continue;
        }
        st = shown(m, slot, p, &val);
        rfmv_asc(pa->short_name ? pa->short_name : pa->name ? pa->name : "", lab, sizeof lab);
        lab[5] = 0;
        v2_T(cv, x0 + 16 - v2_tw(lab, 1) / 2, y0, lab, 1, 1);
        if (st == 3) {
            v2_dotH(cv, x0 + 8, y0 + 14, 16);
            continue;
        }
        ptext(pa, val, v, sizeof v);
        v[st == 1 ? 4 : 5] = 0;
        w = v2_tw(v, 1) + (st == 1 ? V2_LOCK_W + 1 : 0);
        if (st == 1)
            v2_padlock(cv, x0 + 16 - w / 2, y0 + 9);
        v2_T(cv, x0 + 16 - w / 2 + (st == 1 ? V2_LOCK_W + 1 : 0), y0 + 10, v, 1, 1);
    }
    for (k = 0; k < n && n > 1; k++)                    /* the pages (the mock-up's marks: the one shown thick) */
        v2_R(cv, k * (128 / n), k == pg ? 60 : 62, 128 / n - 2, k == pg ? 4 : 2, 1);
    return 1;
}
void rfmv_inst_menu_screen(const rfm_move_t *m, mr_canvas_t *cv, int slot)   /* (the mock-up's 6) */
{
    char t[16], nm[32];
    mr_gfx_clear(cv, 0);
    snprintf(t, sizeof t, "Track %d", slot + 1);
    rfmv_fw_slot_name(m, slot, nm, sizeof nm);
    cutw(nm, 76);
    title(cv, t, nm);
    v2_TC(cv, 64, 24, rfmv_lay_name(m, slot, rfmv_slot_lay(m, slot)), 3, 1);
    v2_TC(cv, 64, 54, "Layout", 1, 1);
    if (m->latch)
        v2_ic(cv, V2I_LOCK, 115, 50, 1);
}
/* the size a parameter's values are shown at: the same for all of them (the longest decides), so it never changes as
 * the knob turns: 3x up to 7 characters, else 2x (two rows past 10) */
static int vsize(const rfm_move_fx_param_t *p)
{
    char t[48];
    int i, n = 0, l;
    if (p->nwords > 0) {
        for (i = 0; i < p->nwords && n <= 7; i++)
            ptext(p, i, t, sizeof t), l = (int)strlen(t), n = l > n ? l : n;
    } else {
        ptext(p, 0, t, sizeof t), n = (int)strlen(t);
        ptext(p, pmax(p), t, sizeof t), l = (int)strlen(t), n = l > n ? l : n;
    }
    return n <= 7 ? 3 : 2;
}
int rfmv_inst_pop_screen(const rfm_move_t *m, mr_canvas_t *cv)   /* POP_IPK: an FX parameter's popup */
{
    int slot, val, st, k;
    const int p = knob_par(m, m->pop_i & 7, &slot);
    const rfm_move_fx_param_t *pa = par(m, slot, p);
    char nm[32], t[32], v[48], r[2][11];
    if (!pa)
        return 0;
    mr_gfx_clear(cv, 0);
    rfmv_fw_slot_name(m, slot, nm, sizeof nm);
    title(cv, nm, "");
    st = shown(m, slot, p, &val);
    ptext(pa, val, v, sizeof v);
    k = vsize(pa);
    v2_valMode(st >= 2 ? V2_VAL_HOLLOW : V2_VAL_PLAIN);
    if (k == 3 && strlen(v) <= 7)
        v2_valTC(cv, 64, 17, v, 3);
    else if (strlen(v) <= 10)
        v2_valTC(cv, 64, 20, v, 2);
    else {                                              /* two rows: cut at a space when there is one */
        int c = 10;
        while (c > 0 && v[c] != ' ')
            c--;
        c = c ? c : 10;
        snprintf(r[0], sizeof r[0], "%.*s", c, v);
        snprintf(r[1], sizeof r[1], "%.10s", v + c + (v[c] == ' '));
        v2_valTC(cv, 64, 12, r[0], 2);
        v2_valTC(cv, 64, 30, r[1], 2);
    }
    v2_valMode(V2_VAL_PLAIN);
    if (st == 1) {                                      /* (the padlock in its corner, the title clear of it) */
        v2_R(cv, V2_LOCK_X - 2, 0, 128 - V2_LOCK_X + 2, V2_LOCK_Y + V2_LOCK_H + 1, 0);
        v2_padlock(cv, V2_LOCK_X, V2_LOCK_Y);
    }
    rfmv_asc(pa->name ? pa->name : "", t, sizeof t);
    cutw(t, 126);
    v2_TC(cv, 64, 49, t, 1, 1);
    return 1;
}
void rfmv_inst_pop_words(const rfm_move_t *m, char *o, int cap)   /* "Harmonics: 50%" */
{
    int slot, val, st;
    const int p = knob_par(m, m->pop_i & 7, &slot);
    const rfm_move_fx_param_t *pa = par(m, slot, p);
    char t[48], v[48];
    o[0] = 0;
    if (!pa)
        return;
    st = shown(m, slot, p, &val);
    rfmv_asc(pa->name ? pa->name : "", t, sizeof t);
    ptext(pa, val, v, sizeof v);
    snprintf(o, (size_t)cap, "%s: %s%s", t, v, st == 1 ? ", locked" : st == 3 ? ", no step lock" : "");
}
void rfmv_inst_page_words(const rfm_move_t *m, char *o, int cap)   /* "Plaits, Main, page 1 of 2" */
{
    const int pg = rfmv_inst_page(m), slot = pg >= 0 ? rfmv_inst_target(m, m->seq.sel_track) : -1;
    const rfm_move_fx_module_t *md = slot >= 0 ? m->inst.md[slot] : NULL;
    char nm[32], pn[32] = "";
    o[0] = 0;
    if (!md)
        return;
    rfmv_fw_slot_name(m, slot, nm, sizeof nm);
    if (md->npages > 0 && md->pages && md->pages[pg].name)
        rfmv_asc(md->pages[pg].name, pn, sizeof pn);
    snprintf(o, (size_t)cap, "%s%s%s, page %d of %d", nm, pn[0] && strcmp(pn, nm) ? ", " : "",
             pn[0] && strcmp(pn, nm) ? pn : "", pg + 1, rfmv_inst_npages(m, slot));
}
/* the knobs' lights: the slot's colour (a held step's locks bright, the rest faint; no locks on it: hardly lit) */
void rfmv_inst_leds(const rfm_move_t *m, rgb_t c[L_WHITE0])
{
    int slot, k, v;
    if (rfmv_inst_page(m) < 0 || rfmv_menu_knobs(m) >= 0 || (m->seq.smenu && !m->seq.step_held))
        return;
    for (k = 0; k < RFM_MOVE_NKNOBS; k++) {
        const int p = knob_par(m, k, &slot);
        rgb_t x = { 0, 0, 0 };
        if (p >= 0) {
            const int st = shown(m, slot, p, &v), fr = v * 256 / (pmax(par(m, slot, p)) ? pmax(par(m, slot, p)) : 1);
            x = st == 3 ? rfmv_sc(RFMV_SLOT_RGB[slot], 8)
              : m->touched == k ? (rgb_t){ 255, 255, 255 }
              : rfmv_sc(RFMV_SLOT_RGB[slot], st == 2 ? 24 : st == 1 ? 80 + fr * 176 / 256 : 96 + fr * 160 / 256);
        }
        c[L_RING0 + k] = x;
    }
}
