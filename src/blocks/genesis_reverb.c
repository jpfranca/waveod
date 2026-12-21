/*
 * Genesis Reverb (RVB › Genesis Reverb): one effect, four reverbs (docs/genesis.md).
 *
 *   Spring     two springs of four lines at a quarter of the rate, dispersive, with a drive and a spring's tone
 *   Steel      a steel plate: 16 lines at half the rate, 32 all-passes of dispersion per line, bright and dense
 *   Cathedral  16 long lines, input diffusion, early reflections behind a 60 ms onset, a dark stone decay
 *   Luna       the same network, longer, its bloom and its modulated lines: an ambient cloud
 *
 * Common to the four: the front (input fade, predelay, Low Cut, High Cut), the Time / Damping / Diffusion / Width
 * knobs, the tail modulation (Vibrato, Chorus, Phaser, Tremolo), the mix law of the Reverb, Plate and Spring blocks,
 * Trails.
 *
 * Changing the Type: the tail fades out over one block, the lines are cleared a chunk per block (never a long stop
 * in the audio interrupt), the new layout takes the pool and the wet fades in. Switching off without Trails does
 * the same, so the lines are clean for the next time and nothing runs while bypassed.
 */
#include "modfx/genesis_fdn.h"
#include "modfx/genesis_spring.h"
#include "modfx/genesis_tail.h"

enum {
    K_TYPE, K_TIME, K_PREDELAY, K_MIX, K_LEVEL, K_HICUT, K_LOWCUT, K_DAMPING, K_DIFFUSION, K_WIDTH,
    K_TAIL_MOD, K_MOD_RATE, K_MOD_DEPTH, K_MOD_MIX, K_SPILL, NKNOBS
};

static const struct wvfx_param params[] = {
    { "Type", 0.0f, 3.0f, 1.0f, 0.0f, K_TYPE, 0, 0, 0, "Spring\0Steel\0Cathedral\0Luna\0", 0 },
    { "Time", 0.2f, 30.0f, 0.1f, 2.5f, K_TIME, 0, 0, 0, 0, "%.1f s" },
    { "Predelay", 0.0f, 500.0f, 1.0f, 10.0f, K_PREDELAY, 0, 0, 0, 0, "%.0f ms" },
    { "Mix", 0.0f, 100.0f, 1.0f, 30.0f, K_MIX, 0, 0, 0, 0, "%.0f%%" },
    { "Level", -24.0f, 12.0f, 0.5f, 0.0f, K_LEVEL, 0, 0, 0, 0, "%.1f dB" },
    { "High Cut", 500.0f, 20000.0f, 50.0f, 12000.0f, K_HICUT, 0, 0, 0, 0, "%.0f Hz" },
    { "Low Cut", 20.0f, 1000.0f, 10.0f, 60.0f, K_LOWCUT, 0, 0, 0, 0, "%.0f Hz" },
    { "Damping", 0.0f, 100.0f, 1.0f, 50.0f, K_DAMPING, 0, 0, 0, 0, "%.0f%%" },
    { "Diffusion", 0.0f, 100.0f, 1.0f, 50.0f, K_DIFFUSION, 0, 0, 0, 0, "%.0f%%" },
    { "Width", 0.0f, 200.0f, 1.0f, 100.0f, K_WIDTH, 0, 0, 0, 0, "%.0f%%" },
    { "Tail Mod", 0.0f, 4.0f, 1.0f, 0.0f, K_TAIL_MOD, 0, 0, 0, GTAIL_OPTS, 0 },
    { "Mod Rate", 0.1f, 10.0f, 0.1f, 1.0f, K_MOD_RATE, 0, 0, 0, 0, "%.1f Hz" },
    { "Mod Depth", 0.0f, 100.0f, 1.0f, 40.0f, K_MOD_DEPTH, 0, 0, 0, 0, "%.0f%%" },
    { "Mod Mix", 0.0f, 100.0f, 1.0f, 100.0f, K_MOD_MIX, 0, 0, 0, 0, "%.0f%%" },
    { "Trails", 0.0f, 1.0f, 1.0f, 1.0f, K_SPILL, 0, 0, 0, "Off\0On\0", 0 },
};

/* ---------------------------------------------------------------- the types */

enum { T_SPRING, T_STEEL, T_CATHEDRAL, T_LUNA, NTYPES };

/* Spring: the Spring block's Combo Spring geometry (two springs), docs/plate.md */
static const struct gs_cfg spring_cfg = {
    .delay = { 190, 190, 205, 205, 231, 231, 260, 260 },
    .nst = 64,
    .r13 = 0.85f, .p37 = 0.95f, .p38 = 400.0f,
    .ap = 0.91f, .apd = 0.48f,
    .kc = 0.025f,
    .drive = 0.08f,
    .post = { 0.0f, 1.95460069f, 0.0f, 0.0f, 1.95460069f, 0.0453993082f },
};

