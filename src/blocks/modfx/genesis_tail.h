/*
 * Shared tail modulation for the Genesis Pro-inspired reverbs:
 *   0: Off
 *   1: Vibrato  (quadrature stereo pitch vibrato on the wet tail)
 *   2: Chorus   (quadrature stereo chorus with gentle cross-feedback on the wet tail)
 *   3: Phaser   (4-stage quadrature stereo all-pass phaser on the wet tail)
 *   4: Tremolo  (smooth stereo VCA tremolo with 120-deg L/R phase offset on the wet tail)
 *
 * Runs at 44.1 kHz on wet_l / wet_r before dry/wet mix and level.
 * Delay buffer (2 * GENESIS_TAIL_LEN floats) lives in the SDRAM buffer pool.
 */
#pragma once

#include "modfx.h"

#define GENESIS_TAIL_LEN    1024u
#define GENESIS_TAIL_MASK   (GENESIS_TAIL_LEN - 1u)
#define GENESIS_TAIL_FLOATS (2u * GENESIS_TAIL_LEN)
#define GENESIS_TAIL_OPTS   "Off\0Vibrato\0Chorus\0Phaser\0Tremolo\0"

enum genesis_tail_mode {
    GTAIL_OFF = 0,
    GTAIL_VIBRATO = 1,
    GTAIL_CHORUS = 2,
    GTAIL_PHASER = 3,
    GTAIL_TREMOLO = 4,
};

struct genesis_tail_des {
    int mode;
    float inc;      /* LFO phase increment per sample (cycles/sample) */
    float depth;    /* 0..1 */
    float mix;      /* 0..1 wet-tail modulation blend */
};

struct genesis_tail_state {
    float *buf[2];
    uint32_t w;
    float ph;       /* 0..1 */
    float ap[2][4]; /* 4-stage phaser all-pass states */
    float fb[2];    /* phaser / chorus feedback state */
};

static inline void genesis_tail_init(struct genesis_tail_state *t, float *buf_mem)
{
    t->buf[0] = buf_mem;
    t->buf[1] = buf_mem + GENESIS_TAIL_LEN;
    t->w = 0;
    t->ph = 0.0f;
    for (int ch = 0; ch < 2; ch++) {
        t->fb[ch] = 0.0f;
        for (int j = 0; j < 4; j++)
            t->ap[ch][j] = 0.0f;
        for (uint32_t i = 0; i < GENESIS_TAIL_LEN; i++)
            t->buf[ch][i] = 0.0f;
    }
}

static inline void genesis_tail_design(struct genesis_tail_des *d, float mode_knob, float rate_knob, float depth_knob,
                                       float mix_knob, float fs)
{
    d->mode = modfx_option(mode_knob, 5);
    const float rate = wvfx_clamp(rate_knob, 0.1f, 10.0f);
    d->inc = rate / fs;
    d->depth = wvfx_clamp(depth_knob, 0.0f, 100.0f) * 0.01f;
    d->mix = wvfx_clamp(mix_knob, 0.0f, 100.0f) * 0.01f;
}

static inline float genesis_tail_read(const float *buf, uint32_t w, float d_samples)
{
    const uint32_t di = (uint32_t)d_samples;
    const float frac = d_samples - (float)di;
    const uint32_t i0 = (w - di) & GENESIS_TAIL_MASK;
    const uint32_t i1 = (w - di - 1u) & GENESIS_TAIL_MASK;
    return buf[i0] + frac * (buf[i1] - buf[i0]);
}

