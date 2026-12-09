/*
 * Genesis Spring (RVB › Genesis Spring):
 * 12-line spring reverb tank (4x decimated) with dispersion, spring drive, and selectable tail modulation (default: Vibrato).
 */
#include "modfx/rvb.h"
#include "modfx/genesis_tail.h"

#define N       RVB_N
#define NL      12
#define TANKS   3
#define Q       (N / 4)
#define NST     4
#define AP_LEN  ((uint32_t)NST)
#define SAP_LEN 208u
#define PD_LEN  ((((uint32_t)22050u + 64u) + 15u) & ~15u)
#define LINE_LEN 1024u
#define BUF_FLOATS (PD_LEN + NL * LINE_LEN + 6u * SAP_LEN + NL * AP_LEN + GENESIS_TAIL_FLOATS)

enum {
    K_TIME, K_PREDELAY, K_MIX, K_LEVEL, K_HICUT, K_LOWCUT,
    K_TAIL_MOD, K_MOD_RATE, K_MOD_DEPTH, K_MOD_MIX, K_SPILL, NKNOBS
};

static const struct wvfx_param params[] = {
    { "Time", 0.2f, 30.0f, 0.1f, 2.2f, K_TIME, 0, 0, 0, 0, "%.1f s" },
    { "Predelay", 0.0f, 500.0f, 1.0f, 10.0f, K_PREDELAY, 0, 0, 0, 0, "%.0f ms" },
    { "Mix", 0.0f, 100.0f, 1.0f, 35.0f, K_MIX, 0, 0, 0, 0, "%.0f%%" },
    { "Level", -24.0f, 12.0f, 0.5f, 0.0f, K_LEVEL, 0, 0, 0, 0, "%.1f dB" },
    { "High Cut", 500.0f, 20000.0f, 50.0f, 3800.0f, K_HICUT, 0, 0, 0, 0, "%.0f Hz" },
    { "Low Cut", 20.0f, 1000.0f, 10.0f, 220.0f, K_LOWCUT, 0, 0, 0, 0, "%.0f Hz" },
    { "Tail Mod", 0.0f, 4.0f, 1.0f, 1.0f, K_TAIL_MOD, 0, 0, 0, GENESIS_TAIL_OPTS, 0 },
    { "Mod Rate", 0.1f, 10.0f, 0.1f, 2.8f, K_MOD_RATE, 0, 0, 0, 0, "%.1f Hz" },
    { "Mod Depth", 0.0f, 100.0f, 1.0f, 45.0f, K_MOD_DEPTH, 0, 0, 0, 0, "%.0f%%" },
    { "Mod Mix", 0.0f, 100.0f, 1.0f, 100.0f, K_MOD_MIX, 0, 0, 0, 0, "%.0f%%" },
    { "Trails", 0.0f, 1.0f, 1.0f, 1.0f, K_SPILL, 0, 0, 0, "Off\0On\0", 0 },
};

static const uint16_t sp_delay[NL] = {
    487, 563, 619, 691,
    521, 599, 661, 733,
    557, 641, 709, 787
};

struct design {
    int spill;
    uint32_t delay[NL], apd;
    struct rvb_fdes f;
    struct rvb_damp damp[NL];
    struct bq hicut;
    struct genesis_tail_des tail;
    float kd, kc, k10, kdrv, gout, gw, gd;
};

struct state {
    struct rline pd, line[NL], sap[6];
    float *aps;
    float knobs[NKNOBS];
    int designed, idle, quiet;
    struct design d;
    struct rvb_front fr;
    struct genesis_tail_state tail;
    float sd[NL][2];
    float dn[128 - 4 + N], up[31 + Q];
    float s_hc[2];
    float gw, gd, gt;
};

