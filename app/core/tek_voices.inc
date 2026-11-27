/* SPDX-License-Identifier: MIT
 * ro:MINImal, style FRE3tek: the voices of memetek (github.com/g0rst/memetek-fm1, by the same hands, used here by its
 * author's leave) on tracks 0..2. Included by suomi_voices.inc (ROMI_SUOMI 1); track 3 (TRIBE) is ro:MINImal's
 * percussion, tracks 5 and 6 their engines.
 *
 *   KICK  memetek's TEK-KICK: a sine whose pitch falls exponentially from far above to the key, held at full level for
 *         a third of its tail, then down 60 dB; a high-passed noise click; a tanh drive, normalised
 *         TUNE DECAY SWEEP (the drop, x1..x12) DRIVE | PITCH CLICK SNAP (the drop's time) CRUSH
 *   ACID  memetek's 8-bit bass: a naive square, pulse, saw, triangle or seven-saw (aliasing on purpose), a TPT
 *         state-variable low-pass whose cutoff an envelope closes, a triangle an octave under it, a tanh
 *         CUTOFF RESO ENVMOD DECAY | PITCH WAVE DRIVE CRUSH; an accent opens it, a slide glides (GLIDE)
 *   HAT   memetek's hats: six detuned squares (the 808's) and noise through a band-pass at 10 kHz and a high-pass at
 *         7.5 kHz; two voices, so an open hat rings under the next closed one until that one chokes it
 *         DECAY TONE METAL OPEN | PITCH CHIP DRIVE CRUSH
 *
 * schr4nz plays the kick and the hats, and on track 1 the RUMBLE instead of the bass, made as hard-techno producers
 * make it: the kick copied without its attack (a sine on the kick's own note, a little bend, faded in), into a reverb
 * 100 % wet (three combs and an allpass, at a quarter of the rate: it only has to carry the lows), retriggered on the
 * sixteenths by the sequencer, low-passed (TONE, 40 to 450 Hz) and high-passed at 30 Hz, saturated; over it a second
 * layer, band-passed above TONE and distorted hard, for the grit in the mids (GRIT). The kick's sidechain ducks it:
 * the pump. TONE SMEAR (the reverb's length) GRIT DECAY (the copy's length) | PITCH ATTACK DRIVE CRUSH 
 *
 * neur0funk plays the kick and the hats, on track 1 the REESE (two saws detuned against each other, ground, a
 * low-pass and a notch moving on the eighths, ground again, the lows cut at 110 Hz, a clean sine an octave under:
 * CUTOFF MOVE DIRT DECAY | PITCH DETUNE DRIVE CRUSH) and on track 3 a SNARE (a body falling onto its tone, pitched up,
 * noise through a band-pass, tanh: DECAY TONE SNAP CRACK | PITCH CLICK DRIVE CRUSH) */

#define TK_NHAT 2
#define TK_NCB 384                      /* the reese's comb (a flanger): 8.7 ms at 44.1 kHz */
#ifndef NEU_REESE_G
#define NEU_REESE_G 0.38f               /* neur0funk's balance: the reese and the snare as loud as the kick */
#endif
#ifndef NEU_SNARE_G
#define NEU_SNARE_G 2.9f
#endif
#ifndef NEU_KICK_G
#define NEU_KICK_G 1.9f
#endif
#ifndef TK_BASS_G
#define TK_BASS_G 4.0f                  /* memetek's balance: the bass the body, the hats over it */
#endif
#ifndef TK_HAT_G
#define TK_HAT_G 8.0f
#endif
static const float TK_HATF[6] = {263.0f, 400.0f, 421.0f, 474.0f, 587.0f, 845.0f};
static const float TK_SSD[7] = {-0.110f, -0.063f, -0.020f, 0.0f, 0.020f, 0.062f, 0.107f};

typedef struct { float amp, kd, vel, metal, chip, sh, shc, shr, ph[6], inc[6]; int on; tsvf_t bp, hp; } tk_hat_t;

#define TK_RC0 337                      /* the rumble's reverb at a quarter rate: three combs, an allpass */
#define TK_RC1 373
#define TK_RC2 401
#define TK_RAP 113
#define TK_RDL (TK_RC0 + TK_RC1 + TK_RC2 + TK_RAP)

