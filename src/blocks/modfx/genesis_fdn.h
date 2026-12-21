/*
 * The Genesis reverb's feedback-delay-network engine (Steel, Cathedral, Luna; docs/genesis.md): 16 lines at half the
 * rate (22.05 kHz) behind a 64-tap decimator, per line a chain of first-order all-passes (the dispersion, Steel's
 * plate), the damping one-pole and the low shelf, the Householder feedback, L from the lines, R from short output
 * lines, a 2x interpolator. A type adds, from its table:
 *   - input diffusion: four Schroeder all-passes (gain 0.707) mixed in by `ap_mix` (Cathedral, Luna: the bloom);
 *   - early reflections: 8 taps a side, read from the predelay line behind the type's onset (Cathedral, Luna);
 *   - line modulation: every `mod_step`-th line read at a position moved by one of four LFOs (L, R, -L, -R).
 *
 * Zero mutable statics: the state is `struct gf`, the lines are in the block's buffer (a type's layout, gf_layout).
 */
#pragma once

#include "rvb.h"

#define GF_N  RVB_N
#define GF_H  (GF_N / 2)
#define GF_NL 16
#define GF_MAX_NST 32u

/* the early reflections: onset and tap delays in frames at 48 kHz (full rate), tap gains, the level of the sum */
struct gf_er {
    uint16_t df;
    uint16_t dl[8], dr[8];
    float gl[8], gr[8];
    float gain;
    uint16_t apd[4];             /* the sum's diffusion: four short all-passes, frames at 48 kHz */
    float ap;                    /* mixed in by this much */
};

struct gf_cfg {
    uint16_t delay[GF_NL];       /* line delays, frames at 48 kHz at the engine's rate (scaled by rvb_scaled) */
    uint16_t apd[4];             /* input all-pass delays, the same units */
    float ap_mix;                /* input diffusion mixed in, 0 = none */
    const struct gf_er *er;      /* early reflections or 0 */
    uint8_t nst, mod_step;       /* dispersion stages per line (0..GF_MAX_NST); lines per modulated one (0 = none) */
    float ap_g;                  /* dispersion all-pass coefficient */
    float diff;                  /* Householder amount at Diffusion 50 % */
    float r13, p37, p38;         /* decay at the engine's Nyquist and at DC relative to Time, the shelf's corner (Hz) */
    float tap;                   /* R's output tap, as a fraction of a line (x 1/4) */
    float lamp, lrate;           /* modulation: swing in frames at the engine's rate, Hz */
};

/* what the knobs say, in the engine's terms */
struct gf_knobs {
    float time, r13_mul, diff_mul, width;
};

struct gf_des {
    uint32_t delay[GF_NL], tap[GF_NL], apd[4], erl[8], err[8], erapd[4];
    struct rvb_damp damp[GF_NL];
    struct op tone1, tone2;
    float kf, ap_mix, er_gain, lfo_inc, width;
};

struct gf {
    struct rline fdn[GF_NL], out[GF_NL], diff[4], erap[8];
    float *aps;
    struct gf_des d;
    float ph, sd[GF_NL][2];
    float dn[64 - 2 + GF_N], up[2][31 + GF_H];
    float s_t1[2], s_t2[2];
};

#define GF_LEN16(n) ((((uint32_t)(n)) + 15u) & ~15u)

static inline uint32_t gf_tap_of(const struct gf_cfg *c, uint32_t delay)
{
    const uint32_t t = (uint32_t)((float)delay * 0.25f * c->tap) + 8u;
    return t > 1150u ? 1150u : t;
}

/* the lines in the pool b (avail frames): returns the frames used, 0 when they do not fit */
static inline uint32_t gf_layout(struct gf *f, const struct gf_cfg *c, float *b, uint32_t avail)
{
    uint32_t used = 0;
    const uint32_t swing = (uint32_t)(c->lamp + 1.0f);
    for (int k = 0; k < GF_NL; k++) {
        const uint32_t dl = rvb_scaled(c->delay[k]);
        const uint32_t n = GF_LEN16(dl + swing + 32u), no = GF_LEN16(gf_tap_of(c, dl) + 24u);
        if (used + n + no > avail)
            return 0;
        f->fdn[k] = (struct rline){ b + used, n, 0 };
        used += n;
        f->out[k] = (struct rline){ b + used, no, 0 };
        used += no;
    }
    for (int j = 0; j < 4; j++) {
        const uint32_t n = GF_LEN16(rvb_scaled(c->apd[j]) + 32u);
        if (used + n > avail)
            return 0;
        f->diff[j] = (struct rline){ b + used, n, 0 };
        used += n;
    }
    if (c->er)
        for (int j = 0; j < 8; j++) {
            const uint32_t n = GF_LEN16(rvb_scaled(c->er->apd[j & 3]) + 32u);
            if (used + n > avail)
                return 0;
            f->erap[j] = (struct rline){ b + used, n, 0 };
            used += n;
        }
    if (used + GF_NL * GF_MAX_NST > avail)
        return 0;
    f->aps = b + used;
    used += GF_NL * GF_MAX_NST;
    return used;
}

