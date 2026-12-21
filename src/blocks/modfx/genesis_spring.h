/*
 * The Genesis reverb's spring engine (docs/genesis.md): two springs of four lines at a quarter of the rate (11.025
 * kHz) behind a 128-tap decimator, the left side the first spring, the right the second. Per line a chain of
 * first-order all-passes of coefficient -0.5 (the dispersion: the highs travel later than the lows, the "chirp" of
 * a spring), the damping one-pole and the low shelf. The tank of a spring (lines a b c d, read A B C D):
 *     out += C;  c <- (1 - k) A + k D;  b <- (1 - k) D + k A;  d <- C;  a <- allpass(B) + X
 * with a Schroeder all-pass of its own on B. Before the tank a mild drive, u = clamp(10 d X + 1, 0, 4) ->
 * (u^2 - u^3 / 6 - 5/6) / (15 d); after it the 4x interpolator and the spring's tone (a first-order high-pass).
 *
 * The geometry, the dispersion depth and the tone are those of the Spring block's Combo Spring (docs/plate.md): a
 * first echo 33 and 41 ms after the input, a round trip of 66 and 82 ms.
 */
#pragma once

#include "rvb.h"

#define GS_N  RVB_N
#define GS_Q  (GS_N / 4)
#define GS_NL 8
#define GS_NST 64u
#define GS_LEN16(n) ((((uint32_t)(n)) + 15u) & ~15u)

struct gs_cfg {
    uint16_t delay[GS_NL];       /* frames at 48 kHz at the quarter rate (scaled by rvb_scaled) */
    uint8_t nst;
    float r13, p37, p38;         /* as the FDN's */
    float ap, apd;               /* the Schroeder all-pass: amount, delay (frames at 48 kHz, x 204) */
    float kc;                    /* the coupling at Diffusion 50 % */
    float drive;                 /* the drive's d */
    float post[6];               /* the tone, an analog prototype (rvb_from_analog) */
};

struct gs_knobs {
    float time, r13_mul, diff_mul, width;
};

struct gs_des {
    uint32_t delay[GS_NL], apd;
    struct rvb_damp damp[GS_NL];
    struct bq tone;
    float kc, kd, k10, kdrv, gout, width, ap;
};

struct gs {
    struct rline line[GS_NL], sap[2];
    float *aps;
    struct gs_des d;
    float sd[GS_NL][2];
    float dn[128 - 4 + GS_N], up[2][31 + GS_Q];
    float s_tone[2][2], s_hc[2][2];
};

static inline uint32_t gs_layout(struct gs *f, const struct gs_cfg *c, float *b, uint32_t avail)
{
    uint32_t used = 0;
    for (int k = 0; k < GS_NL; k++) {
        const uint32_t n = GS_LEN16(rvb_scaled(c->delay[k]) + 32u);
        if (used + n > avail)
            return 0;
        f->line[k] = (struct rline){ b + used, n, 0 };
        used += n;
    }
    for (int j = 0; j < 2; j++) {
        const uint32_t n = GS_LEN16((uint32_t)(204.0f * c->apd * 0.91875f) + 32u);
        if (used + n > avail)
            return 0;
        f->sap[j] = (struct rline){ b + used, n, 0 };
        used += n;
    }
    if (used + GS_NL * GS_NST > avail)
        return 0;
    f->aps = b + used;
    used += GS_NL * GS_NST;
    return used;
}

static inline void gs_design(struct gs *f, const struct gs_cfg *c, const struct gs_knobs *k, const struct rvb_fdes *fd,
                             float fs)
{
    struct gs_des *d = &f->d;
    const float fe = 0.25f * fs, r13 = wvfx_clamp(c->r13 * k->r13_mul, 0.04f, 1.5f);
    for (int i = 0; i < GS_NL; i++) {
        d->delay[i] = rvb_scaled(c->delay[i]);
        rvb_damp_design(&d->damp[i], d->delay[i], k->time, r13, c->p37, c->p38, fe, fs);
    }
    d->apd = (uint32_t)((204.0f * c->apd) * (fs / 48000.0f));
    d->ap = c->ap;
    d->k10 = 10.0f * c->drive;
    d->kdrv = 1.0f / (1.5f * d->k10);
    d->tone = rvb_from_analog(c->post, fs);
    d->kc = wvfx_clamp(c->kc * k->diff_mul, 0.0f, 0.2f);
    d->kd = 1.0f - d->kc;
    d->gout = 0.5f;
    d->width = k->width;
    (void)fd;
}

