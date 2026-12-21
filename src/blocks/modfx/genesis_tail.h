/*
 * Tail modulation of the Genesis reverb (docs/genesis.md), on the stereo wet signal, 16 frames at a time, after the
 * reverb and before the mix:
 *   0 Off
 *   1 Vibrato  quadrature stereo pitch vibrato (a modulated delay, wet only)
 *   2 Chorus   the same delay mixed with the signal, a little cross-feedback
 *   3 Phaser   four all-pass stages per side, the two sides a quarter turn apart, feedback with the depth
 *   4 Tremolo  a smooth VCA, the right side 120 degrees behind the left
 *
 * What makes it safe to move while the tail rings:
 *   - the delay lines are written in every mode, so a mode switch finds fresh frames, not old ones;
 *   - the blend between the dry tail and the modulated one is ramped over the block; a change of mode first ramps
 *     the blend to 0, then takes the new mode, then ramps up: no click on any knob;
 *   - the delay is read through the 4-point cubic of modfx.h (a linear read dulls the highs of a long tail);
 *   - the phaser's all-pass coefficients are computed at the ends of the block and interpolated, not per frame.
 */
#pragma once

#include "modfx.h"

#define GTAIL_LEN    1024u                       /* a power of two: 17.5 ms of chorus at most */
#define GTAIL_MASK   (GTAIL_LEN - 1u)
#define GTAIL_STRIDE (GTAIL_LEN + MODFX_MIRROR + 1u)
#define GTAIL_FLOATS (2u * GTAIL_STRIDE)
#define GTAIL_OPTS   "Off\0Vibrato\0Chorus\0Phaser\0Tremolo\0"

enum gtail_mode { GTAIL_OFF, GTAIL_VIBRATO, GTAIL_CHORUS, GTAIL_PHASER, GTAIL_TREMOLO, GTAIL_NMODES };

struct gtail_des {
    int mode;
    float inc;                                   /* LFO turns per frame */
    float depth;                                 /* 0..1 */
    float mix;                                   /* 0..1: modulated tail against the plain one */
};

struct gtail_state {
    float *buf[2];                               /* GTAIL_STRIDE frames each */
    uint32_t w;
    int mode;                                    /* the mode running (follows the design when the blend is 0) */
    float ph, bl;                                /* LFO turns 0..1, the blend now */
    float ap[2][4], fb[2];
};

static inline void gtail_reset(struct gtail_state *t)
{
    t->w = 0;
    t->ph = 0.0f;
    t->bl = 0.0f;
    t->mode = GTAIL_OFF;
    for (int c = 0; c < 2; c++) {
        t->fb[c] = 0.0f;
        for (int j = 0; j < 4; j++)
            t->ap[c][j] = 0.0f;
    }
}

/* the delay lines are cleared by whoever owns the pool: they sit at the start of it, outside every type's region */
static inline void gtail_init(struct gtail_state *t, float *mem)
{
    t->buf[0] = mem;
    t->buf[1] = mem + GTAIL_STRIDE;
    gtail_reset(t);
}

static inline void gtail_design(struct gtail_des *d, const float *k, int kmode, int krate, int kdepth, int kmix, float fs)
{
    d->mode = modfx_option(k[kmode], GTAIL_NMODES);
    d->inc = wvfx_clamp(k[krate], 0.1f, 10.0f) / fs;
    d->depth = wvfx_clamp(k[kdepth], 0.0f, 100.0f) * 0.01f;
    d->mix = wvfx_clamp(k[kmix], 0.0f, 100.0f) * 0.01f;
}

static inline float gtail_phaser_a(float ph, float depth, float min_f, float ratio, float fs)
{
    float sn, cs;
    modfx_sincos(ph, &sn, &cs);
    const float f = min_f * modfx_pow(ratio, 0.5f + 0.5f * depth * sn);
    const float k = modfx_prewarp(f, fs);
    return (1.0f - k) / (1.0f + k);
}

