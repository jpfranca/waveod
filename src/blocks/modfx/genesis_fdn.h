/*
 * Shared 16-line half-rate (22.05 kHz) Householder FDN reverb + Genesis tail modulation,
 * parameterized per model (Cathedral, Luna/Cloud, Steel Plate).
 *
 * Zero mutable statics: all state lives in `struct gfdn_state` (OCRAM) and `buffer` (SDRAM).
 */
#pragma once

#include "rvb.h"
#include "genesis_tail.h"

#define GFDN_N  RVB_N
#define GFDN_H  (GFDN_N / 2)
#define GFDN_NL 16
#define GFDN_MAX_LINE 6800u
#define GFDN_LEN16(n) ((((uint32_t)(n)) + 15u) & ~15u)
#define GFDN_PD_LEN   GFDN_LEN16(22050u + 64u)
#define GFDN_FDN_LEN  GFDN_LEN16(GFDN_MAX_LINE + 32u)
#define GFDN_OUT_LEN  GFDN_LEN16(1200u + 32u)
#define GFDN_AP_LEN   4u
#define GFDN_DIFF_LEN 320u
#define GFDN_BUF_FLOATS \
    (GFDN_PD_LEN + GFDN_NL * GFDN_FDN_LEN + GFDN_NL * GFDN_OUT_LEN + GFDN_NL * GFDN_AP_LEN + 4u * GFDN_DIFF_LEN + GENESIS_TAIL_FLOATS)

enum {
    GK_TIME, GK_PREDELAY, GK_MIX, GK_LEVEL, GK_HICUT, GK_LOWCUT,
    GK_TAIL_MOD, GK_MOD_RATE, GK_MOD_DEPTH, GK_MOD_MIX, GK_SPILL, GK_NKNOBS
};

struct gfdn_cfg {
    uint16_t delay[GFDN_NL];   /* line delays at 48 kHz (scaled by rvb_scaled) */
    uint8_t nst;               /* dispersion all-pass stages per line (0..4) */
    float ap_g;                /* dispersion all-pass coefficient */
    float diff;                /* Householder diffusion (0..1) */
    float r13;                 /* HF damping ratio (>1 = darker, ~1.1 = bright) */
    float p37;                 /* LF damping ratio */
    float p38;                 /* LF shelf corner (Hz) */
    float tap;                 /* R output tap fraction */
    float width;               /* stereo width */
    float in_diff;             /* input diffusion all-pass coeff (0 = off, >0 = cloud bloom) */
};

struct gfdn_design {
    int spill;
    uint32_t delay[GFDN_NL], tap[GFDN_NL];
    struct rvb_fdes f;
    struct rvb_damp damp[GFDN_NL];
    struct op tone1, tone2;
    struct genesis_tail_des tail;
    float kf, gw, gd;
};

struct gfdn_state {
    struct rline pd, fdn[GFDN_NL], out[GFDN_NL], diff[4];
    float *aps;
    float knobs[GK_NKNOBS];
    int designed, idle, quiet;
    struct gfdn_design d;
    struct rvb_front fr;
    struct genesis_tail_state tail;
    float sd[GFDN_NL][2];
    float dn[64 - 2 + GFDN_N], up[2][31 + GFDN_H];
    float s_t1[2], s_t2[2];
    float gw, gd, gt;
};

static inline void gfdn_design(struct gfdn_state *s, const struct gfdn_cfg *cfg, const float *k, float fs)
{
    struct gfdn_design *d = &s->d;
    const float fe = 0.5f * fs;
    d->spill = k[GK_SPILL] >= 0.5f;
    rvb_front_design(&d->f, k, GK_PREDELAY, GK_LOWCUT, GK_HICUT, 5, 0.0f, 0.0f, 0.707f, 0.707f, 0.9989f, 1, fs);

    const float time = wvfx_clamp(k[GK_TIME], 0.2f, 30.0f);
    const float tq = 0.25f * cfg->tap;
    float rsum = 0.0f;
    for (int i = 0; i < GFDN_NL; i++) {
        d->delay[i] = rvb_scaled(cfg->delay[i]);
        if (d->delay[i] >= GFDN_MAX_LINE)
            d->delay[i] = GFDN_MAX_LINE - 1u;
        d->tap[i] = (uint32_t)((float)d->delay[i] * tq) + 8u;
        if (d->tap[i] >= 1150u)
            d->tap[i] = 1150u;
        rsum += rvb_damp_design(&d->damp[i], d->delay[i], time, cfg->r13, cfg->p37, cfg->p38, fe, fs);
    }

    const float x = modfx_pow(rsum * (1.0f / GFDN_NL), -0.25f);
    rvb_fo_shelf(cfg->p38 * x, cfg->p38 / x, fs, &d->tone2.a, &d->tone2.b, &d->tone2.c);
    const float g = modfx_pow(cfg->r13, 0.5f), c1 = 2.0f * g / (1.0f + g);
    d->tone1 = (struct op){ c1, 0.0f, 1.0f - c1 };
    d->kf = -2.0f / GFDN_NL * cfg->diff;

    const float mix = wvfx_clamp(k[GK_MIX], 0.0f, 100.0f) * 0.01f;
    const float level = wvfx_db(wvfx_clamp(k[GK_LEVEL], -24.0f, 12.0f));
    float gw, gd;
    modfx_mix(mix, &gw, &gd);
    d->gw = gw * level;
    d->gd = gd * level;

    genesis_tail_design(&d->tail, k[GK_TAIL_MOD], k[GK_MOD_RATE], k[GK_MOD_DEPTH], k[GK_MOD_MIX], fs);
}

