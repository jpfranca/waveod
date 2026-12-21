/*
 * The Genesis Reverb (docs/genesis.md) on the PC: what the firmware relies on. The sound against the Reverb, Plate
 * and Spring blocks is measured outside the tests (docs/genesis.md); the ARM build against these by tools/check_modfx.py.
 *
 *   - the descriptor: RVB, 15 parameters, defaults in range, knobs not shared, every type's lines fit the buffer;
 *   - every type: a click decays, finite, the tail -60 dB within 0.3..3 x Time (Time 1 s);
 *   - Time is the decay at 1 kHz: Time 2 s gives 1.6 .. 2.5 s there (a band-passed tail), on every type;
 *   - Damping: 100 % leaves less high frequency in the tail than 0 %;
 *   - Predelay: 100 ms moves the first wet frame by 100 ms;
 *   - Width 0: both sides the same; Width 100: not;
 *   - Mix 0: the input; bypassed from the start: the input bit for bit;
 *   - Trails: off with them the tail rings out, then the input bit for bit; without them, the input after the fade;
 *   - a change of Type: no tail of the old type left over, the new type rings, all finite;
 *   - Tail Mod with Mod Mix 0 is the plain tail bit for bit; every mode, mode changes under a tail: finite, bounded;
 *   - every knob moved at random (Type included), on / off: finite, bounded.
 */
#include "test.h"
#include "sdk/wvfx.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

extern const struct wvfx_desc genesis_reverb_block;

#define FRAMES 64
#define FS     44100.0f
#define NTYPES 4

struct inst {
    const struct wvfx_desc *d;
    void *state, *buffer;
    float knobs[WVFX_KNOBS];
    int err;
};

static int knob_of(const struct wvfx_desc *d, const char *name)
{
    for (int i = 0; i < d->nparams; i++)
        if (!strcmp(d->params[i].name, name))
            return d->params[i].knob;
    return -1;
}

static void start(struct inst *x)
{
    const struct wvfx_desc *d = &genesis_reverb_block;
    x->d = d;
    x->state = calloc(1, d->state_size);
    x->buffer = calloc(1, d->buffer_size);
    memset(x->knobs, 0, sizeof x->knobs);
    for (int i = 0; i < d->nparams; i++)
        x->knobs[d->params[i].knob] = d->params[i].def;
}

static void set(struct inst *x, const char *name, float v)
{
    const int k = knob_of(x->d, name);
    if (k >= 0)
        x->knobs[k] = v;
}

static void begin(struct inst *x)
{
    struct wvfx_env env = { WVFX_ABI, FS, FRAMES, 0, 0, 0, 0 };
    x->err = x->d->init(x->state, x->buffer, &env, x->knobs);
}

static void stop(struct inst *x)
{
    free(x->state);
    free(x->buffer);
}

static void run(struct inst *x, float *io, int enabled)
{
    float in[2 * FRAMES], ret[2 * FRAMES] = { 0 }, send[2 * FRAMES];
    memcpy(in, io, sizeof in);
    struct wvfx_io w = { io, in, send, ret, x->knobs, 500, FRAMES, (uint8_t)enabled, 0 };
    x->d->process(x->state, &w);
}

static void open_cuts(struct inst *x)
{
    set(x, "High Cut", 20000.0f);
    set(x, "Low Cut", 20.0f);
    set(x, "Predelay", 0.0f);
}

static void test_descriptor(void)
{
    const struct wvfx_desc *d = &genesis_reverb_block;
    CHECK(d->magic == WVFX_MAGIC && d->abi == WVFX_ABI && d->menu == WVFX_RVB && WVFX_IS_ID(d->id) &&
          ((d->id >> 16) & 0xff) == WVFX_RVB && !d->poll, "%s: descriptor (%#x), no poll", d->name, (unsigned)d->id);
    unsigned used = 0;
    int ok = 1;
    for (int i = 0; i < d->nparams; i++) {
        const struct wvfx_param *p = &d->params[i];
        ok &= p->def >= p->min && p->def <= p->max && p->knob < WVFX_KNOBS && !(used & (1u << p->knob));
        used |= 1u << p->knob;
    }
    CHECK(ok && d->nparams == 15, "%s: %d parameters, defaults in range, knobs not shared", d->name, d->nparams);
    CHECK(d->state_size < 4096 && d->buffer_size < 1024u * 1024u, "%s: state %u bytes, lines %u bytes", d->name,
          (unsigned)d->state_size, (unsigned)d->buffer_size);
    int fit = 1;
    for (int t = 0; t < NTYPES; t++) {
        struct inst x;
        start(&x);
        set(&x, "Type", (float)t);
        begin(&x);
        fit &= x.err == 0;
        stop(&x);
    }
    CHECK(fit, "%s: the four types' lines fit the buffer", d->name);
}