/* n = 16 frames of l, r in place */
static inline void gtail_run(struct gtail_state *t, const struct gtail_des *d, float *l, float *r, int n, float fs)
{
    const float target = d->mode != GTAIL_OFF && d->depth > 0.0001f ? d->mix : 0.0f;
    float bl_to = t->mode == d->mode ? target : 0.0f;       /* a change of mode goes through 0 */
    if (t->mode != d->mode && t->bl <= 0.0001f) {
        t->mode = d->mode;
        t->bl = 0.0f;
        t->fb[0] = t->fb[1] = 0.0f;
        for (int c = 0; c < 2; c++)
            for (int j = 0; j < 4; j++)
                t->ap[c][j] = 0.0f;
        bl_to = target;
    }

    float yl[16], yr[16], dl[16], dr[16];
    uint32_t w = t->w;
    const float inc = d->inc;
    float ph = t->ph;
    for (int i = 0; i < n; i++) {                            /* the lines always follow the tail */
        dl[i] = l[i];
        dr[i] = r[i];
    }

    if (t->mode == GTAIL_OFF || (t->bl <= 0.0001f && bl_to <= 0.0001f)) {
        for (int i = 0; i < n; i++) {
            t->buf[0][w] = dl[i];
            t->buf[1][w] = dr[i];
            if (w < MODFX_MIRROR) {
                t->buf[0][GTAIL_LEN + w] = dl[i];
                t->buf[1][GTAIL_LEN + w] = dr[i];
            }
            w = (w + 1u) & GTAIL_MASK;
        }
        t->w = w;
        ph += inc * (float)n;
        t->ph = ph - (float)(int)ph;
        t->bl = 0.0f;
        return;
    }

    const float depth = d->depth;
    if (t->mode == GTAIL_VIBRATO || t->mode == GTAIL_CHORUS) {
        const int chorus = t->mode == GTAIL_CHORUS;
        const float center = (chorus ? 0.012f : 0.0045f) * fs, swing = (chorus ? 0.0055f : 0.0032f) * fs * depth;
        const float fbg = chorus ? 0.15f * depth : 0.0f;
        float fbl = t->fb[0], fbr = t->fb[1];
        for (int i = 0; i < n; i++) {
            float sn, cs;
            modfx_sincos(ph, &sn, &cs);                      /* L = sin, R = cos: a quarter turn apart */
            const float xl = dl[i] + fbr * fbg, xr = dr[i] + fbl * fbg;
            t->buf[0][w] = xl;
            t->buf[1][w] = xr;
            if (w < MODFX_MIRROR) {
                t->buf[0][GTAIL_LEN + w] = xl;
                t->buf[1][GTAIL_LEN + w] = xr;
            }
            fbl = modfx_tap(t->buf[0], GTAIL_MASK, w, center + swing * sn);
            fbr = modfx_tap(t->buf[1], GTAIL_MASK, w, center + swing * cs);
            yl[i] = chorus ? 0.7071f * (dl[i] + fbl) : fbl;
            yr[i] = chorus ? 0.7071f * (dr[i] + fbr) : fbr;
            w = (w + 1u) & GTAIL_MASK;
            ph += inc;
            if (ph >= 1.0f)
                ph -= 1.0f;
        }
        t->fb[0] = fbl;
        t->fb[1] = fbr;
    } else {
        for (int i = 0; i < n; i++) {                        /* keep the lines fresh for a switch to vibrato */
            t->buf[0][w] = dl[i];
            t->buf[1][w] = dr[i];
            if (w < MODFX_MIRROR) {
                t->buf[0][GTAIL_LEN + w] = dl[i];
                t->buf[1][GTAIL_LEN + w] = dr[i];
            }
            w = (w + 1u) & GTAIL_MASK;
        }
        if (t->mode == GTAIL_PHASER) {
            const float min_f = 220.0f, ratio = 2800.0f / 220.0f, fbg = 0.45f * depth;
            const float ph1 = ph + inc * (float)n;
            float a0 = gtail_phaser_a(ph, depth, min_f, ratio, fs);
            float b0 = gtail_phaser_a(ph + 0.25f, depth, min_f, ratio, fs);
            const float a1 = gtail_phaser_a(ph1, depth, min_f, ratio, fs);
            const float b1 = gtail_phaser_a(ph1 + 0.25f, depth, min_f, ratio, fs);
            const float da = (a1 - a0) / (float)n, db = (b1 - b0) / (float)n;
            float fbl = t->fb[0], fbr = t->fb[1];
            for (int i = 0; i < n; i++) {
                float x0 = dl[i] + fbl * fbg, x1 = dr[i] + fbr * fbg;
                for (int st = 0; st < 4; st++) {
                    const float y0 = t->ap[0][st] - a0 * x0;
                    t->ap[0][st] = x0 + a0 * y0;
                    x0 = y0;
                    const float y1 = t->ap[1][st] - b0 * x1;
                    t->ap[1][st] = x1 + b0 * y1;
                    x1 = y1;
                }
                fbl = x0;
                fbr = x1;
                yl[i] = 0.5f * (dl[i] + x0);
                yr[i] = 0.5f * (dr[i] + x1);
                a0 += da;
                b0 += db;
            }
            t->fb[0] = fbl;
            t->fb[1] = fbr;
            ph += inc * (float)n;
            ph -= (float)(int)ph;
        } else {                                             /* tremolo: 1 .. 1 - depth, the right 120 degrees behind */
            for (int i = 0; i < n; i++) {
                float s0, c0, s1, c1;
                modfx_sincos(ph, &s0, &c0);
                modfx_sincos(ph - 0.33333334f, &s1, &c1);
                yl[i] = dl[i] * (1.0f - depth * (0.5f - 0.5f * s0));
                yr[i] = dr[i] * (1.0f - depth * (0.5f - 0.5f * s1));
                ph += inc;
                if (ph >= 1.0f)
                    ph -= 1.0f;
            }
        }
    }

    float bl = t->bl;
    const float db = (bl_to - bl) / (float)n;
    for (int i = 0; i < n; i++) {
        bl += db;
        l[i] = dl[i] + bl * (yl[i] - dl[i]);
        r[i] = dr[i] + bl * (yr[i] - dr[i]);
    }
    t->bl = bl_to;
    t->w = w;
    t->ph = ph;
}