static inline void genesis_tail_run(struct genesis_tail_state *t, const struct genesis_tail_des *d,
                                    float *l, float *r, int n, float fs)
{
    if (d->mode == GTAIL_OFF || d->depth <= 0.0001f || d->mix <= 0.0001f) {
        t->ph += d->inc * (float)n;
        t->ph -= (float)(int)t->ph;
        return;
    }

    float dry_l[16], dry_r[16];
    for (int i = 0; i < n; i++) {
        dry_l[i] = l[i];
        dry_r[i] = r[i];
    }

    const float inc = d->inc;
    const float depth = d->depth;
    const float mix = d->mix;
    float ph = t->ph;

    if (d->mode == GTAIL_VIBRATO || d->mode == GTAIL_CHORUS) {
        const int is_chorus = d->mode == GTAIL_CHORUS;
        const float center = (is_chorus ? 0.012f : 0.0045f) * fs;
        const float swing = (is_chorus ? 0.0055f : 0.0032f) * fs * depth;
        const float fb_g = is_chorus ? 0.15f * depth : 0.0f;
        uint32_t w = t->w;
        float fbl = t->fb[0], fbr = t->fb[1];

        for (int i = 0; i < n; i++) {
            float sn, cs;
            modfx_sincos(ph, &sn, &cs); /* sn and cs are 90 deg apart: L = sn, R = cs */
            const float xl = l[i], xr = r[i];
            t->buf[0][w] = xl + fbr * fb_g;
            t->buf[1][w] = xr + fbl * fb_g;

            const float yl = genesis_tail_read(t->buf[0], w, center + swing * sn);
            const float yr = genesis_tail_read(t->buf[1], w, center + swing * cs);
            fbl = yl;
            fbr = yr;

            if (is_chorus) {
                l[i] = 0.65f * xl + 0.65f * yl;
                r[i] = 0.65f * xr + 0.65f * yr;
            } else {
                l[i] = yl;
                r[i] = yr;
            }

            w = (w + 1u) & GENESIS_TAIL_MASK;
            ph += inc;
            if (ph >= 1.0f)
                ph -= 1.0f;
        }
        t->w = w;
        t->fb[0] = fbl;
        t->fb[1] = fbr;
    } else if (d->mode == GTAIL_PHASER) {
        const float min_f = 220.0f, max_f = 2800.0f;
        const float ratio = max_f / min_f;
        const float fb_g = 0.45f * depth;
        float fbl = t->fb[0], fbr = t->fb[1];

        for (int i = 0; i < n; i++) {
            float sn, cs;
            modfx_sincos(ph, &sn, &cs);
            const float u0 = 0.5f + 0.5f * depth * sn;
            const float u1 = 0.5f + 0.5f * depth * cs;
            const float f0 = min_f * modfx_pow(ratio, u0);
            const float f1 = min_f * modfx_pow(ratio, u1);
            const float w0 = MODFX_PI * f0 / fs;
            const float w1 = MODFX_PI * f1 / fs;
            const float a0 = (1.0f - w0) / (1.0f + w0);
            const float a1 = (1.0f - w1) / (1.0f + w1);

            float x0 = l[i] + fbl * fb_g;
            float x1 = r[i] + fbr * fb_g;
            for (int st = 0; st < 4; st++) {
                const float y0 = t->ap[0][st] - a0 * x0;
                t->ap[0][st] = x0 + a0 * y0;
                x0 = y0;

                const float y1 = t->ap[1][st] - a1 * x1;
                t->ap[1][st] = x1 + a1 * y1;
                x1 = y1;
            }
            fbl = x0;
            fbr = x1;
            l[i] = 0.6f * l[i] + 0.6f * x0;
            r[i] = 0.6f * r[i] + 0.6f * x1;

            ph += inc;
            if (ph >= 1.0f)
                ph -= 1.0f;
        }
        t->fb[0] = fbl;
        t->fb[1] = fbr;
    } else if (d->mode == GTAIL_TREMOLO) {
        const float half_d = 0.48f * depth;
        const float base = 1.0f - half_d;
        for (int i = 0; i < n; i++) {
            float sn0, cs0, sn1, cs1;
            modfx_sincos(ph, &sn0, &cs0);
            modfx_sincos(ph + 0.33333334f, &sn1, &cs1); /* 120 deg L/R offset */
            l[i] *= base + half_d * sn0;
            r[i] *= base + half_d * sn1;

            ph += inc;
            if (ph >= 1.0f)
                ph -= 1.0f;
        }
    }

    if (mix < 0.9999f) {
        for (int i = 0; i < n; i++) {
            l[i] = dry_l[i] + mix * (l[i] - dry_l[i]);
            r[i] = dry_r[i] + mix * (r[i] - dry_r[i]);
        }
    }

    t->ph = ph;
}