static struct {
    struct { float ph, f, fend, amp, ka, att, ainc, fb, grit, k, nk, hp, vel, acc, wet, wet0, damp[3]; uint32_t dec, rp[4];
             tsvf_t lp, bp; float dl[TK_RDL]; } rum;
    struct { float ph, f, fend, kf, amp, ka, click, kc, hpx, hpy, k, nk, vel; int32_t hold; } kick;
    struct { float ph[7], phs, f, ft, gc, amp, peak, ka, cut, kc, floorc, cut0, q, vel, k, nk, sub; int32_t att; uint32_t cr;
             int wave, on; tsvf_t lp; } bass;
    tk_hat_t hat[TK_NHAT];
    struct { float ph[3], phs, f, ft, gc, amp, ka, att, ainc, lph, linc, move, m0, m, mt, det, dk, dnk, hp,
             vel, cph, cinc; uint32_t cr, cw; int on, dir; tsvf_t f1, f2, lp; float cb[TK_NCB]; } ree;   /* the reese */
    struct { float ph1, ph2, f, fend, kf, ab, kb, an, kn, ac, kc, hpx, hpy, k, nk, vel; tsvf_t cbp, nlp; } sn;   /* the snare */
    uint32_t hat_rr;
} TK;

static void tk_panic(void)
{
    int i;
    TK.kick.amp = TK.bass.amp = TK.rum.amp = TK.ree.amp = TK.sn.ab = TK.sn.an = TK.sn.ac = 0.0f;
    TK.ree.on = 0;
    for (i = 0; i < TK_RDL; i++)
        TK.rum.dl[i] = 0.0f;
    TK.bass.on = 0;
    TK.bass.att = 0;
    for (i = 0; i < TK_NHAT; i++) {
        TK.hat[i].amp = 0.0f;
        TK.hat[i].on = 0;
    }
}