static void design(struct state *s, const float *k, float fs)
{
    struct design *d = &s->d;
    const float fe = 0.25f * fs;
    d->spill = k[K_SPILL] >= 0.5f;
    rvb_front_design(&d->f, k, K_PREDELAY, K_LOWCUT, K_HICUT, 5, 0.0f, 0.0f, 0.707f, 0.707f, 0.9989f, 0, fs);
    d->hicut = d->f.hicut;

    const float time = wvfx_clamp(k[K_TIME], 0.2f, 30.0f);
    for (int i = 0; i < NL; i++) {
        d->delay[i] = rvb_scaled(sp_delay[i]);
        rvb_damp_design(&d->damp[i], d->delay[i], time, 1.55f, 1.15f, 300.0f, fe, fs);
    }

    d->apd = (uint32_t)(120.0f * (fs / 48000.0f));
    d->k10 = 10.0f * 0.25f;
    d->kdrv = 1.0f / (1.5f * d->k10);
    d->kc = 0.30f;
    d->kd = 1.0f - d->kc;
    d->gout = 0.5f / modfx_pow((float)TANKS, 0.5f);

    const float mix = wvfx_clamp(k[K_MIX], 0.0f, 100.0f) * 0.01f;
    const float level = wvfx_db(wvfx_clamp(k[K_LEVEL], -24.0f, 12.0f));
    float gw, gd;
    modfx_mix(mix, &gw, &gd);
    d->gw = gw * level;
    d->gd = gd * level;

    genesis_tail_design(&d->tail, k[K_TAIL_MOD], k[K_MOD_RATE], k[K_MOD_DEPTH], k[K_MOD_MIX], fs);
}

static inline void allpass(struct rline *l, uint32_t d, float g, float *y)
{
    float del[Q], wbuf[Q];
    rl_read(l, d, del, Q);
    for (int i = 0; i < Q; i++) {
        const float v = y[i] + g * del[i];
        wbuf[i] = v;
        y[i] = del[i] - g * v;
    }
    rl_write(l, wbuf, Q);
}

static void step(struct state *s, float *x, int on, float fs)
{
    const struct design *d = &s->d;
    float xin[N], e[N], xd[Q], o[Q], ou[N], tmp[Q];
    for (int i = 0; i < Q; i++)
        o[i] = 0.0f;

    rvb_front(&s->fr, &s->pd, &d->f, x, on, xin, e);
    for (int i = 0; i < N; i++) {
        float u = d->k10 * xin[i] + 1.0f;
        if (u < 0.0f) u = 0.0f;
        if (u > 4.0f) u = 4.0f;
        const float u2 = u * u;
        xin[i] = ((u2 - (u * u2) * 0.166666672f) - 0.833333313f) * d->kdrv;
    }
    rvb_down(s->dn, 128, 4, rvb_dn4, xin, xd);

    float y[NL][Q];
    for (int k = 0; k < NL; k++)
        rl_read(&s->line[k], d->delay[k], y[k], Q);
    for (int k = 0; k < NL; k += 4) {
        float *a = s->aps + k * AP_LEN;
        rvb_disperse4x4(a, y[k], a + AP_LEN, y[k + 1], a + 2 * AP_LEN, y[k + 2], a + 3 * AP_LEN, y[k + 3],
                        NST, -0.5f);
    }
    for (int k = 0; k < NL; k++)
        rvb_damp_run(&d->damp[k], s->sd[k], y[k], Q);

    const float kc = d->kc, kd = d->kd;
    for (int sp = 0; sp < TANKS; sp++) {
        const int b = 4 * sp;
        float *ya = y[b], *yb = y[b + 1], *yc = y[b + 2], *yy = y[b + 3];
        for (int i = 0; i < Q; i++) {
            o[i] += yc[i];
            tmp[i] = ya[i] * kd + yy[i] * kc;
        }
        rl_write(&s->line[b + 2], tmp, Q);
        for (int i = 0; i < Q; i++)
            tmp[i] = yy[i] * kd + ya[i] * kc;
        rl_write(&s->line[b + 1], tmp, Q);
        rl_write(&s->line[b + 3], yc, Q);
        allpass(&s->sap[sp], d->apd, 0.35f, yb);
        for (int i = 0; i < Q; i++)
            tmp[i] = yb[i] + xd[i];
        rl_write(&s->line[b], tmp, Q);
    }

    for (int i = 0; i < Q; i++)
        o[i] *= d->gout;
    rvb_up(s->up, 4, rvb_up4, o, ou);
    bq_block(&d->hicut, s->s_hc, ou, N);

    float wl[N], wr[N];
    for (int i = 0; i < N; i++)
        wl[i] = wr[i] = ou[i] + e[i];

    genesis_tail_run(&s->tail, &d->tail, wl, wr, N, fs);

    for (int i = 0; i < N; i++) {
        x[2 * i] = wl[i];
        x[2 * i + 1] = wr[i];
    }
}