static inline void gs_allpass(struct rline *l, uint32_t dl, float amt, float *x)
{
    float t[GS_Q], w[GS_Q];
    rl_read(l, dl, t, GS_Q);
    for (int i = 0; i < GS_Q; i++)
        w[i] = t[i] * -0.707f + x[i];
    rl_write(l, w, GS_Q);
    const float k = 1.0f - amt;
    for (int i = 0; i < GS_Q; i++)
        x[i] = (w[i] * 0.707f + t[i]) * amt + x[i] * k;
}

static inline void gs_step(struct gs *f, const struct gs_cfg *c, struct rline *pd, struct rvb_front *fr,
                           const struct rvb_fdes *fd, const float *x, int on, float *wl, float *wr)
{
    const struct gs_des *d = &f->d;
    float xin[GS_N], e[GS_N], xd[GS_Q], o[2][GS_Q], ou[2][GS_N], tmp[GS_Q], y[GS_NL][GS_Q];

    rvb_front(fr, pd, fd, x, on, xin, e);
    for (int i = 0; i < GS_N; i++) {
        float u = d->k10 * xin[i] + 1.0f;
        u = __builtin_fminf(__builtin_fmaxf(u, 0.0f), 4.0f);
        const float u2 = u * u;
        xin[i] = ((u2 - (u * u2) * 0.166666672f) - 0.833333313f) * d->kdrv;
    }
    rvb_down(f->dn, 128, 4, rvb_dn4, xin, xd);

    for (int k = 0; k < GS_NL; k++)
        rl_read(&f->line[k], d->delay[k], y[k], GS_Q);
    for (int k = 0; k < GS_NL; k += 4) {
        float *a = f->aps + k * GS_NST;
        rvb_disperse4x4(a, y[k], a + GS_NST, y[k + 1], a + 2 * GS_NST, y[k + 2], a + 3 * GS_NST, y[k + 3], c->nst, -0.5f);
    }
    for (int k = 0; k < GS_NL; k++)
        rvb_damp_run(&d->damp[k], f->sd[k], y[k], GS_Q);

    const float kc = d->kc, kd = d->kd;
    for (int sp = 0; sp < 2; sp++) {
        const int b = 4 * sp;
        float *ya = y[b], *yb = y[b + 1], *yc = y[b + 2], *yy = y[b + 3];
        for (int i = 0; i < GS_Q; i++) {
            o[sp][i] = yc[i] * d->gout;
            tmp[i] = ya[i] * kd + yy[i] * kc;
        }
        rl_write(&f->line[b + 2], tmp, GS_Q);
        for (int i = 0; i < GS_Q; i++)
            tmp[i] = yy[i] * kd + ya[i] * kc;
        rl_write(&f->line[b + 1], tmp, GS_Q);
        rl_write(&f->line[b + 3], yc, GS_Q);
        gs_allpass(&f->sap[sp], d->apd, d->ap, yb);
        for (int i = 0; i < GS_Q; i++)
            tmp[i] = yb[i] + xd[i];
        rl_write(&f->line[b], tmp, GS_Q);
    }

    for (int sp = 0; sp < 2; sp++) {
        rvb_up(f->up[sp], 4, rvb_up4, o[sp], ou[sp]);
        bq_block(&d->tone, f->s_tone[sp], ou[sp], GS_N);
        bq_block(&fd->hicut, f->s_hc[sp], ou[sp], GS_N);
    }
    const float w = d->width;
    for (int i = 0; i < GS_N; i++) {
        const float m = 0.5f * (ou[0][i] + ou[1][i]), s = 0.5f * (ou[0][i] - ou[1][i]) * w;
        wl[i] = m + s;
        wr[i] = m - s;
    }
}