static inline void gf_design(struct gf *f, const struct gf_cfg *c, const struct gf_knobs *k, float fs)
{
    struct gf_des *d = &f->d;
    const float fe = 0.5f * fs, tq = 0.25f * c->tap;
    float rsum = 0.0f;
    const float r13 = wvfx_clamp(c->r13 * k->r13_mul, 0.04f, 1.5f);
    for (int i = 0; i < GF_NL; i++) {
        d->delay[i] = rvb_scaled(c->delay[i]);
        d->tap[i] = gf_tap_of(c, d->delay[i]);
        rsum += rvb_damp_design(&d->damp[i], d->delay[i], k->time, r13, c->p37, c->p38, fe, fs);
    }
    (void)tq;
    const float x = modfx_pow(rsum * (1.0f / GF_NL), -0.25f);
    rvb_fo_shelf(c->p38 * x, c->p38 / x, fs, &d->tone2.a, &d->tone2.b, &d->tone2.c);
    const float g = modfx_pow(r13, 0.5f), c1 = 2.0f * g / (1.0f + g);
    d->tone1 = (struct op){ 1.0f / c1, (c1 - 1.0f) / c1, 0.0f };
    d->kf = -2.0f / GF_NL * wvfx_clamp(c->diff * k->diff_mul, 0.0f, 1.0f);
    for (int j = 0; j < 4; j++)
        d->apd[j] = rvb_scaled(c->apd[j]);
    d->ap_mix = wvfx_clamp(c->ap_mix * k->diff_mul, 0.0f, 0.95f);
    d->er_gain = 0.0f;
    if (c->er) {
        d->er_gain = c->er->gain;
        const float sc = fs / 48000.0f;
        for (int j = 0; j < 8; j++) {
            d->erl[j] = (uint32_t)((float)(c->er->df + c->er->dl[j]) * sc);
            d->err[j] = (uint32_t)((float)(c->er->df + c->er->dr[j]) * sc);
        }
        for (int j = 0; j < 4; j++)
            d->erapd[j] = rvb_scaled(c->er->apd[j]) + 16u;
    }
    d->lfo_inc = 2.0f * c->lrate * MODFX_TWO_PI / fs;       /* per frame at the engine's rate */
    d->width = k->width;
}

/* a modulated line: (1 - fr) x[w - ip + i] + fr x[w - ip - 1 + i], pos = lfo x swing + D (>= 8) */
static inline void gf_line_mod(const struct rline *l, const float *lfo, float swing, float dk, float *y)
{
    const float *b = l->buf;
    const int32_t size = (int32_t)l->size;
    for (int i = 0; i < GF_H; i++) {
        float pos = lfo[i] * swing + dk;
        if (!(pos >= 8.0f))
            pos = 8.0f;
        const int ip = (int)pos;
        const float fr = pos - (float)ip;
        int32_t r = (int32_t)l->w - ip - 1 + i;
        if (r < 0)
            r += size;
        const int32_t r1 = r + 1 < size ? r + 1 : 0;
        y[i] = (1.0f - fr) * b[r1] + fr * b[r];
    }
}

/* four Schroeder all-passes (0.707) on x (H frames), then x = amt y + (1 - amt) x */
static inline void gf_diffuse(struct rline *ap, const uint32_t *dl, float amt, float *x, int n)
{
    float cur[GF_N];
    for (int i = 0; i < n; i++)
        cur[i] = x[i];
    for (int j = 0; j < 4; j++) {
        float del[GF_N], wb[GF_N];
        rl_read(&ap[j], dl[j], del, n);
        for (int i = 0; i < n; i++) {
            const float w = cur[i] - 0.707f * del[i];
            wb[i] = w;
            cur[i] = 0.707f * w + del[i];
        }
        rl_write(&ap[j], wb, n);
    }
    const float k = 1.0f - amt;
    for (int i = 0; i < n; i++)
        x[i] = amt * cur[i] + k * x[i];
}

/*
 * 16 frames: x = the stereo input; wl / wr = the wet, at full rate, after the width. pd and fr are the shared
 * predelay line and front (rvb.h); `on` = the input open.
 */