static inline void gfdn_step(struct gfdn_state *s, const struct gfdn_cfg *cfg, float *x, int on, float fs)
{
    const struct gfdn_design *d = &s->d;
    float xin[GFDN_N], e[GFDN_N], xd[GFDN_H], y[GFDN_NL][GFDN_H], l[GFDN_N], r[GFDN_N];

    rvb_front(&s->fr, &s->pd, &d->f, x, on, xin, e);
    rvb_down(s->dn, 64, 2, rvb_dn2, xin, xd);

    if (cfg->in_diff > 0.001f) {
        static const uint32_t dlen[4] = { 67u, 113u, 179u, 251u };
        const float g = cfg->in_diff;
        for (int j = 0; j < 4; j++) {
            float del[GFDN_H];
            rl_read(&s->diff[j], dlen[j], del, GFDN_H);
            float wbuf[GFDN_H];
            for (int i = 0; i < GFDN_H; i++) {
                const float v = xd[i] + g * del[i];
                wbuf[i] = v;
                xd[i] = del[i] - g * v;
            }
            rl_write(&s->diff[j], wbuf, GFDN_H);
        }
    }

    for (int k = 0; k < GFDN_NL; k++)
        rl_read(&s->fdn[k], d->delay[k], y[k], GFDN_H);

    if (cfg->nst > 0) {
        for (int k = 0; k < GFDN_NL; k += 4) {
            float *a = s->aps + k * GFDN_AP_LEN;
            for (int i = 0; i < GFDN_H; i += 4)
                rvb_disperse4x4(a, y[k] + i, a + GFDN_AP_LEN, y[k + 1] + i,
                                a + 2 * GFDN_AP_LEN, y[k + 2] + i, a + 3 * GFDN_AP_LEN, y[k + 3] + i,
                                cfg->nst, cfg->ap_g);
        }
    }

    for (int k = 0; k < GFDN_NL; k++) {
        rvb_damp_run(&d->damp[k], s->sd[k], y[k], GFDN_H);
        rl_write(&s->out[k], y[k], GFDN_H);
    }

    float hl[GFDN_H], hr[GFDN_H];
    for (int i = 0; i < GFDN_H; i++) {
        float sm = 0.0f, lv = 0.0f;
        for (int k = 0; k < GFDN_NL; k += 2) {
            sm = (sm + y[k][i]) + y[k + 1][i];
            lv = (lv + y[k][i]) - y[k + 1][i];
        }
        xd[i] = xd[i] + d->kf * sm;
        hl[i] = lv * (1.0f / GFDN_NL);
    }

    for (int k = 0; k < GFDN_NL; k++) {
        float q[GFDN_H];
        for (int i = 0; i < GFDN_H; i++)
            q[i] = xd[i] + y[k][i];
        rl_write(&s->fdn[k], q, GFDN_H);
    }

    for (int i = 0; i < GFDN_H; i++)
        hr[i] = 0.0f;
    for (int k = 0; k < GFDN_NL; k += 2) {
        float za[GFDN_H], zb[GFDN_H];
        const float *pa = rl_span(&s->out[k], d->tap[k], za, GFDN_H);
        const float *pb = rl_span(&s->out[k + 1], d->tap[k + 1], zb, GFDN_H);
        for (int i = 0; i < GFDN_H; i++)
            hr[i] = (hr[i] + pa[i]) - pb[i];
    }
    for (int i = 0; i < GFDN_H; i++)
        hr[i] *= 1.0f / GFDN_NL;

    op_block(&d->tone1, &s->s_t1[0], hl, GFDN_H);
    op_block(&d->tone1, &s->s_t1[1], hr, GFDN_H);
    op_block(&d->tone2, &s->s_t2[0], hl, GFDN_H);
    op_block(&d->tone2, &s->s_t2[1], hr, GFDN_H);
    rvb_up(s->up[0], 2, rvb_up2, hl, l);
    rvb_up(s->up[1], 2, rvb_up2, hr, r);

    const float w = cfg->width, a = w < 0.0f ? -w : w, g = 1.0f / (1.0f + a), gs = w * g;
    float wl[GFDN_N], wr[GFDN_N];
    for (int i = 0; i < GFDN_N; i++) {
        const float lv = l[i] + e[i], rv = r[i] + e[i];
        const float mm = (lv + rv) * g, sd = (lv - rv) * gs;
        wl[i] = mm + sd;
        wr[i] = mm - sd;
    }

    genesis_tail_run(&s->tail, &d->tail, wl, wr, GFDN_N, fs);

    for (int i = 0; i < GFDN_N; i++) {
        x[2 * i] = wl[i];
        x[2 * i + 1] = wr[i];
    }
}