/* Steel: the Plate block's Steel Plate */
static const struct gf_cfg steel_cfg = {
    .delay = { 3319, 2053, 1753, 1667, 1297, 1109, 1031, 983, 977, 877, 839, 773, 757, 683, 673, 643 },
    .nst = 32, .mod_step = 2, .ap_g = 0.5f, .diff = 1.0f,
    .r13 = 0.17f, .p37 = 1.25f, .p38 = 750.0f,
    .tap = 0.5f, .lamp = 4.0f, .lrate = 0.22f,
};

/* the Reverb block's Cathedral and Cloud A, the lines and all-passes at half the rate */
static const struct gf_er cathedral_er = {
    .df = 2976,
    .dl = { 0, 369, 706, 1864, 2107, 3879, 4582, 4742 },
    .dr = { 79, 257, 670, 1894, 2011, 3879, 4620, 4698 },
    .gl = { 1.0f, -0.80670166f, 0.675231934f, 0.404296875f, -0.368530273f, 0.208190918f, 0.172546387f, -0.165649414f },
    .gr = { -1.06994629f, 0.96496582f, 0.7734375f, -0.450378418f, 0.430664063f, 0.234985352f, -0.192932129f, 0.18927002f },
    .gain = 0.031f,
    .apd = { 71, 73, 89, 101 }, .ap = 0.33f,
};

static const struct gf_er cloud_er = {
    .df = 4930,
    .dl = { 0, 562, 1291, 3117, 3479, 6038, 7184, 7430 },
    .dr = { 95, 410, 1229, 3140, 3344, 6039, 7234, 7372 },
    .gl = { 1.0f, -0.814941406f, 0.642456055f, 0.391601563f, -0.359619141f, 0.214599609f, 0.176757813f, -0.16998291f },
    .gr = { -1.17150879f, 1.0446167f, 0.796813965f, -0.474914551f, 0.452636719f, 0.262207031f, -0.214355469f, 0.209716797f },
    .gain = 0.05f,
    .apd = { 89, 97, 113, 127 }, .ap = 0.89f,
};

static const struct gf_cfg cathedral_cfg = {
    .delay = { 5557, 3433, 2917, 2777, 2161, 2113, 2003, 1801, 1721, 1693, 1637, 1511, 1459, 1327, 1297, 1201 },
    .apd = { 293, 487, 773, 1259 }, .ap_mix = 0.74f, .er = &cathedral_er,
    .nst = 0, .mod_step = 0, .ap_g = 0.5f, .diff = 1.0f,
    .r13 = 0.42f, .p37 = 2.2f, .p38 = 230.0f,
    .tap = 0.36f, .lamp = 0.0f, .lrate = 0.2f,
};

static const struct gf_cfg luna_cfg = {
    .delay = { 8867, 5501, 4663, 4441, 3457, 3389, 3167, 2887, 2749, 2693, 2633, 2417, 2333, 2129, 2081, 1931 },
    .apd = { 487, 773, 1259, 2039 }, .ap_mix = 0.6f, .er = &cloud_er,
    .nst = 0, .mod_step = 2, .ap_g = 0.5f, .diff = 1.0f,
    .r13 = 0.8f, .p37 = 0.35f, .p38 = 146.0f,
    .tap = 0.42f, .lamp = 22.0f, .lrate = 0.19f,
};

struct gtype {
    const struct gf_cfg *fdn;       /* 0 = the spring engine */
    float tcal;                     /* Time -> the decay at 1 kHz */
    float trim;                     /* the wet's level, dB, so the four sit together at Mix 100 */
    float width;                    /* Width 100 % */
};

static const struct gtype types[NTYPES] = {
    [T_SPRING] = { 0, 1.04f, -3.7f, 1.0f },
    [T_STEEL] = { &steel_cfg, 1.1f, -3.5f, 0.9f },
    [T_CATHEDRAL] = { &cathedral_cfg, 1.04f, -1.7f, 1.0f },
    [T_LUNA] = { &luna_cfg, 0.98f, 3.7f, 0.85f },
};

/* ---------------------------------------------------------------- state */

#define PD_LEN       GF_LEN16(22050u + 11400u + 64u)
#define POOL_FLOATS  64000u                             /* the engines' lines: Luna needs 63840, the rest less (tests) */
#define CLEAR_FLOATS (PD_LEN + POOL_FLOATS)
#define BUF_FLOATS   (GTAIL_FLOATS + CLEAR_FLOATS)
#define CLEAR_CHUNK  4096u

enum { P_RUN, P_FADE, P_CLEAR };