/* a click, Mix 100 %: the energy per block, and the tail -60 dB from the peak, in s */
enum { NB = 4 * 689 };
static float e_blk[NB];

static float click_t60(int type, float time, float damping, int *finite_out)
{
    struct inst x;
    start(&x);
    set(&x, "Type", (float)type);
    set(&x, "Time", time);
    set(&x, "Mix", 100.0f);
    set(&x, "Damping", damping);
    open_cuts(&x);
    begin(&x);
    int finite = 1;
    for (int b = 0; b < NB; b++) {
        float io[2 * FRAMES];
        for (int f = 0; f < FRAMES; f++)
            io[2 * f] = io[2 * f + 1] = (b == 20 && f == 0) ? 0.5f : 0.0f;
        run(&x, io, 1);
        double s = 0;
        for (int i = 0; i < 2 * FRAMES; i++) {
            finite &= isfinite(io[i]);
            s += (double)io[i] * io[i];
        }
        e_blk[b] = (float)s;
    }
    stop(&x);
    int pk = 0;
    for (int b = 0; b < NB; b++)
        pk = e_blk[b] > e_blk[pk] ? b : pk;
    int end = pk;
    for (int b = pk; b < NB; b++)
        if (e_blk[b] > e_blk[pk] * 1e-6f)
            end = b;
    if (finite_out)
        *finite_out = finite;
    return (float)(end - 20) * FRAMES / FS;
}

static void test_decay(void)
{
    int bad = 0, bad_t = -1;
    float lo = 1e9f, hi = -1e9f;
    for (int t = 0; t < NTYPES; t++) {
        int finite;
        const float t60 = click_t60(t, 1.0f, 50.0f, &finite);
        lo = t60 < lo ? t60 : lo;
        hi = t60 > hi ? t60 : hi;
        if (!finite || !(t60 > 0.3f && t60 < 3.0f)) {
            bad++;
            bad_t = t;
        }
    }
    CHECK(!bad, "Genesis: the %d types, Time 1 s: the tail -60 dB after %.2f .. %.2f s (%d off, last type %d)", NTYPES, lo, hi,
          bad, bad_t);
}

/* the decay at 1 kHz: the click through a band-pass (2 x RBJ, Q 1.4), the Schroeder integral, -5 to -25 dB x 3 */
static float rt_1k(int type, float time)
{
    enum { N = 7 * 44100 };
    static float ir[N];
    struct inst x;
    start(&x);
    set(&x, "Type", (float)type);
    set(&x, "Time", time);
    set(&x, "Mix", 100.0f);
    open_cuts(&x);
    begin(&x);
    for (int b = -8; b < N / FRAMES; b++) {
        float io[2 * FRAMES];
        for (int f = 0; f < FRAMES; f++)
            io[2 * f] = io[2 * f + 1] = (b == 0 && f == 0) ? 1.0f : 0.0f;
        run(&x, io, 1);
        if (b >= 0)
            for (int f = 0; f < FRAMES; f++)
                ir[b * FRAMES + f] = io[2 * f];
    }
    stop(&x);
    const double w = 2.0 * 3.14159265358979 * 1000.0 / FS, al = sin(w) / (2.0 * 1.414), n = 1.0 / (1.0 + al);
    const double b0 = al * n, b2 = -al * n, a1 = -2.0 * cos(w) * n, a2 = (1.0 - al) * n;
    static double en[N];
    double s1 = 0, s2 = 0, t1 = 0, t2 = 0;
    for (int i = 0; i < N; i++) {
        double y = b0 * ir[i] + s1;
        s1 = -a1 * y + s2;
        s2 = b2 * ir[i] - a2 * y;
        double z = b0 * y + t1;
        t1 = -a1 * z + t2;
        t2 = b2 * y - a2 * z;
        en[i] = z * z;
    }
    double acc = 0;
    for (int i = N - 1; i >= 0; i--) {
        acc += en[i];
        en[i] = acc;
    }
    int i5 = -1, i25 = -1;
    for (int i = 0; i < N; i++) {
        const double db = 10.0 * log10(en[i] / en[0] + 1e-30);
        if (i5 < 0 && db < -5.0)
            i5 = i;
        if (i25 < 0 && db < -25.0)
            i25 = i;
    }
    return i5 < 0 || i25 < 0 ? -1.0f : 3.0f * (float)(i25 - i5) / FS;
}