static inline int gfdn_changed(struct gfdn_state *s, const float *k)
{
    int c = !s->designed;
    for (int i = 0; i < GK_NKNOBS; i++)
        if (k[i] != s->knobs[i]) {
            c = 1;
            s->knobs[i] = k[i];
        }
    s->designed = 1;
    return c;
}

static inline int gfdn_init(struct gfdn_state *s, void *buffer, const struct gfdn_cfg *cfg, const float *knobs)
{
    for (unsigned i = 0; i < sizeof *s / sizeof(float); i++)
        ((float *)s)[i] = 0.0f;
    float *b = buffer;
    for (uint32_t i = 0; i < GFDN_BUF_FLOATS; i++)
        b[i] = 0.0f;
    s->pd = (struct rline){ b, GFDN_PD_LEN, 0 };
    b += GFDN_PD_LEN;
    for (int i = 0; i < GFDN_NL; i++, b += GFDN_FDN_LEN)
        s->fdn[i] = (struct rline){ b, GFDN_FDN_LEN, 0 };
    for (int i = 0; i < GFDN_NL; i++, b += GFDN_OUT_LEN)
        s->out[i] = (struct rline){ b, GFDN_OUT_LEN, 0 };
    s->aps = b;
    b += GFDN_NL * GFDN_AP_LEN;
    for (int i = 0; i < 4; i++, b += GFDN_DIFF_LEN)
        s->diff[i] = (struct rline){ b, GFDN_DIFF_LEN, 0 };
    genesis_tail_init(&s->tail, b);
    s->idle = 1;
    s->gt = 1.0f;
    gfdn_changed(s, knobs);
    gfdn_design(s, cfg, knobs, MODFX_FS);
    return 0;
}

static inline void gfdn_process(struct gfdn_state *s, const struct gfdn_cfg *cfg, const struct wvfx_io *io)
{
    if (gfdn_changed(s, io->knobs))
        gfdn_design(s, cfg, io->knobs, MODFX_FS);
    const int n = io->frames, on = io->enabled != 0;
    const struct gfdn_design *d = &s->d;
    const float gw = d->gw, gd = d->gd;

    if (!on && !d->spill) {
        if (!s->idle) {
            s->idle = 1;
            s->quiet = 0;
            s->fr = (struct rvb_front){ 0 };
            float *b = s->pd.buf;
            for (uint32_t i = 0; i < GFDN_BUF_FLOATS; i++)
                b[i] = 0.0f;
            for (int i = 0; i < GFDN_NL; i++)
                s->sd[i][0] = s->sd[i][1] = 0.0f;
            for (int i = 0; i < 2; i++) {
                s->s_t1[i] = s->s_t2[i] = 0.0f;
                s->tail.fb[i] = 0.0f;
                for (int j = 0; j < 4; j++)
                    s->tail.ap[i][j] = 0.0f;
            }
            s->gw = s->gd = 0.0f;
            s->gt = 1.0f;
        }
        return;
    }

    if (on) {
        s->idle = 0;
        s->quiet = 0;
    } else if (s->idle) {
        return;
    }

    float wet[2 * GFDN_N];
    for (int off = 0; off < n; off += GFDN_N) {
        float *x = io->io + 2 * off;
        for (int i = 0; i < 2 * GFDN_N; i++)
            wet[i] = x[i];
        gfdn_step(s, cfg, wet, on, MODFX_FS);
        const float tw = on ? gw : 0.0f, td = on ? gd : 0.0f, tt = on ? 0.0f : 1.0f;
        const float dw = (tw - s->gw) * (1.0f / GFDN_N);
        const float dd = (td - s->gd) * (1.0f / GFDN_N);
        const float dt = (tt - s->gt) * (1.0f / GFDN_N);
        float cgw = s->gw, cgd = s->gd, cgt = s->gt;
        for (int i = 0; i < GFDN_N; i++) {
            cgw += dw; cgd += dd; cgt += dt;
            const float gd_tot = cgd + cgt;
            x[2 * i] = gd_tot * x[2 * i] + cgw * wet[2 * i];
            x[2 * i + 1] = gd_tot * x[2 * i + 1] + cgw * wet[2 * i + 1];
        }
        s->gw = tw; s->gd = td; s->gt = tt;
    }

    if (!on) {
        float pk = 0.0f;
        for (int i = 0; i < 2 * GFDN_N; i++) {
            const float a = wet[i] < 0.0f ? -wet[i] : wet[i];
            if (a > pk)
                pk = a;
        }
        s->quiet = pk < 1e-6f ? s->quiet + n : 0;
        if (s->quiet >= 13230) {
            s->idle = 1;
            s->quiet = 0;
        }
    }
}