struct design {
    int spill;
    struct rvb_fdes f;
    struct gtail_des tail;
    float gw, gd;
};

struct state {
    float knobs[NKNOBS];
    int designed, idle, quiet, clean;
    int type, want, phase;
    uint32_t clr;
    float gw, gd, gt;
    struct design d;
    struct rline pd;
    struct rvb_front fr;
    struct gtail_state tail;
    float *pool;
    union { struct gf f; struct gs s; } e;
};

static int type_of(const float *k)
{
    return modfx_option(k[K_TYPE], NTYPES);
}

/* the pool is cleared for the type's layout: the engine's state and lines */
static int attach(struct state *s, int type)
{
    for (unsigned i = 0; i < sizeof s->e / sizeof(float); i++)
        ((float *)&s->e)[i] = 0.0f;
    s->type = type;
    s->fr = (struct rvb_front){ 0 };
    s->pd.w = 0;
    const struct gtype *t = &types[type];
    uint32_t n;
    if (t->fdn)
        n = gf_layout(&s->e.f, t->fdn, s->pool, POOL_FLOATS);
    else
        n = gs_layout(&s->e.s, &spring_cfg, s->pool, POOL_FLOATS);
    return n ? 0 : WVFX_ERR_NO_MEMORY;
}

static void design(struct state *s, const float *k, float fs)
{
    struct design *d = &s->d;
    const struct gtype *t = &types[s->type];
    d->spill = k[K_SPILL] >= 0.5f;
    rvb_front_design(&d->f, k, K_PREDELAY, K_LOWCUT, K_HICUT, 7, 0.0f, 0.0f, 0.707003772f, 0.707003772f, 0.998911619f,
                     t->fdn != 0, fs);
    const float time = wvfx_clamp(k[K_TIME], 0.2f, 30.0f) * t->tcal;
    const float damp = wvfx_clamp(k[K_DAMPING], 0.0f, 100.0f), diff = wvfx_clamp(k[K_DIFFUSION], 0.0f, 100.0f);
    const float r13_mul = modfx_exp2(-2.0f * (damp - 50.0f) * 0.02f);
    const float diff_mul = 0.2f + 0.8f * diff * 0.02f;
    const float width = t->width * wvfx_clamp(k[K_WIDTH], 0.0f, 200.0f) * 0.01f;
    if (t->fdn) {
        const struct gf_knobs kn = { time, r13_mul, diff_mul, width };
        gf_design(&s->e.f, t->fdn, &kn, fs);
    } else {
        const struct gs_knobs kn = { time, r13_mul, diff_mul, width };
        gs_design(&s->e.s, &spring_cfg, &kn, &d->f, fs);
    }
    const float mix = wvfx_clamp(k[K_MIX], 0.0f, 100.0f) * 0.01f;
    const float level = wvfx_db(wvfx_clamp(k[K_LEVEL], -24.0f, 12.0f));
    d->gw = (mix >= 0.5f ? 1.0f : modfx_wet_curve(2.0f * mix)) * level * wvfx_db(t->trim);
    d->gd = (mix <= 0.5f ? 1.0f : 2.0f - 2.0f * mix) * level;
    gtail_design(&d->tail, k, K_TAIL_MOD, K_MOD_RATE, K_MOD_DEPTH, K_MOD_MIX, fs);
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
    gtail_init(&s->tail, b);
    b += GTAIL_FLOATS;
    s->pd = (struct rline){ b, PD_LEN, 0 };
    s->pool = b + PD_LEN;
    changed(s, knobs);
    s->want = type_of(knobs);
    const int err = attach(s, s->want);
    if (err)
        return err;
    design(s, knobs, MODFX_FS);
    s->idle = s->clean = 1;
    s->gt = 1.0f;
    return 0;
}

/* ---------------------------------------------------------------- the block */

static void step(struct state *s, const float *x, int on, float *wl, float *wr)
{
    const struct gtype *t = &types[s->type];
    if (t->fdn)
        gf_step(&s->e.f, t->fdn, &s->pd, &s->fr, &s->d.f, x, on, wl, wr);
    else
        gs_step(&s->e.s, &spring_cfg, &s->pd, &s->fr, &s->d.f, x, on, wl, wr);
    gtail_run(&s->tail, &s->d.tail, wl, wr, GF_N, MODFX_FS);
}

