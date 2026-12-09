/*
 * Genesis Luna (RVB › Genesis Luna):
 * Ambient cloud reverb with 4-stage input diffusion bloom and selectable tail modulation (default: Phaser).
 */
#include "modfx/genesis_fdn.h"

static const struct wvfx_param params[] = {
    { "Time", 0.2f, 30.0f, 0.1f, 6.0f, GK_TIME, 0, 0, 0, 0, "%.1f s" },
    { "Predelay", 0.0f, 500.0f, 1.0f, 30.0f, GK_PREDELAY, 0, 0, 0, 0, "%.0f ms" },
    { "Mix", 0.0f, 100.0f, 1.0f, 45.0f, GK_MIX, 0, 0, 0, 0, "%.0f%%" },
    { "Level", -24.0f, 12.0f, 0.5f, 0.0f, GK_LEVEL, 0, 0, 0, 0, "%.1f dB" },
    { "High Cut", 500.0f, 20000.0f, 50.0f, 7500.0f, GK_HICUT, 0, 0, 0, 0, "%.0f Hz" },
    { "Low Cut", 20.0f, 1000.0f, 10.0f, 130.0f, GK_LOWCUT, 0, 0, 0, 0, "%.0f Hz" },
    { "Tail Mod", 0.0f, 4.0f, 1.0f, 3.0f, GK_TAIL_MOD, 0, 0, 0, GENESIS_TAIL_OPTS, 0 },
    { "Mod Rate", 0.1f, 10.0f, 0.1f, 0.4f, GK_MOD_RATE, 0, 0, 0, 0, "%.1f Hz" },
    { "Mod Depth", 0.0f, 100.0f, 1.0f, 60.0f, GK_MOD_DEPTH, 0, 0, 0, 0, "%.0f%%" },
    { "Mod Mix", 0.0f, 100.0f, 1.0f, 100.0f, GK_MOD_MIX, 0, 0, 0, 0, "%.0f%%" },
    { "Trails", 0.0f, 1.0f, 1.0f, 1.0f, GK_SPILL, 0, 0, 0, "Off\0On\0", 0 },
};

static const struct gfdn_cfg cfg = {
    .delay = { 2111, 2417, 2741, 3067, 3389, 3719, 4049, 4373, 4691, 5011, 5333, 5657, 5981, 6299, 6619, 6947 },
    .nst = 3,
    .ap_g = 0.55f,
    .diff = 0.96f,
    .r13 = 1.40f,
    .p37 = 0.92f,
    .p38 = 220.0f,
    .tap = 0.42f,
    .width = 1.1f,
    .in_diff = 0.65f,
};

static int init(void *state, void *buffer, const struct wvfx_env *env, const float *knobs)
{
    (void)env;
    return gfdn_init(state, buffer, &cfg, knobs);
}

static void process(void *state, const struct wvfx_io *io)
{
    gfdn_process(state, &cfg, io);
}

const struct wvfx_desc genesis_luna_block = {
    .magic = WVFX_MAGIC,
    .abi = WVFX_ABI,
    .id = WVFX_ID(WVFX_RVB, 0x8103),
    .menu = WVFX_RVB,
    .nparams = (uint8_t)(sizeof params / sizeof params[0]),
    .flags = 0,
    .name = "Genesis Luna",
    .category = "Genesis",
    .params = params,
    .state_size = sizeof(struct gfdn_state),
    .buffer_size = GFDN_BUF_FLOATS * sizeof(float),
    .init = init,
    .process = process,
    .poll = 0,
};