static void tk_trig(int t, int note, float vel, int acc, int slide, const uint8_t *p, const uint8_t *q, float root,
                    uint8_t glide)
{
    switch (t) {
    case ROMI_KICK: {                   /* TUNE DECAY SWEEP DRIVE | CLICK SNAP */
        float tail = pmap((float)p[1], 0.1f, 3.0f), d = (float)p[3] * (1.0f / 127.0f);
        TK.kick.fend = in_tune(pmap((float)p[0], 36.0f, 1.0f)) * fexp2((float)note * (1.0f / 12.0f));
        TK.kick.f = TK.kick.fend * (1.0f + (float)p[2] * (11.0f / 127.0f)) * (acc ? 1.3f : 1.0f);
        TK.kick.kf = decay_coef(pmap((float)q[2], 0.01f, 4.0f) * 0.33f);
        TK.kick.amp = acc ? 1.15f : 1.0f;
        TK.kick.hold = (int32_t)(tail * 0.35f * (float)ROMI_SR);
        TK.kick.ka = decay_coef(tail * 0.65f / 6.9078f);   /* -60 dB in the rest of the tail */
        TK.kick.click = (float)q[1] * (1.0f / 127.0f);
        TK.kick.kc = decay_coef(0.002f);
        TK.kick.k = 1.0f + d * 14.0f;
        TK.kick.nk = 1.0f / ttanh(TK.kick.k);
        TK.kick.ph = 0.0f;
        TK.kick.vel = vel;
        if (VS(t) == 5) {               /* neur0funk: a drum & bass kick, not a tekno one: no hold at full level, the
                                         * whole tail falling from the hit (punch, then gone before the snare); less
                                         * drive (no mud in the low mids); the click longer and louder (the attack
                                         * that cuts through the reese) */
            TK.kick.hold = (int32_t)(0.012f * (float)ROMI_SR);
            TK.kick.kf = decay_coef(pmap((float)q[2], 0.002f, 3.0f) * 0.25f);   /* the drop: SNAP, 105 about 9 ms */
            TK.kick.ka = decay_coef(tail / 6.9078f);
            TK.kick.k = 1.0f + d * 3.0f;
            TK.kick.nk = 1.0f / ttanh(TK.kick.k);
            TK.kick.click = 0.25f + (float)q[1] * (1.2f / 127.0f);
            TK.kick.kc = decay_coef(0.004f);
        }
        break;
    }
    case ROMI_PERC:                     /* neur0funk's SNARE, three layers as the guides build it: the crack (a
                                         * short burst at 2 to 5 kHz), the body (two tones, 1 : 1.83, dropping onto
                                         * TONE: 130 to 560 Hz), the tail (noise high-passed at 900 Hz, DECAY long);
                                         * ground together. DECAY TONE SNAP (the tail) CRACK | CLICK (the body's punch) */
        if (VS(t) == 5) {
            float tail = pmap(drifted(t, 0, p[0]), 0.05f, 3.0f);
            TK.sn.fend = pmap((float)p[1], 130.0f, 2.1f) * fexp2((float)note * (1.0f / 12.0f));
            TK.sn.f = TK.sn.fend * (1.5f + (float)q[1] * (1.5f / 127.0f));
            TK.sn.kf = decay_coef(0.006f);
            TK.sn.ab = 1.0f;
            TK.sn.kb = decay_coef(0.09f / 6.9078f * (0.6f + tail * 2.0f));
            TK.sn.an = (float)p[2] * (1.0f / 127.0f);
            TK.sn.kn = decay_coef(tail / 6.9078f);
            TK.sn.ac = 0.3f + (float)drifted(t, 1, p[3]) * (1.0f / 127.0f);
            TK.sn.kc = decay_coef(0.006f / 6.9078f * 3.0f);
            TK.sn.k = 2.6f;
            TK.sn.nk = 1.0f / ttanh(2.6f);
            TK.sn.vel = vel * (acc ? 1.1f : 1.0f);
            TK.sn.ph1 = TK.sn.ph2 = 0.0f;
            tsvf_set(&TK.sn.cbp, 3200.0f, 0.7f);
            tsvf_set(&TK.sn.nlp, 9000.0f, 0.7f);
        }
        break;
    case ROMI_SUB:
        if (VS(t) == 5) {                /* neur0funk: the REESE, a talking neuro bass. VOWEL MOVE DIRT DECAY | DETUNE */
            float hz = note_hz(root + 12.0f + (float)note);
            if ((glide || slide) && TK.ree.amp > 0.02f) {
                TK.ree.gc = 1.0f - decay_coef(glide ? pmap((float)glide, 0.004f, 5.0f) : 0.03f);
            } else {
                TK.ree.f = hz;
                TK.ree.gc = 1.0f;
            }
            TK.ree.ft = hz;
            if (!(slide && TK.ree.amp > 0.02f)) {
                TK.ree.amp = 0.0f;
                TK.ree.att = 1.0f;
                TK.ree.lph = 0.25f;     /* the wobble from the top, on every note */
            }
            TK.ree.ainc = 1.0f / (0.003f * (float)ROMI_SR);
            TK.ree.ka = decay_coef(pmap(drifted(t, 1, p[3]), 0.05f, 6.0f) / 6.9078f);
            TK.ree.linc = (float)R.prj.bpm * (acc ? 1.0f / 15.0f : 1.0f / 30.0f) * INV_SR * 16.0f;   /* an eighth (an
                                                                       * accent: a sixteenth), per 16 samples */
            TK.ree.move = (float)p[1] * (1.0f / 127.0f);
            TK.ree.m0 = (float)drifted(t, 0, p[0]) * (3.0f / 127.0f);   /* the vowel: U O A E */
            TK.ree.dir = TK.ree.dir > 0 ? -1 : 1;   /* each note says it the other way */
            TK.ree.mt = TK.ree.m0 + (float)TK.ree.dir * TK.ree.move * 1.4f;
            TK.ree.m = TK.ree.m0 - (float)TK.ree.dir * TK.ree.move * 0.6f;
            TK.ree.det = 0.002f + (float)q[1] * (0.016f / 127.0f);
            TK.ree.dk = 1.5f + (float)p[2] * (7.0f / 127.0f);
            TK.ree.dnk = 1.0f / ttanh(TK.ree.dk);
            TK.ree.vel = vel * (acc ? 1.15f : 1.0f);
            TK.ree.cinc = INV_SR * 16.0f * (float)R.prj.bpm * (1.0f / 240.0f);   /* the flanger: once a bar */
            TK.ree.on = 1;
            TK.ree.cr = 0;
            tsvf_set(&TK.ree.lp, 420.0f, 0.8f);
            break;
        }
        if (VS(t) == 3) {                /* schr4nz: the RUMBLE. TONE SMEAR GRIT DECAY | ATTACK */
            float g = (float)p[2] * (1.0f / 127.0f), at = pmap((float)q[1], 0.001f, 5.3f);   /* 1 to 40 ms */
            TK.rum.fend = note_hz(root + (float)note);   /* the kick's own note */
            TK.rum.f = TK.rum.fend * 1.25f;             /* (the bend left of the kick, not its click) */
            TK.rum.ka = decay_coef(pmap(drifted(t, 1, p[3]), 0.03f, 5.0f) / 6.9078f);
            TK.rum.att = 0.0f;
            TK.rum.ainc = 1.0f / (at * (float)ROMI_SR);
            TK.rum.amp = 1.0f;
            TK.rum.fb = 0.6f + (float)p[1] * (0.32f / 127.0f);   /* SMEAR: the reverb, 0.2 to 2 s */
            TK.rum.grit = g;
            TK.rum.k = 1.5f + g * 4.5f;
            TK.rum.nk = 1.0f / ttanh(TK.rum.k);
            TK.rum.vel = vel * (acc ? 1.2f : 1.0f);
            {
                float fc = pmap(drifted(t, 0, p[0]), 40.0f, 3.5f);
                tsvf_set(&TK.rum.lp, fc, 1.1f);
                tsvf_set(&TK.rum.bp, fc * 2.5f > 900.0f ? 900.0f : fc * 2.5f, 1.6f);   /* the second layer, above */
            }
            break;
        }
        {                               /* CUTOFF RESO ENVMOD DECAY | WAVE */
        float hz = note_hz(root + 12.0f + (float)note), ln = pmap(drifted(t, 1, p[3]), 0.02f, 5.0f), fenv, endf, upd;
        int w = q[1] * 5 / 128, k;
        TK.bass.ft = hz;
        if ((glide || slide) && TK.bass.amp > 0.02f)
            TK.bass.gc = 1.0f - decay_coef(glide ? pmap((float)glide, 0.004f, 5.0f) : 0.04f);
        else {
            TK.bass.f = hz;
            TK.bass.gc = 1.0f;
        }
        if (!TK.bass.on || w != TK.bass.wave)
            for (k = 0; k < 7; k++)
                TK.bass.ph[k] = w == 4 ? frand(&R.rng) : 0.0f;   /* a supersaw starts unaligned: no flam */
        TK.bass.wave = w;
        TK.bass.on = 1;
        TK.bass.att = (int32_t)(0.003f * (float)ROMI_SR);
        TK.bass.peak = 0.8f;
        if (!(slide && TK.bass.amp > 0.02f))
            TK.bass.amp = 0.0f;
        TK.bass.ka = decay_coef(ln * 0.95f / 6.9078f);
        fenv = (float)p[2] * (1.0f / 127.0f);
        TK.bass.cut0 = pmap(drifted(t, 0, p[0]), 100.0f, 5.64f) * (acc ? 1.6f : 1.0f);
        TK.bass.q = fexp2((0.5f + (float)p[1] * (19.5f / 127.0f)) * (1.0f / 6.0206f)) * (acc ? 1.3f : 1.0f);
        TK.bass.cut = 1.0f;             /* the envelope, as a factor of CUTOFF: 1 down to 1 - envmod * .92 */
        endf = 1.0f - fenv * 0.92f;
        TK.bass.floorc = endf < 0.02f ? 0.02f : endf;
        upd = ln * 0.8f * (float)ROMI_SR / 16.0f;
        if (upd < 1.0f) upd = 1.0f;
        TK.bass.kc = fexp2(-6.0f / upd); /* (about to the floor in the time: the floor holds it) */
        TK.bass.sub = 0.5f;
        TK.bass.vel = vel * (acc ? 1.25f : 1.0f);
        TK.bass.k = 1.2f;
        TK.bass.nk = 1.0f / ttanh(1.2f);
        TK.bass.cr = 0;
        break;
    }
    case ROMI_HAT: {                    /* DECAY TONE METAL OPEN | PITCH CHIP */
        int open = acc, v, k;
        float tn = fexp2((float)note * (1.0f / 24.0f)), tone = pmap((float)p[1], 0.3f, 2.32f);
        float dec = pmap(drifted(t, 0, p[0]), 0.01f, 3.3f) * (open ? 1.0f + (float)p[3] * (11.0f / 127.0f) : 1.0f);
        tk_hat_t *h;
        if (!open)                      /* a closed hat chokes an open one */
            for (v = 0; v < TK_NHAT; v++)
                if (TK.hat[v].on == 2) {
                    TK.hat[v].kd = decay_coef(0.002f);
                    TK.hat[v].on = 1;
                }
        h = &TK.hat[TK.hat_rr++ % TK_NHAT];
        {
            h->on = open ? 2 : 1;
            h->amp = (open ? 0.7f : 0.9f);
            h->vel = vel;
            h->kd = decay_coef(dec / 6.9078f);
            h->metal = drifted(t, 1, p[2]) * (0.24f / 127.0f);
            h->chip = (float)q[1] * (1.0f / 127.0f);
            for (k = 0; k < 6; k++) {
                h->inc[k] = TK_HATF[k] * 1.6f * tn * INV_SR;
                h->ph[k] = frand(&R.rng);
            }
            tsvf_set(&h->hp, 7500.0f * tn * tone, 1.0f);
            tsvf_set(&h->bp, 10000.0f * tn, 1.0f);
            h->hp.ic1 = h->hp.ic2 = h->bp.ic1 = h->bp.ic2 = 0.0f;
            h->shr = 0.18f * tn * 1.0884f;      /* (memetek's sample and hold, at 44.1 kHz) */
            h->shc = h->sh = 0.0f;
        }
        break;
    }
    default:
        break;
    }
}