static void test_time(void)
{
    float lo = 1e9f, hi = -1e9f;
    for (int t = 0; t < NTYPES; t++) {
        const float r = rt_1k(t, 2.0f);
        lo = r < lo ? r : lo;
        hi = r > hi ? r : hi;
    }
    CHECK(lo > 1.6f && hi < 2.5f, "Genesis: Time 2 s: the decay at 1 kHz is %.2f .. %.2f s on the four types", lo, hi);
}

/* the energy of the tail from 0.6 s on, high-passed by a first difference: how much high frequency is left */
static double hf_tail(int type, float damping)
{
    struct inst x;
    start(&x);
    set(&x, "Type", (float)type);
    set(&x, "Time", 2.0f);
    set(&x, "Mix", 100.0f);
    set(&x, "Damping", damping);
    open_cuts(&x);
    begin(&x);
    double hf = 0, all = 0, prev = 0;
    for (int b = 0; b < 3 * 689; b++) {
        float io[2 * FRAMES];
        for (int f = 0; f < FRAMES; f++)
            io[2 * f] = io[2 * f + 1] = (b == 20 && f == 0) ? 0.5f : 0.0f;
        run(&x, io, 1);
        if (b > 400)
            for (int f = 0; f < FRAMES; f++) {
                const double v = io[2 * f], dv = v - prev;
                prev = v;
                hf += dv * dv;
                all += v * v;
            }
    }
    stop(&x);
    return hf / (all + 1e-30);
}

static void test_damping(void)
{
    int ok = 1;
    double r0 = 0, r1 = 0;
    for (int t = 0; t < NTYPES; t++) {
        r0 = hf_tail(t, 0.0f);
        r1 = hf_tail(t, 100.0f);
        ok &= r1 < r0;
    }
    CHECK(ok, "Genesis: Damping 100 %% leaves less high frequency in the tail than 0 %% on every type (last %.3f / %.3f)", r1, r0);
}

static int first_wet(int type, float predelay_ms)
{
    struct inst x;
    start(&x);
    set(&x, "Type", (float)type);
    set(&x, "Mix", 100.0f);
    set(&x, "Time", 1.0f);
    open_cuts(&x);
    set(&x, "Predelay", predelay_ms);
    begin(&x);
    int first = -1;
    for (int b = 0; b < 400 && first < 0; b++) {
        float io[2 * FRAMES];
        for (int f = 0; f < FRAMES; f++)
            io[2 * f] = io[2 * f + 1] = (b == 10 && f == 0) ? 0.5f : 0.0f;
        run(&x, io, 1);
        for (int f = 0; f < FRAMES; f++)
            if (b >= 10 && fabsf(io[2 * f]) > 1e-6f && !(b == 10 && f == 0)) {
                first = (b - 10) * FRAMES + f;
                break;
            }
    }
    stop(&x);
    return first;
}

static void test_predelay(void)
{
    int ok = 1, worst = 0;
    for (int t = 0; t < NTYPES; t++) {
        const int a = first_wet(t, 0.0f), b = first_wet(t, 100.0f);
        const int d = b - a - 4410;
        ok &= a >= 0 && b >= 0 && d > -300 && d < 300;
        worst = abs(d) > abs(worst) ? d : worst;
    }
    CHECK(ok, "Genesis: Predelay 100 ms moves the first wet frame by 100 ms on every type (worst %d frames off)", worst);
}

static void test_width(void)
{
    int ok = 1;
    for (int t = 0; t < NTYPES; t++) {
        float diff0 = 0, diff1 = 0;
        for (int w = 0; w < 2; w++) {
            struct inst x;
            start(&x);
            set(&x, "Type", (float)t);
            set(&x, "Mix", 100.0f);
            set(&x, "Width", w ? 100.0f : 0.0f);
            open_cuts(&x);
            begin(&x);
            for (int b = 0; b < 600; b++) {
                float io[2 * FRAMES];
                for (int f = 0; f < FRAMES; f++)
                    io[2 * f] = io[2 * f + 1] = (b == 10 && f == 0) ? 0.5f : 0.0f;
                run(&x, io, 1);
                for (int f = 0; f < FRAMES; f++)
                    (w ? &diff1 : &diff0)[0] += fabsf(io[2 * f] - io[2 * f + 1]);
            }
            stop(&x);
        }
        ok &= diff0 < 1e-5f && diff1 > 1e-3f;
    }
    CHECK(ok, "Genesis: Width 0 gives both sides the same, Width 100 %% does not, on every type");
}