static int changed(struct state *s, const float *k)
{
    int c = !s->designed;
    for (int i = 0; i < NKNOBS; i++)
        if (k[i] != s->knobs[i]) {
            c = 1;
            s->knobs[i] = k[i];
        }
    s->designed = 1;
    return c;
}

static int init(void *state, void *buffer, const struct wvfx_env *env, const float *knobs)
{
    struct state *s = state;
    (void)env;
    for (unsigned i = 0; i < sizeof *s / sizeof(float); i++)
        ((float *)s)[i] = 0.0f;
    float *b = buffer;
    for (uint32_t i = 0; i < BUF_FLOATS; i++)
        b[i] = 0.0f;
    s->pd = (struct rline){ b, PD_LEN, 0 };
    b += PD_LEN;
    for (int i = 0; i < NL; i++, b += LINE_LEN)
        s->line[i] = (struct rline){ b, LINE_LEN, 0 };
    for (int i = 0; i < 6; i++, b += SAP_LEN)
        s->sap[i] = (struct rline){ b, SAP_LEN, 0 };
    s->aps = b;
    b += NL * AP_LEN;
    genesis_tail_init(&s->tail, b);
    s->idle = 1;
    s->gt = 1.0f;
    changed(s, knobs);
    design(s, knobs, MODFX_FS);
    return 0;
}

static void process(void *state, const struct wvfx_io *io)
{
    struct state *s = state;
    if (changed(s, io->knobs))
        design(s, io->knobs, MODFX_FS);
    const int n = io->frames, on = io->enabled != 0;
    const struct design *d = &s->d;
    const float gw = d->gw, gd = d->gd;

    if (!on && !d->spill) {
        if (!s->idle) {
            s->idle = 1;
            s->quiet = 0;
            s->fr = (struct rvb_front){ 0 };
            float *b = s->pd.buf;
            for (uint32_t i = 0; i < BUF_FLOATS; i++)
                b[i] = 0.0f;
            for (int i = 0; i < NL; i++)
                s->sd[i][0] = s->sd[i][1] = 0.0f;
            s->s_hc[0] = s->s_hc[1] = 0.0f;
            for (int i = 0; i < 2; i++) {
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

    float wet[2 * N];
    for (int off = 0; off < n; off += N) {
        float *x = io->io + 2 * off;
        for (int i = 0; i < 2 * N; i++)
            wet[i] = x[i];
        step(s, wet, on, MODFX_FS);
        const float tw = on ? gw : 0.0f, td = on ? gd : 0.0f, tt = on ? 0.0f : 1.0f;
        const float dw = (tw - s->gw) * (1.0f / N);
        const float dd = (td - s->gd) * (1.0f / N);
        const float dt = (tt - s->gt) * (1.0f / N);
        float cgw = s->gw, cgd = s->gd, cgt = s->gt;
        for (int i = 0; i < N; i++) {
            cgw += dw; cgd += dd; cgt += dt;
            const float gd_tot = cgd + cgt;
            x[2 * i] = gd_tot * x[2 * i] + cgw * wet[2 * i];
            x[2 * i + 1] = gd_tot * x[2 * i + 1] + cgw * wet[2 * i + 1];
        }
        s->gw = tw; s->gd = td; s->gt = tt;
    }

    if (!on) {
        float pk = 0.0f;
        for (int i = 0; i < 2 * N; i++) {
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

const struct wvfx_desc genesis_spring_block = {
    .magic = WVFX_MAGIC,
    .abi = WVFX_ABI,
    .id = WVFX_ID(WVFX_RVB, 0x8101),
    .menu = WVFX_RVB,
    .nparams = (uint8_t)(sizeof params / sizeof params[0]),
    .flags = 0,
    .name = "Genesis Spring",
    .category = "Genesis",
    .params = params,
    .state_size = sizeof(struct state),
    .buffer_size = BUF_FLOATS * sizeof(float),
    .init = init,
    .process = process,
    .poll = 0,
};
