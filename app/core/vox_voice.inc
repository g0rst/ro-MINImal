/* SPDX-License-Identifier: MIT
 * VOX, the fifth engine of tracks 5 and 6, in every style (GROOVE 2: HOME twice): a voice, made by formant
 * synthesis. Vocal chops run through all of these genres (a word cut off in minimal, a chant in psytrance and dub, a
 * shout in tekno and schranz, a chopped vowel in drum & bass), and this is the one sound none of the other engines
 * can make. A buzzing source (a saw at the note, with vibrato that grows), breath (noise) and a consonant at the
 * start, through three resonances at the formants of a vowel (U O A E I), which can glide to the next vowels while
 * the note sounds ("ya", "wo", "oi"). Two of it, one a track. Included by romi.c ahead of trig() (always).
 *   SOUND   VOWEL GLIDE DECAY BREATH        SOUND 2  PITCH ATTACK DRIVE CRUSH
 * GLIDE (TIMING) and SLIDE steps as the stab's. Its rules: vox_gen in piip_gen.inc. */
typedef struct {
    float ph, f, ft, gc, amp, ac, vel, v, vt, vk, br, cons, cc, vph, vdep, vt0, hp, lp;
    float b[3], l[3], fc[3], q[3];      /* three formant resonators (Chamberlin: band and low states, tuning, damping) */
    uint32_t n, cr, rng;
} vox_v;
static vox_v VX[2];

/* the formants of the vowels U O A E I (an adult voice, rounded), and how loud each is */
static const float VX_F[5][3] = {{320.0f, 800.0f, 2300.0f}, {450.0f, 900.0f, 2400.0f}, {750.0f, 1200.0f, 2600.0f},
                                 {500.0f, 1800.0f, 2500.0f}, {300.0f, 2200.0f, 2900.0f}};
static const float VX_G[3] = {1.0f, 0.62f, 0.32f};

static void vox_tune(vox_v *V)          /* the resonators on the vowel V->v (0 U .. 4 I, in between: on the way) */
{
    float m = V->v < 0.0f ? 0.0f : V->v > 4.0f ? 4.0f : V->v, u;
    int i = (int)m, k;
    if (i > 3)
        i = 3;
    u = m - (float)i;
    for (k = 0; k < 3; k++) {
        float hz = VX_F[i][k] + (VX_F[i + 1][k] - VX_F[i][k]) * u;
        V->fc[k] = 2.0f * fsin(hz * (0.5f * INV_SR));   /* (2 sin(pi f / sr)) */
        V->q[k] = 0.09f + 0.02f * (float)k;               /* narrow: a voice */
    }
}

static void vox_trig(int s, int t, int note, float vel, int acc, int slide, const uint8_t *p, const uint8_t *q, float root)
{
    const romi_track_t *tr = &PAT->tr[t];
    vox_v *V = &VX[s];
    float hz = note_hz(root + 24.0f + (float)note);
    (void)q;
    if (!V->rng)
        V->rng = 0x9E3779B9u + (uint32_t)s;
    V->ft = hz;
    V->ac = decay_coef(pmap(drifted(t, 1, p[2]), 0.05f, 6.5f));
    V->br = (float)p[3] * (1.0f / 127.0f);
    V->vel = vel * (acc ? 1.15f : 0.9f);
    V->vt0 = drifted(t, 0, p[0]) * (4.0f / 127.0f);
    V->vt = V->vt0 + (float)p[1] * (2.0f / 127.0f);   /* GLIDE: up to two vowels on, while it sounds */
    V->vk = p[1] ? 1.0f - decay_coef(0.18f) : 1.0f;
    if (slide && V->amp > 0.02f) {        /* a slide: the voice goes on to the next note */
        V->gc = tr->glide ? 1.0f - decay_coef(pmap((float)tr->glide, 0.002f, 6.0f)) : 0.0012f;
        V->amp = V->amp * 0.5f + 0.5f;
        return;
    }
    if (tr->glide && V->amp > 0.05f) {
        V->gc = 1.0f - decay_coef(pmap((float)tr->glide, 0.002f, 6.0f));
    } else {
        V->f = hz;
        V->gc = 1.0f;
    }
    V->v = V->vt0;
    vox_tune(V);
    V->cons = 0.4f + V->br;             /* the consonant: a short burst of breath at the start */
    V->cc = decay_coef(0.008f);
    V->vdep = 0.0f;
    V->n = V->cr = 0;
    V->amp = acc ? 1.0f : 0.85f;
}

static inline float vox_run(int s)
{
    vox_v *V = &VX[s];
    float x = 0.0f, src, nz, y;
    int k;
    if (V->amp > 1e-4f) {
        if ((V->cr++ & 15u) == 0u) {    /* every 16 samples: the vowel on its way, the vibrato growing */
            V->v += (V->vt - V->v) * (1.0f - V->vk * V->vk);
            vox_tune(V);
            if (V->vdep < 0.012f && V->n > (uint32_t)(0.12f * (float)ROMI_SR))
                V->vdep += 0.0002f;
        }
        V->n++;
        V->f += (V->ft - V->f) * V->gc;
        V->vph += 5.5f * INV_SR;
        if (V->vph >= 1.0f)
            V->vph -= 1.0f;
        V->ph += V->f * (1.0f + V->vdep * fsin(V->vph)) * INV_SR;
        if (V->ph >= 1.0f)
            V->ph -= 1.0f;
        V->rng = V->rng * 1664525u + 1013904223u;
        nz = (float)(int32_t)V->rng * (1.0f / 2147483648.0f);
        src = (2.0f * V->ph - 1.0f) * (1.0f - 0.6f * V->br) + nz * (0.15f + 0.7f * V->br);
        y = 0.0f;
        for (k = 0; k < 3; k++) {       /* the formants */
            float h = src - V->l[k] - V->q[k] * V->b[k];
            V->b[k] += V->fc[k] * h;
            V->l[k] += V->fc[k] * V->b[k];
            y += V->b[k] * VX_G[k];
        }
        V->hp += (nz - V->hp) * 0.3f;   /* the consonant: the breath's top */
        y = y * 0.42f + (nz - V->hp) * V->cons;
        V->cons *= V->cc;
        x = clip1(y) * V->amp * V->vel;
        V->amp *= V->ac;
    }
    return x;
}