static void test_bypass(void)
{
    float io[2 * FRAMES], in[2 * FRAMES];
    struct inst x;
    start(&x);
    begin(&x);
    int same = 1;
    for (int b = 0; b < 50; b++) {
        for (int i = 0; i < 2 * FRAMES; i++)
            io[i] = in[i] = 0.3f * sinf(0.03f * (float)(b * 2 * FRAMES + i));
        run(&x, io, 0);
        same &= !memcmp(io, in, sizeof io);
    }
    stop(&x);
    CHECK(same, "Genesis: bypassed from the start: the input bit for bit");

    for (int t = 0; t < NTYPES; t++) {
        for (int trails = 0; trails < 2; trails++) {
            start(&x);
            set(&x, "Type", (float)t);
            set(&x, "Trails", (float)trails);
            set(&x, "Time", 1.0f);
            begin(&x);
            for (int b = 0; b < 300; b++) {
                for (int i = 0; i < 2 * FRAMES; i++)
                    io[i] = b < 100 ? 0.3f * sinf(0.03f * (float)(b * 2 * FRAMES + i)) : 0.0f;
                run(&x, io, 1);
            }
            int rings = 0, later = 1, soon = 1;
            for (int b = 0; b < 6000; b++) {
                for (int i = 0; i < 2 * FRAMES; i++)
                    io[i] = in[i] = 0.1f * sinf(0.02f * (float)(b * 2 * FRAMES + i));
                run(&x, io, 0);
                const int diff = memcmp(io, in, sizeof io) != 0;
                if (b > 0 && b < 100) {
                    rings |= diff;
                    soon &= !diff;
                }
                if (b >= 5000)
                    later &= !diff;
            }
            stop(&x);
            if (trails)
                CHECK(rings && later, "Genesis type %d: switched off with Trails: the tail rings out, then the input bit for bit", t);
            else
                CHECK(soon && later, "Genesis type %d: switched off without Trails: the input bit for bit after the fade", t);
        }
    }

    /* Mix 0: the input */
    start(&x);
    set(&x, "Mix", 0.0f);
    begin(&x);
    same = 1;
    for (int b = 0; b < 100; b++) {
        for (int i = 0; i < 2 * FRAMES; i++)
            io[i] = in[i] = 0.3f * sinf(0.03f * (float)(b * 2 * FRAMES + i));
        run(&x, io, 1);
        if (b > 4)
            for (int i = 0; i < 2 * FRAMES; i++)
                same &= fabsf(io[i] - in[i]) < 1e-5f;
    }
    stop(&x);
    CHECK(same, "Genesis: Mix 0 %%: the input");
}

static void test_type_change(void)
{
    int ok = 1, leftovers = 0, rings = 1;
    for (int from = 0; from < NTYPES; from++)
        for (int to = 0; to < NTYPES; to++) {
            if (from == to)
                continue;
            struct inst x;
            start(&x);
            set(&x, "Type", (float)from);
            set(&x, "Time", 3.0f);
            set(&x, "Mix", 100.0f);
            begin(&x);
            float io[2 * FRAMES];
            for (int b = 0; b < 400; b++) {                      /* noise, so the tail is loud */
                for (int i = 0; i < 2 * FRAMES; i++)
                    io[i] = 0.3f * sinf(0.037f * (float)(b * 2 * FRAMES + i) * (1.0f + 0.001f * (float)(i & 15)));
                run(&x, io, 1);
            }
            set(&x, "Type", (float)to);
            float quiet_peak = 0.0f, later_peak = 0.0f;
            for (int b = 0; b < 1200; b++) {                     /* silence: the old tail must not come back */
                for (int i = 0; i < 2 * FRAMES; i++)
                    io[i] = 0.0f;
                run(&x, io, 1);
                for (int i = 0; i < 2 * FRAMES; i++) {
                    ok &= isfinite(io[i]);
                    if (b > 150)
                        quiet_peak = fmaxf(quiet_peak, fabsf(io[i]));
                }
            }
            for (int b = 0; b < 300; b++) {                      /* the new type rings */
                for (int i = 0; i < 2 * FRAMES; i++)
                    io[i] = (b == 5 && i == 0) ? 0.5f : 0.0f;
                run(&x, io, 1);
                for (int i = 0; i < 2 * FRAMES; i++)
                    later_peak = fmaxf(later_peak, fabsf(io[i]));
            }
            stop(&x);
            leftovers += quiet_peak > 1e-6f;
            rings &= later_peak > 1e-5f;
        }
    CHECK(ok && !leftovers, "Genesis: a change of Type leaves nothing of the old tail (%d of 12 changes did), all finite", leftovers);
    CHECK(rings, "Genesis: after a change of Type the new type rings");
}