static float tk_env(int t)
{
    switch (t) {
    case ROMI_KICK: return TK.kick.amp * TK.kick.vel;
    case ROMI_PERC: return VS(ROMI_PERC) == 5 ? (TK.sn.ab > TK.sn.an ? TK.sn.ab : TK.sn.an) * TK.sn.vel : 0.0f;
    case ROMI_SUB: return VS(ROMI_SUB) == 5 ? TK.ree.amp * TK.ree.vel : VS(ROMI_SUB) == 3 ? TK.rum.amp * TK.rum.att * TK.rum.vel : TK.bass.amp * TK.bass.vel * 1.25f;
    default: {
        float e = 0.0f;
        int v;
        for (v = 0; v < TK_NHAT; v++)
            if (TK.hat[v].on && TK.hat[v].amp * TK.hat[v].vel > e)
                e = TK.hat[v].amp * TK.hat[v].vel;
        return e;
    }
    }
}

static inline void tk_voices(float *v)
{
    float x = 0.0f;
    int i, k;
    if (TK.kick.amp > 5e-4f) {          /* KICK */
        TK.kick.f = TK.kick.fend + (TK.kick.f - TK.kick.fend) * TK.kick.kf;
        TK.kick.ph += TK.kick.f * INV_SR;
        if (TK.kick.ph >= 1.0f)
            TK.kick.ph -= 1.0f;
        x = fsin(TK.kick.ph) * TK.kick.amp;
        if (TK.kick.hold > 0)
            TK.kick.hold--;
        else
            TK.kick.amp *= TK.kick.ka;
        if (TK.kick.click > 5e-4f) {
            float n = brand(&R.rng) * TK.kick.click;
            TK.kick.click *= TK.kick.kc;
            TK.kick.hpy = 0.70f * (TK.kick.hpy + n - TK.kick.hpx);
            TK.kick.hpx = n;
            x += TK.kick.hpy;
        }
        x = x > 1.0f ? 1.0f : x < -1.0f ? -1.0f : x;
        x = ttanh(TK.kick.k * x) * TK.kick.nk * TK.kick.vel;
    }
    v[ROMI_KICK] = VS(ROMI_KICK) == 5 ? x * NEU_KICK_G : x;   /* (neur0funk: as loud as its snare) */

    x = 0.0f;
    if (VS(ROMI_SUB) == 3) {            /* RUMBLE: the ghost kick and low noise, smeared, filtered, ground */
        float src = 0.0f, y, m;
        if (TK.rum.amp > 5e-4f) {       /* the kick, copied without its attack */
            TK.rum.f = TK.rum.fend + (TK.rum.f - TK.rum.fend) * 0.9985f;
            TK.rum.ph += TK.rum.f * INV_SR;
            if (TK.rum.ph >= 1.0f)
                TK.rum.ph -= 1.0f;
            src = fsin(TK.rum.ph) * TK.rum.amp * TK.rum.att;
            if (TK.rum.att < 1.0f) {
                TK.rum.att += TK.rum.ainc;
                if (TK.rum.att > 1.0f)
                    TK.rum.att = 1.0f;
            } else {
                TK.rum.amp *= TK.rum.ka;
            }
        }
        TK.rum.acc += src;              /* the reverb, 100 % wet, every fourth sample on their mean */
        if ((++TK.rum.dec & 3u) == 0u) {
            static const uint16_t LEN[4] = {TK_RC0, TK_RC1, TK_RC2, TK_RAP}, OFF[4] = {0, TK_RC0, TK_RC0 + TK_RC1,
                                                                                    TK_RC0 + TK_RC1 + TK_RC2};
            float in = TK.rum.acc * 0.25f, w = 0.0f, a;
            int c;
            TK.rum.acc = 0.0f;
            for (c = 0; c < 3; c++) {
                float *d = &TK.rum.dl[OFF[c] + TK.rum.rp[c]], o = *d;
                TK.rum.damp[c] += (o - TK.rum.damp[c]) * 0.6f;   /* (each comb a little darker each time round) */
                *d = in + TK.rum.damp[c] * TK.rum.fb;
                if (++TK.rum.rp[c] >= LEN[c])
                    TK.rum.rp[c] = 0;
                w += o;
            }
            {
                float *d = &TK.rum.dl[OFF[3] + TK.rum.rp[3]];
                a = *d;
                *d = w * 0.33f + a * 0.6f;
                w = a - 0.6f * *d;
                if (++TK.rum.rp[3] >= LEN[3])
                    TK.rum.rp[3] = 0;
            }
            TK.rum.wet0 = TK.rum.wet;
            TK.rum.wet = w;
        }
        y = TK.rum.wet0 + (TK.rum.wet - TK.rum.wet0) * (float)(TK.rum.dec & 3u) * 0.25f;   /* (back to the rate) */
        x = tsvf_run(&TK.rum.lp, y, 0);
        m = tsvf_run(&TK.rum.bp, y, 1); /* the second layer: band-passed above, ground hard */
        x = ttanh(TK.rum.k * (x + ttanh(6.0f * m) * 0.6f * TK.rum.grit)) * TK.rum.nk * TK.rum.vel;
        TK.rum.hp += (x - TK.rum.hp) * 0.0043f;   /* under 30 Hz out */
        x -= TK.rum.hp;
    } else if (VS(ROMI_SUB) == 5) {     /* REESE: three saws detuned, ground (DIRT); two band-passes on the vowel's
                                         * formants, swept on each note and wobbling on the eighths (MOVE), with a
                                         * little of the body under 420 Hz; a flanger once a bar; ground again; the
                                         * lows cut at 110 Hz, a clean sine an octave under */
        static const float F1[5] = {300.0f, 500.0f, 750.0f, 530.0f, 530.0f}, F2[5] = {850.0f, 950.0f, 1200.0f, 1850.0f, 1850.0f};
        if (TK.ree.on) {
            float s, y, sub, d, fr;
            int k, di;
            if ((TK.ree.cr++ & 15u) == 0u) {
                float l = fsin(TK.ree.lph), m, u;
                int vi;
                TK.ree.lph += TK.ree.linc;
                TK.ree.lph -= (float)(int)TK.ree.lph;
                TK.ree.cph += TK.ree.cinc;
                TK.ree.cph -= (float)(int)TK.ree.cph;
                TK.ree.m += (TK.ree.mt - TK.ree.m) * 0.035f;   /* the sweep: about 70 ms at 44.1 kHz */
                m = TK.ree.m + l * TK.ree.move * 0.6f;
                m = m < 0.0f ? 0.0f : m > 3.0f ? 3.0f : m;
                vi = (int)m;
                u = m - (float)vi;
                tsvf_set(&TK.ree.f1, F1[vi] + (F1[vi + 1] - F1[vi]) * u, 5.0f);
                tsvf_set(&TK.ree.f2, F2[vi] + (F2[vi + 1] - F2[vi]) * u, 6.0f);
            }
            TK.ree.f += (TK.ree.ft - TK.ree.f) * TK.ree.gc;
            s = 0.0f;
            for (k = 0; k < 3; k++) {   /* (band-limited: a polyBLEP at each wrap, no aliasing under the dirt) */
                float dt = TK.ree.f * (1.0f + TK.ree.det * (float)(k - 1)) * INV_SR, ph;
                TK.ree.ph[k] += dt;
                TK.ree.ph[k] -= (float)(int)TK.ree.ph[k];
                ph = TK.ree.ph[k];
                s += 2.0f * ph - 1.0f;
                if (ph < dt) {
                    float u = ph / dt;
                    s -= u + u - u * u - 1.0f;
                } else if (ph > 1.0f - dt) {
                    float u = (ph - 1.0f) / dt;
                    s -= u * u + u + u + 1.0f;
                }
            }
            TK.ree.phs += TK.ree.f * 0.5f * INV_SR;
            TK.ree.phs -= (float)(int)TK.ree.phs;
            s = ttanh(s * 0.34f * TK.ree.dk) * TK.ree.dnk;   /* DIRT */
            y = tsvf_run(&TK.ree.f1, s, 1) * 1.6f + tsvf_run(&TK.ree.f2, s, 1) * 1.3f + tsvf_run(&TK.ree.lp, s, 0) * 0.75f;
            d = (1.2f + 3.0f * (0.5f + 0.5f * fsin(TK.ree.cph))) * 0.001f * (float)ROMI_SR;   /* the flanger: 1.2..4.2 ms */
            di = (int)d;
            fr = d - (float)di;
            {
                uint32_t a = (TK.ree.cw + TK_NCB - (uint32_t)di) % TK_NCB, b = (a + TK_NCB - 1u) % TK_NCB;
                float c = TK.ree.cb[a] + (TK.ree.cb[b] - TK.ree.cb[a]) * fr;
                TK.ree.cb[TK.ree.cw] = y + c * 0.55f;
                TK.ree.cw = (TK.ree.cw + 1u) % TK_NCB;
                y = y + c * (0.3f + 0.4f * TK.ree.move);
            }
            y = ttanh(y * 1.6f);                              /* ground again */
            TK.ree.hp += (y - TK.ree.hp) * 0.0100f;           /* under 70 Hz out: the sub is the sine's (its own
                                                               * fundamental stays: no hole between sub and growl) */
            y -= TK.ree.hp;
            sub = fsin(TK.ree.phs) * 1.1f;
            if (TK.ree.att > 0.0f && TK.ree.amp < 1.0f) {
                TK.ree.amp += TK.ree.ainc;
                if (TK.ree.amp >= 1.0f) {
                    TK.ree.amp = 1.0f;
                    TK.ree.att = 0.0f;
                }
            } else {
                TK.ree.amp *= TK.ree.ka;
            }
            x = (y * 1.15f + sub) * TK.ree.amp * TK.ree.vel * NEU_REESE_G;
            if (TK.ree.att <= 0.0f && TK.ree.amp < 5e-4f) {
                TK.ree.on = 0;
                TK.ree.amp = 0.0f;
            }
        }
    } else if (TK.bass.on) {            /* ACID: memetek's 8-bit bass */
        float f, o, s;
        if ((TK.bass.cr++ & 15u) == 0u) {
            float fc = TK.bass.cut0 * TK.bass.cut;
            tsvf_set(&TK.bass.lp, fc < 50.0f ? 50.0f : fc > 12000.0f ? 12000.0f : fc, TK.bass.q);
            TK.bass.cut *= TK.bass.kc;
            if (TK.bass.cut < TK.bass.floorc)
                TK.bass.cut = TK.bass.floorc;
        }
        TK.bass.f += (TK.bass.ft - TK.bass.f) * TK.bass.gc;
        f = TK.bass.f * INV_SR;
        if (TK.bass.wave == 4) {        /* seven saws, detuned */
            o = 0.0f;
            for (k = 0; k < 7; k++) {
                TK.bass.ph[k] += f * (1.0f + TK_SSD[k] * 0.52f);
                if (TK.bass.ph[k] >= 1.0f)
                    TK.bass.ph[k] -= 1.0f;
                o += (2.0f * TK.bass.ph[k] - 1.0f) * (k == 3 ? 1.0f : 0.6f);
            }
            o *= 0.3f;
        } else {
            float p;
            TK.bass.ph[0] += f;
            if (TK.bass.ph[0] >= 1.0f)
                TK.bass.ph[0] -= 1.0f;
            p = TK.bass.ph[0];
            o = TK.bass.wave == 0 ? (p < 0.5f ? 1.0f : -1.0f) : TK.bass.wave == 1 ? (p < 0.25f ? 1.0f : -1.0f)
              : TK.bass.wave == 2 ? 2.0f * p - 1.0f : (p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p);
        }
        TK.bass.phs += f * 0.5f;        /* the triangle an octave under */
        if (TK.bass.phs >= 1.0f)
            TK.bass.phs -= 1.0f;
        s = (TK.bass.phs < 0.5f ? 4.0f * TK.bass.phs - 1.0f : 3.0f - 4.0f * TK.bass.phs) * TK.bass.sub;
        x = tsvf_run(&TK.bass.lp, o, 0) + s;
        if (TK.bass.att > 0) {
            TK.bass.amp += TK.bass.peak / (0.003f * (float)ROMI_SR);
            TK.bass.att--;
        } else {
            TK.bass.amp *= TK.bass.ka;
        }
        x = ttanh(TK.bass.k * x * TK.bass.amp) * TK.bass.nk * TK.bass.vel;
        if (!TK.bass.att && TK.bass.amp < 5e-4f) {
            TK.bass.on = 0;
            TK.bass.amp = 0.0f;
        }
    }
    v[ROMI_SUB] = x * TK_BASS_G;

    x = 0.0f;
    for (i = 0; i < TK_NHAT; i++) {     /* HAT: six squares and noise, band-passed, high-passed */
        float m = 0.0f, y;
        if (!TK.hat[i].on)
            continue;
        for (k = 0; k < 6; k++) {
            TK.hat[i].ph[k] += TK.hat[i].inc[k];
            if (TK.hat[i].ph[k] >= 1.0f)
                TK.hat[i].ph[k] -= 1.0f;
            m += TK.hat[i].ph[k] < 0.5f ? 1.0f : -1.0f;
        }
        y = m * TK.hat[i].metal + brand(&R.rng) * 0.5f;
        if (TK.hat[i].chip > 0.0f) {    /* CHIP: memetek's sample-and-hold hat into it */
            TK.hat[i].shc += TK.hat[i].shr;
            if (TK.hat[i].shc >= 1.0f) {
                TK.hat[i].shc -= 1.0f;
                TK.hat[i].sh = brand(&R.rng);
            }
            y += (TK.hat[i].sh - y) * TK.hat[i].chip;
        }
        y = tsvf_run(&TK.hat[i].bp, y, 1);
        y = tsvf_run(&TK.hat[i].hp, y, 2);
        x += y * TK.hat[i].amp * TK.hat[i].vel;
        TK.hat[i].amp *= TK.hat[i].kd;
        if (TK.hat[i].amp < 5e-4f)
            TK.hat[i].on = 0;
    }
    v[ROMI_HAT] = x * TK_HAT_G;
    if (VS(ROMI_PERC) == 5) {           /* SNARE: crack, body, tail; ground together */
        float y = 0.0f;
        if (TK.sn.ab > 5e-4f || TK.sn.an > 5e-4f || TK.sn.ac > 5e-4f) {
            float n = brand(&R.rng), hn;
            TK.sn.f = TK.sn.fend + (TK.sn.f - TK.sn.fend) * TK.sn.kf;
            TK.sn.ph1 += TK.sn.f * INV_SR;
            TK.sn.ph2 += TK.sn.f * 1.83f * INV_SR;
            TK.sn.ph1 -= (float)(int)TK.sn.ph1;
            TK.sn.ph2 -= (float)(int)TK.sn.ph2;
            TK.sn.hpy = 0.88f * (TK.sn.hpy + n - TK.sn.hpx);  /* the tail: high-passed at about 900 Hz */
            TK.sn.hpx = n;
            hn = tsvf_run(&TK.sn.nlp, TK.sn.hpy, 0);
            y = (fsin(TK.sn.ph1) + fsin(TK.sn.ph2) * 0.55f) * TK.sn.ab
              + hn * TK.sn.an * 1.3f
              + tsvf_run(&TK.sn.cbp, n, 1) * TK.sn.ac * 1.4f;
            TK.sn.ab *= TK.sn.kb;
            TK.sn.an *= TK.sn.kn;
            TK.sn.ac *= TK.sn.kc;
            y = ttanh(TK.sn.k * y) * TK.sn.nk * TK.sn.vel * NEU_SNARE_G;
        }
        v[ROMI_PERC] = y;
    }
}