static inline void gf_step(struct gf *f, const struct gf_cfg *c, struct rline *pd, struct rvb_front *fr,
                           const struct rvb_fdes *fd, const float *x, int on, float *wl, float *wr)
{
    const struct gf_des *d = &f->d;
    float xin[GF_N], e[GF_N], xd[GF_H], y[GF_NL][GF_H], hl[GF_H], hr[GF_H], l[GF_N], r[GF_N], erl[GF_N], err[GF_N];
    float lfo[4][GF_H];

    /* the early reflections: 16 taps of the predelay line, read before the front writes it */
    for (int i = 0; i < GF_N; i++)
        erl[i] = err[i] = 0.0f;
    if (c->er) {
        for (int j = 0; j < 8; j++) {
            float za[GF_N], zb[GF_N];
            const float *pa = rl_span(pd, fd->pd + d->erl[j], za, GF_N), *pb = rl_span(pd, fd->pd + d->err[j], zb, GF_N);
            const float ga = c->er->gl[j], gb = c->er->gr[j];
            for (int i = 0; i < GF_N; i++) {
                erl[i] += pa[i] * ga;
                err[i] += pb[i] * gb;
            }
        }
        if (c->er->ap > 0.001f) {
            gf_diffuse(f->erap, d->erapd, c->er->ap, erl, GF_N);
            gf_diffuse(f->erap + 4, d->erapd, c->er->ap, err, GF_N);
        }
    }

    rvb_front(fr, pd, fd, x, on, xin, e);
    rvb_down(f->dn, 64, 2, rvb_dn2, xin, xd);
    if (d->ap_mix > 0.001f)
        gf_diffuse(f->diff, d->apd, d->ap_mix, xd, GF_H);

    if (c->mod_step) {
        f->ph = modfx_rotate(f->ph, d->lfo_inc, GF_H, lfo[0], lfo[1]);
        for (int i = 0; i < GF_H; i++) {
            lfo[2][i] = -lfo[0][i];
            lfo[3][i] = -lfo[1][i];
        }
    }
    for (int k = 0; k < GF_NL; k++) {
        if (c->mod_step && k % c->mod_step == 0)
            gf_line_mod(&f->fdn[k], lfo[k & 3], c->lamp, (float)d->delay[k], y[k]);
        else
            rl_read(&f->fdn[k], d->delay[k], y[k], GF_H);
    }

    if (c->nst) {
        for (int k = 0; k < GF_NL; k += 4) {
            float *a = f->aps + k * GF_MAX_NST;
            for (int i = 0; i < GF_H; i += 4)
                rvb_disperse4x4(a, y[k] + i, a + GF_MAX_NST, y[k + 1] + i, a + 2 * GF_MAX_NST, y[k + 2] + i,
                                a + 3 * GF_MAX_NST, y[k + 3] + i, c->nst, c->ap_g);
        }
    }
    for (int k = 0; k < GF_NL; k++) {
        rvb_damp_run(&d->damp[k], f->sd[k], y[k], GF_H);
        rl_write(&f->out[k], y[k], GF_H);
    }

    for (int i = 0; i < GF_H; i++) {
        float sm = 0.0f, lv = 0.0f;
        for (int k = 0; k < GF_NL; k += 2) {
            sm = (sm + y[k][i]) + y[k + 1][i];
            lv = (lv + y[k][i]) - y[k + 1][i];
        }
        xd[i] = xd[i] + d->kf * sm;
        hl[i] = lv * (1.0f / GF_NL);
    }
    for (int k = 0; k < GF_NL; k++) {
        float q[GF_H];
        for (int i = 0; i < GF_H; i++)
            q[i] = xd[i] + y[k][i];
        rl_write(&f->fdn[k], q, GF_H);
    }

    for (int i = 0; i < GF_H; i++)
        hr[i] = 0.0f;
    for (int k = 0; k < GF_NL; k += 2) {
        float za[GF_H], zb[GF_H];
        const float *pa = rl_span(&f->out[k], d->tap[k], za, GF_H), *pb = rl_span(&f->out[k + 1], d->tap[k + 1], zb, GF_H);
        for (int i = 0; i < GF_H; i++)
            hr[i] = (hr[i] + pa[i]) - pb[i];
    }
    for (int i = 0; i < GF_H; i++)
        hr[i] *= 1.0f / GF_NL;

    op_block(&d->tone1, &f->s_t1[0], hl, GF_H);
    op_block(&d->tone1, &f->s_t1[1], hr, GF_H);
    op_block(&d->tone2, &f->s_t2[0], hl, GF_H);
    op_block(&d->tone2, &f->s_t2[1], hr, GF_H);
    rvb_up(f->up[0], 2, rvb_up2, hl, l);
    rvb_up(f->up[1], 2, rvb_up2, hr, r);

    const float w = d->width, ge = d->er_gain;
    for (int i = 0; i < GF_N; i++) {
        const float lv = l[i] + erl[i] * ge, rv = r[i] + err[i] * ge;
        const float m = 0.5f * (lv + rv), s = 0.5f * (lv - rv) * w;
        wl[i] = m + s;
        wr[i] = m - s;
    }
}