static void process(void *state, const struct wvfx_io *io)
{
    struct state *s = state;
    const int n = io->frames, on = io->enabled != 0;
    if (changed(s, io->knobs)) {
        if (type_of(io->knobs) != s->type) {
            s->want = type_of(io->knobs);
            if (s->phase == P_RUN)
                s->phase = P_FADE;
        } else {
            s->want = s->type;
        }
        if (s->phase == P_RUN)
            design(s, io->knobs, MODFX_FS);
        else {                                  /* the engine is out: only what does not belong to it */
            const float *k = io->knobs;
            s->d.spill = k[K_SPILL] >= 0.5f;
            const float mix = wvfx_clamp(k[K_MIX], 0.0f, 100.0f) * 0.01f;
            const float level = wvfx_db(wvfx_clamp(k[K_LEVEL], -24.0f, 12.0f));
            s->d.gd = (mix <= 0.5f ? 1.0f : 2.0f - 2.0f * mix) * level;
            gtail_design(&s->d.tail, k, K_TAIL_MOD, K_MOD_RATE, K_MOD_DEPTH, K_MOD_MIX, MODFX_FS);
        }
    }
    if (on)
        s->clean = 0;
    if (s->phase == P_RUN && !on && !s->d.spill && !s->clean) {     /* switched off without Trails: out, then clean */
        s->phase = P_FADE;
        s->want = s->type;
    }
    if (s->phase == P_RUN && !on && s->idle && s->gd == 0.0f && s->gt == 1.0f)
        return;                                 /* nothing rings and the signal is the input itself */

    /* on: the mix; bypassed with Trails: the tail rings over the input; else the input alone */
    const int open = s->phase == P_RUN;
    const float tw = open && (on || s->d.spill) ? s->d.gw : 0.0f, td = on ? s->d.gd : 0.0f, tt = on ? 0.0f : 1.0f;

    float wet[2 * WVFX_MAX_FRAMES], *x = io->io;
    for (int i = 0; i < 2 * n; i++)
        wet[i] = 0.0f;
    float peak = 0.0f;
    if (s->phase != P_CLEAR && !(s->idle && !on)) {
        for (int i = 0; i < 2 * n; i++)
            wet[i] = x[i];
        for (int c0 = 0; c0 + GF_N <= n; c0 += GF_N) {
            float wl[GF_N], wr[GF_N];
            step(s, &wet[2 * c0], on && open, wl, wr);
            for (int i = 0; i < GF_N; i++) {
                wet[2 * (c0 + i)] = wl[i];
                wet[2 * (c0 + i) + 1] = wr[i];
            }
        }
        for (int i = 0; i < 2 * n; i++)
            peak = __builtin_fmaxf(peak, __builtin_fabsf(wet[i]));
    }

    if (s->phase == P_RUN) {
        if (on || peak > 1e-7f || s->fr.in_g > 1e-6f) {
            s->quiet = 0;
            s->idle = 0;
        } else if (++s->quiet > 70) {
            s->idle = 1;
        }
    } else if (s->phase == P_FADE) {
        s->phase = P_CLEAR;
        s->clr = 0;
    } else {                                    /* P_CLEAR: a chunk a block */
        float *p = s->pd.buf;
        uint32_t end = s->clr + CLEAR_CHUNK;
        if (end > CLEAR_FLOATS)
            end = CLEAR_FLOATS;
        for (uint32_t i = s->clr; i < end; i++)
            p[i] = 0.0f;
        s->clr = end;
        if (end >= CLEAR_FLOATS) {
            if (attach(s, s->want) == 0) {
                design(s, s->knobs, MODFX_FS);
                s->phase = P_RUN;
                s->clean = 1;
                s->idle = !on;
                s->quiet = 0;
            } else {
                s->phase = P_CLEAR;             /* cannot happen with the tables checked in tests: stay muted */
                s->clr = 0;
            }
        }
    }

    const float dw = wvfx_ramp_step(s->gw, tw, n), dd = wvfx_ramp_step(s->gd, td, n), dt = wvfx_ramp_step(s->gt, tt, n);
    float gw = s->gw, gd = s->gd, gt = s->gt;
    for (int i = 0; i < n; i++) {
        gw += dw;
        gd += dd;
        gt += dt;
        x[2 * i] = gw * wet[2 * i] + (gd + gt) * x[2 * i];
        x[2 * i + 1] = gw * wet[2 * i + 1] + (gd + gt) * x[2 * i + 1];
    }
    s->gw = tw;
    s->gd = td;
    s->gt = tt;
}

const struct wvfx_desc genesis_reverb_block = {
    .magic = WVFX_MAGIC,
    .abi = WVFX_ABI,
    .id = WVFX_ID(WVFX_RVB, 0x8101),
    .menu = WVFX_RVB,
    .nparams = (uint8_t)(sizeof params / sizeof params[0]),
    .flags = 0,
    .name = "Genesis Reverb",
    .category = "Genesis",
    .params = params,
    .state_size = sizeof(struct state),
    .buffer_size = BUF_FLOATS * sizeof(float),
    .init = init,
    .process = process,
    .poll = 0,
};
