/* SPDX-License-Identifier: MIT
 * The browser test page's side of ro:MINImal: the same core as the firmware (app/core/romi.c), compiled to
 * WebAssembly without a libc (sim/build.sh), with a framebuffer and an audio block the page reads. */
#include "../app/core/romi.h"

#define EXPORT(n) __attribute__((export_name(#n))) n

void *memcpy(void *d, const void *s, unsigned long n)
{
    unsigned char *a = d;
    const unsigned char *b = s;
    while (n--)
        *a++ = *b++;
    return d;
}
void *memset(void *d, int c, unsigned long n)
{
    unsigned char *a = d;
    while (n--)
        *a++ = (unsigned char)c;
    return d;
}

static uint16_t fb[ROMI_W * ROMI_H];
static int32_t pcm[2 * 128];
static float out[2 * 128];
static uint32_t lights[4];
static uint8_t prj[4096];

void EXPORT(sim_init)(uint32_t seed) { romi_init(seed); }
uint16_t *EXPORT(sim_fb)(void) { return fb; }
float *EXPORT(sim_out)(void) { return out; }
uint32_t *EXPORT(sim_lights)(void) { return lights; }
uint8_t *EXPORT(sim_prj)(void) { return prj; }

void EXPORT(sim_audio)(uint32_t gain_q12)   /* 128 stereo frames into sim_out, -1..1 */
{
    int i;
    romi_render(pcm, 128, gain_q12);
    for (i = 0; i < 256; i++)
        out[i] = (float)pcm[i] * (1.0f / 8388608.0f);
}

/* one UI frame: the panel in, the strips that changed drawn; returns the strips drawn */
uint32_t EXPORT(sim_frame)(uint32_t buttons, uint32_t keys, int32_t e0, int32_t e1, int32_t e2, int32_t e3,
                           int32_t e4, int32_t e5, int32_t e6, uint32_t now_ms)
{
    int32_t enc[ROMI_NE];
    uint32_t dirty, s;
    enc[0] = e0; enc[1] = e1; enc[2] = e2; enc[3] = e3; enc[4] = e4; enc[5] = e5; enc[6] = e6;
    romi_input(buttons, keys, enc, now_ms);
    romi_lights(&lights[0], &lights[1], &lights[2], &lights[3]);
    dirty = romi_dirty();
    for (s = 0; s < ROMI_STRIPS; s++)
        if (dirty >> s & 1u)
            romi_draw(fb + s * ROMI_W * ROMI_STRIP_H, (int)s);
    return dirty;
}

/* the store, object by object (0 the settings, 1..4 the patterns): after SAVE, the mask of those to keep */
uint32_t EXPORT(sim_save)(void) { return romi_save_wanted(); }
uint32_t EXPORT(sim_store_get)(int obj) { return romi_store_get(obj, prj, sizeof prj); }
int EXPORT(sim_store_set)(int obj, uint32_t len) { return romi_store_set(obj, prj, len); }
void EXPORT(sim_store_saved)(int obj) { romi_store_saved(obj); }
/* the project slots (SAVE held + a white key), as the FM-1 keeps them: the whole project in one object */
uint32_t EXPORT(sim_blob_get)(uint32_t gen) { return romi_blob_get(prj, sizeof prj, gen); }
int EXPORT(sim_blob_set)(uint32_t len) { return romi_blob_set(prj, len); }
int EXPORT(sim_blob_head)(uint32_t len)   /* -1, else gen's low 16 bits << 16 | style << 8 | tempo */
{
    uint32_t g, st, bpm;
    if (romi_blob_head(prj, len, &g, &st, &bpm))
        return -1;
    return (int)((g & 0x7FFFu) << 16 | st << 8 | bpm);
}
void EXPORT(sim_slots)(uint32_t used, int cur) { romi_slots(used, cur); }
void EXPORT(sim_slot_info)(int n, uint32_t style, uint32_t bpm) { romi_slot_info(n, style, bpm); }
int EXPORT(sim_slot_want)(void) { return romi_slot_want(); }
void EXPORT(sim_slot_done)(int n, int ok, int loaded) { romi_slot_done(n, ok, loaded); }
int EXPORT(sim_state)(int what) { return romi_state(what); }