static void test_tail_mod(void)
{
    /* Mod Mix 0 = Off */
    int same = 1;
    for (int mode = 1; mode < 5; mode++) {
        struct inst a, b;
        start(&a);
        start(&b);
        set(&a, "Type", 2.0f);
        set(&b, "Type", 2.0f);
        set(&b, "Tail Mod", (float)mode);
        set(&b, "Mod Mix", 0.0f);
        begin(&a);
        begin(&b);
        for (int blk = 0; blk < 400; blk++) {
            float x[2 * FRAMES], y[2 * FRAMES];
            for (int i = 0; i < 2 * FRAMES; i++)
                x[i] = y[i] = blk < 100 ? 0.3f * sinf(0.03f * (float)(blk * 2 * FRAMES + i)) : 0.0f;
            run(&a, x, 1);
            run(&b, y, 1);
            same &= !memcmp(x, y, sizeof x);
        }
        stop(&a);
        stop(&b);
    }
    CHECK(same, "Genesis: Tail Mod with Mod Mix 0 %%: the tail bit for bit as with Off");

    /* every mode, and a change of mode every 0.1 s under a tail, at the extreme settings */
    int ok = 1;
    for (int t = 0; t < NTYPES; t++) {
        struct inst x;
        start(&x);
        set(&x, "Type", (float)t);
        set(&x, "Mod Depth", 100.0f);
        set(&x, "Mod Rate", 10.0f);
        set(&x, "Mix", 100.0f);
        begin(&x);
        float prev = 0.0f, maxstep = 0.0f;
        for (int b = 0; b < 2000; b++) {
            set(&x, "Tail Mod", (float)((b / 70) % 5));
            float io[2 * FRAMES];
            for (int i = 0; i < 2 * FRAMES; i++)
                io[i] = b < 600 ? 0.3f * sinf(0.013f * (float)(b * 2 * FRAMES + i)) : 0.0f;
            run(&x, io, 1);
            for (int i = 0; i < 2 * FRAMES; i += 2) {
                ok &= isfinite(io[i]) && fabsf(io[i]) < 8.0f;
                if (b > 100)
                    maxstep = fmaxf(maxstep, fabsf(io[i] - prev));
                prev = io[i];
            }
        }
        stop(&x);
        ok &= maxstep < 1.0f;
    }
    CHECK(ok, "Genesis: every Tail Mod mode and a mode change every 70 blocks under a tail: finite, bounded, no jump");
}

static void test_knobs(void)
{
    const struct wvfx_desc *d = &genesis_reverb_block;
    float io[2 * FRAMES];
    struct inst x;
    start(&x);
    begin(&x);
    int ok = 1;
    uint32_t seed = 4242u;
    for (int b = 0; b < 6000; b++) {
        for (int i = 0; i < d->nparams; i++) {
            seed = seed * 1664525u + 1013904223u;
            if ((seed >> 28) != (unsigned)(i & 15))
                continue;
            const struct wvfx_param *p = &d->params[i];
            x.knobs[p->knob] = p->min + (p->max - p->min) * (float)(seed >> 8 & 0xffff) / 65535.0f;
        }
        for (int i = 0; i < 2 * FRAMES; i++)
            io[i] = 0.3f * sinf(0.013f * (float)(b * 2 * FRAMES + i));
        run(&x, io, (b / 200) & 1 ? 0 : 1);
        for (int i = 0; i < 2 * FRAMES; i++)
            ok &= isfinite(io[i]) && fabsf(io[i]) < 64.0f;
    }
    stop(&x);
    CHECK(ok, "Genesis: knobs moved at random every block (Type too), on / off: finite, bounded");
}

void test_genesis(void)
{
    test_descriptor();
    test_decay();
    test_time();
    test_damping();
    test_predelay();
    test_width();
    test_bypass();
    test_type_change();
    test_tail_mod();
    test_knobs();
}
