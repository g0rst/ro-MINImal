/* SPDX-License-Identifier: MIT
 * ro:MINImal, the genres after fr3i (HOME held: the list): dubt3ch, el3ctro, 2st3p. Included by romi.c after
 * neu_gen.inc (ROMI_SUOMI 1). None has voices of its own: each borrows one a track (VMAP in romi.c) and plays it by
 * its own rules, through ro:MINImal's master.
 *
 * dubt3ch: dub techno (Basic Channel, Maurizio, Deepchord, Echospace). What the guides agree on: 117..125 BPM, a
 * soft round kick four to the floor, the hats on the off-beats and quiet; the heart a single minor-seventh or ninth
 * chord, short, on an off-beat, drowned in a dotted-eighth delay with a long feedback and a big dark reverb, its
 * filter moving slowly; a deep sub on the root, sparse; hiss and crackle under it all; nothing much else.
 *
 *   track   0 KICK   ro:MINImal's kick, round and soft: four to the floor, a ghost now and then
 *           1 SUB    ro:MINImal's sub, long: the root (the chord's), on a few off-beats
 *           2 HAT    ro:MINImal's hat, quiet: the off-beats, a shaker sixteenth at a chance
 *           3 RIM    ro:MINImal's FM percussion as a rim: two or three hits, far in the echo
 *           4 CHORD  STAB: one minor-seventh chord, on one or two off-beats, into the delay (a dotted eighth, 82),
 *                    through a resonant low-pass that an LFO opens and closes over eight bars
 *           5 VINYL  CLICK: crackle, grains of noise at a chance on every sixteenth (NOISE: a hiss a bar long)
 *
 * el3ctro: electro (Kraftwerk, Afrika Bambaataa's Planet Rock, Cybotron, Drexciya, Dopplereffekt). 125..135 BPM, an
 * 808: the long kick in a broken, syncopated figure (never four to the floor), the clap on two and four, closed
 * hats on every sixteenth with the eighths accented, the cowbell off the beat; a synth bass on sixteenths, staccato,
 * jumping octaves, following the kick; a robot's voice (vocoder, speak-and-spell); minor and phrygian, cold.
 *
 *   track   0 808    ro:MINImal's kick tuned and stretched to an 808's boom: one of four broken figures
 *           1 BASS   suom1saundi's acid, the resonance down: a staccato sixteenth line, root and octave, b7, 5
 *           2 HATS   memetek's six-square 808 hats: every sixteenth, the eighths accented, one open at the end
 *           3 BELL   ro:MINImal's FM percussion as the 808 cowbell (ratio 1.41: 540 and 800 Hz, near enough)
 *           4 CLAP   NOISE: the clap, two and four            5 ROBOT  VOX: its words, crushed and driven
 *
 * 2st3p: UK garage, 2-step (Artful Dodger, MJ Cole, Todd Edwards, El-B). 130..135 BPM, swung hard (about 62 %: the
 * shuffle is the genre); the kick skips the second and fourth beat (the two-step: 1 and the "and" of 3), the snare
 * on two and four with ghosts around it, the hats shuffled on the off-beats; a deep, bouncing sub with glides;
 * organ stabs (M1 organ) on the off-beats, chopped vocal snippets pitched up.
 *
 *   track   0 KICK   ro:MINImal's kick, short: the two-step, or one of its pushes
 *           1 BASS   ro:MINImal's sub, gliding: a bouncing syncopated line, root, b3, 5, b7, octave
 *           2 HAT    ro:MINImal's hat: the off-beats accented, sixteenths shuffled in between at a chance
 *           3 SNARE  neur0funk's snare, short and crisp: two and four, ghosts before them
 *           4 ORGAN  STAB: organ chords on the off-beats, two per bar   5 VOCAL  VOX: chopped vowels, pitched up
 */

static void dubt_gen(romi_track_t *tr, int t, uint32_t d)
{
    uint32_t i;
    switch (t) {
    case ROMI_KICK: {
        int key = kick_in_key(tr, 0);
        for (i = 0; i < 16; i += 4)
            set_step(tr, i, i == 0, 0, key);
        if (urand(3) == 0)
            set_step(tr, urand(2) ? 15 : 7, 0, 3, key);   /* a ghost, at 25 % */
        break;
    }
    case ROMI_SUB: {                            /* sparse: one of four figures on the off-beats (the chord's root) */
        static const uint16_t SF[4] = {0x0404u, 0x0444u, 0x0C04u, 0x4404u};
        uint16_t m = SF[d < 1 ? 0 : urand(4)];
        for (i = 0; i < 16; i++)
            if (m >> i & 1u)
                set_step(tr, i, i == 2u, 0, 0);
        break;
    }
    case ROMI_HAT:
        for (i = 2; i < 16; i += 4)
            set_step(tr, i, 0, 0, 0);
        for (i = 1; i < 16; i += 2)             /* the shaker: a sixteenth now and then */
            if (urand(d > 0 ? 3 : 5) == 0)
                set_step(tr, i, 0, 3, 0);
        break;
    case ROMI_PERC: {                           /* RIM: two or three, far apart, into the echo */
        static const uint16_t RF[4] = {0x2040u, 0x0808u, 0x4080u, 0x2208u};
        uint16_t m = RF[urand(4)];
        for (i = 0; i < 16; i++)
            if (m >> i & 1u)
                set_step(tr, i, 0, i > 8 ? 1 : 0, 4);   /* (a third up: the rim's ring) */
        break;
    }
    default:
        break;
    }
}

/* dubt3ch's chord: one or two off-beats a bar, the same chord (the delay plays the rest) */
static void dubt_chord(romi_track_t *tr)
{
    static const uint16_t CF[4] = {0x0040u, 0x0404u, 0x0808u, 0x4040u};
    uint16_t m = CF[urand(4)];
    uint32_t i;
    for (i = 0; i < 16; i++)
        if (m >> i & 1u)
            set_step(tr, i, i < 8, 0, 0);
}

/* dubt3ch's hiss: a bar long, from the one, every bar */
static void dubt_hiss(romi_track_t *tr)
{
    set_step(tr, 0, 0, 0, 0);
    tr->p[0] = NLEN_V(5);
    tr->p[1] = 64;                              /* flat: no rise */
    tr->p[2] = near(96, 10);                    /* high: hiss, not wind */
    tr->q[1] = 40;
}

static void elec_gen(romi_track_t *tr, int t, uint32_t d)
{
    uint32_t i;
    switch (t) {
    case ROMI_KICK: {                           /* the 808, broken */
        static const uint16_t KF[4] = {
            0x0441u,                            /* x.....x...x.....  Planet Rock's */
            0x0241u,                            /* x.....x..x......  */
            0x4441u,                            /* x.....x...x...x.  */
            0x0489u,                            /* x..x...x..x.....  */
        };
        int key = kick_in_key(tr, 0);
        uint16_t m = KF[d < 1 ? 0 : urand(4)];
        for (i = 0; i < 16; i++)
            if (m >> i & 1u)
                set_step(tr, i, i == 0, 0, key);
        break;
    }
    case ROMI_SUB: {                            /* BASS: staccato sixteenths; 0 rest, 1 root, 2 octave, 3 b7, 4 fifth,
                                                 * 5 b3; 9 the root accented */
        static const uint8_t LN[4][16] = {
            {9, 0, 0, 2, 0, 0, 1, 0, 0, 0, 1, 2, 0, 0, 3, 0},
            {9, 0, 1, 0, 0, 2, 1, 0, 0, 0, 4, 0, 0, 5, 0, 1},
            {9, 0, 0, 1, 0, 0, 1, 0, 2, 0, 1, 0, 0, 1, 2, 0},
            {9, 2, 0, 1, 0, 0, 3, 0, 0, 0, 1, 0, 2, 0, 4, 0},
        };
        static const int8_t DG[6] = {0, 0, 7, 6, 4, 2};
        const uint8_t *l = LN[d < 1 ? 0 : urand(4)];
        for (i = 0; i < 16; i++)
            if (l[i])
                set_step(tr, i, l[i] == 9u, 0, scale_note(DG[l[i] == 9u ? 1 : l[i]]));
        break;
    }
    case ROMI_HAT:                              /* every sixteenth, the eighths accented, the last one open now and
                                                 * then (memetek's hats: an accent opens them; so the eighths stay
                                                 * closed and loud by chance, the open one only at the end) */
        for (i = 0; i < 16; i++)
            set_step(tr, i, i == 14u && urand(3) == 0, i & 1u ? (d > 0 ? 1 : 0) : 0, 0);
        break;
    case ROMI_PERC: {                           /* BELL: off the beat */
        static const uint16_t BF[4] = {0x4848u, 0x2484u, 0x4888u, 0x0948u};
        uint16_t m = BF[urand(4)];
        for (i = 0; i < 16; i++)
            if (m >> i & 1u)
                set_step(tr, i, i == 3u || i == 11u, 0, 8);   /* (a minor sixth up: the bell's pitch, ~550 Hz) */
        break;
    }
    default:
        break;
    }
}

static void twos_gen(romi_track_t *tr, int t, uint32_t d)
{
    uint32_t i;
    switch (t) {
    case ROMI_KICK: {                           /* the two-step: 1 and the "and" of 3, or a push */
        static const uint16_t KF[4] = {0x0401u, 0x0481u, 0x0409u, 0x2401u};
        int key = kick_in_key(tr, 0);
        uint16_t m = KF[d < 1 ? 0 : urand(4)];
        for (i = 0; i < 16; i++)
            if (m >> i & 1u)
                set_step(tr, i, i == 0, 0, key);
        break;
    }
    case ROMI_SUB: {                            /* BASS: bouncing; 1 root, 2 b3, 3 fifth, 4 b7, 5 octave; 9 root acc */
        static const uint8_t LN[4][16] = {
            {9, 0, 0, 1, 0, 0, 3, 0, 0, 0, 1, 0, 0, 4, 0, 0},
            {9, 0, 0, 0, 0, 0, 0, 5, 0, 0, 1, 0, 3, 0, 0, 0},
            {0, 0, 9, 0, 0, 0, 1, 0, 0, 0, 2, 0, 0, 0, 3, 0},
            {9, 0, 0, 2, 0, 0, 1, 0, 0, 3, 0, 0, 1, 0, 4, 0},
        };
        static const int8_t DG[6] = {0, 0, 2, 4, 6, 7};
        const uint8_t *l = LN[d < 1 ? 0 : urand(4)];
        for (i = 0; i < 16; i++)
            if (l[i])
                set_step(tr, i, l[i] == 9u, 0, scale_note(DG[l[i] == 9u ? 1 : l[i]]));
        tr->slide = (uint16_t)(urand(2) ? 0x2040u : 0x1000u);   /* a glide or two into the next */
        break;
    }
    case ROMI_HAT:                              /* the off-beats, sixteenths shuffled in between at a chance */
        for (i = 2; i < 16; i += 4)
            set_step(tr, i, 1, 0, 0);
        for (i = 1; i < 16; i += 2)
            if (urand(d > 0 ? 2 : 3) == 0)
                set_step(tr, i, 0, 2, 0);
        if (urand(2) == 0)
            set_step(tr, 0, 0, 0, 0);
        break;
    case ROMI_PERC: {                           /* SNARE: two and four, ghosts before them */
        static const uint8_t GH[4] = {3, 7, 11, 15};
        set_step(tr, 4, 1, 0, 0);
        set_step(tr, 12, 1, 0, 0);
        for (i = 0; i < 4; i++)
            if (urand(d < 1 ? 4 : 2) == 0)
                set_step(tr, GH[i], 0, 2, 0);
        break;
    }
    default:
        break;
    }
}

/* 2st3p's organ: two stabs a bar on the off-beats, the second a step (a third, a fourth) away */
static void twos_organ(romi_track_t *tr)
{
    static const uint16_t OF[4] = {0x0404u, 0x0808u, 0x0444u, 0x4044u};
    static const int8_t SECOND[4] = {0, 2, 3, -2};
    uint16_t m = OF[urand(4)];
    int dg = SECOND[urand(4)];
    uint32_t i;
    for (i = 0; i < 16; i++)
        if (m >> i & 1u)
            set_step(tr, i, i < 8, 0, i < 8 ? 0 : scale_note(dg));
}

/* dubt3ch's vinyl: grains of crackle at a chance on every sixteenth, some louder, each somewhere else */
static void dubt_vinyl(romi_track_t *tr)
{
    uint32_t i;
    for (i = 0; i < 16; i++) {
        set_step(tr, i, urand(7) == 0, 0, (int)urand(13) - 6);
        tr->step[i].chance = (uint8_t)(12 + urand(30));
    }
}

/* their own rules for tracks 5 and 6, where the engine is the genre's own: 1 = written */
static int new_engine_gen(romi_track_t *tr, int t)
{
    if (DUBT && t == ROMI_STAB && tr->engine == ROMI_ENG_STAB) {
        dubt_chord(tr);
        return 1;
    }
    if (DUBT && t == ROMI_CLICK && tr->engine == ROMI_ENG_NOISE) {
        dubt_hiss(tr);
        return 1;
    }
    if (DUBT && t == ROMI_CLICK && tr->engine == ROMI_ENG_CLICK) {
        dubt_vinyl(tr);
        return 1;
    }
    if (TWOS && t == ROMI_STAB && tr->engine == ROMI_ENG_STAB) {
        twos_organ(tr);
        return 1;
    }
    return 0;
}

static void engine_sound(romi_track_t *tr, int en);

/* the sounds at the start: p0..p3, level, pan, dly, rev, q0..q3, glide, sidechain */
static void new_track(romi_track_t *tr, const uint8_t *v)
{
    int i;
    for (i = 0; i < 4; i++) {
        tr->p[i] = v[i];
        tr->q[i] = v[8 + i];
    }
    tr->level = v[4];
    tr->pan = v[5];
    tr->dly = v[6];
    tr->rev = v[7];
    tr->glide = v[12];
    tr->sc = v[13];
}

static void new_defaults(romi_pattern_t *p, int st)
{
    static const uint8_t DEF[3][6][14] = {
        /* p0   p1   p2   p3 level pan  dly  rev  q0  q1  q2  q3 glide sc */
        {   /* dubt3ch */
            {  40,  90,  30,  12,  98,  64,   0,  12, 24, 14, 84,  0,  0,   0},   /* KICK: round, long, soft click */
            { 100,  14,   0,  30, 104,  64,   0,   0, 24, 82,  0,  0, 30,  70},   /* SUB: long, little FM */
            {  40, 104,  64,  46,  94,  84,  52,  60, 24,  0,  0,  0,  0,  40},   /* HAT: short, bright, in the echo */
            {   8,  30,  70,  10,  72,  40,  80,  70, 24, 64,  0,  0,  0,  30},   /* RIM: short, ratio 2.76 */
            {  86,  44,  30,  26, 112,  60, 120, 104, 24, 34,  0,  0, 24,  60},   /* CHORD: long, filtered, echo */
            {   4, 110,  16, 127,  64,  64,   0,  24, 24,  0,  0,  0,  0,   0},   /* VINYL: CLICK grains, scattered */
        }, {/* el3ctro */
            {  30, 112,  44,  12,  96,  64,   0,   0, 24, 28, 100, 0,  0,   0},   /* 808: low, long boom, slow drop */
            {  70,  20,  56,  30,  86,  64,   0,   0, 24, 90, 30,  0, 10,  60},   /* BASS: acid, reso down, square */
            {  46,  96,  80,  56,  84,  76,  10,  10, 24,  0,  0,  0,  0,  30},   /* HATS: 808's */
            {  52,  76,  20,   0,  84,  44,  30,  20, 24, 64,  0,  0,  0,  20},   /* BELL: ratio 1.41, band-passed */
            {   1,  56,  77,  40,  84,  64,  10,  44, 24,  0, 20,  0,  0,   0},   /* CLAP: NOISE */
            {  60,  30,  28,  10,  66,  60,  40,  24, 24, 10, 60, 70,  0,   0},   /* ROBOT: VOX, short, high-passed */
        }, {/* 2st3p */
            {  50,  50,  64,  20,  96,  64,   0,   0, 24, 50, 70,  0,  0,   0},   /* KICK: short, tight */
            {  86,  30,  16,  60, 106,  64,   0,   0, 24, 82,  0,  0, 50,  90},   /* BASS: gliding sub */
            {  36, 100,  70,  50,  98,  80,   0,  20, 24,  0,  0,  0,  0,  40},   /* HAT: short, crisp */
            {  60,  50, 100,  90,  78,  60,   0,  30, 24, 40,  0,  0,  0,   0},   /* SNARE: neur0funk's, crisp */
            {  40,  76,  30,  20,  78,  56,  40,  44, 24, 30, 10,  0, 10,  40},   /* ORGAN: STAB, short, bright */
            {  70,  40,  44,  20,  88,  72,  50,  40, 40, 10,  0,  0, 10,  30},   /* VOCAL: VOX, a fifth up */
        }};
    static const uint8_t ENG[3][2] = {{ROMI_ENG_STAB, ROMI_ENG_CLICK}, {ROMI_ENG_NOISE, ROMI_ENG_VOX},
                                      {ROMI_ENG_STAB, ROMI_ENG_VOX}};
    /* FILTER (cutoff, resonance, mode, envelope) and LFO 1 (rate, depth, target): 0 = as it was */
    static const uint8_t FLT[3][6][7] = {
        {{0}, {0}, {0}, {0},
         {66, 58, 0, 20, 7, 24, 12},            /* dubt3ch's CHORD: a resonant low-pass, eight bars a sweep */
         {124, 0, 2, 0, 4, 0, 1}},              /* VINYL: high-passed (no thump) */
        {{0}, {0}, {0},
         {66, 60, 1, 0, 4, 0, 1},               /* el3ctro's BELL: band-passed round 800 Hz, a cowbell's knock */
         {0},
         {46, 24, 2, 0, 4, 0, 1}},              /* ROBOT: high-passed over 300 Hz, no mud */
        {{0}, {0}, {0}, {0}, {0}, {0}}};
    int k = st - 7, t;
    for (t = 0; t < ROMI_TRACKS; t++) {
        romi_track_t *tr = &p->tr[t];
        if (t >= ROMI_STAB)
            engine_sound(tr, ENG[k][t - ROMI_STAB]);
        new_track(tr, DEF[k][t]);
        tr->follow = st == 7 && t == ROMI_SUB ? ROMI_STAB + 1 : 0;   /* dubt3ch: the sub on the chord's root */
        tr->mute = 0;
        if (FLT[k][t][0]) {                     /* FILTER and LFO 1 where the genre wants them */
            const uint8_t *f = FLT[k][t];
            tr->fcut = f[0];
            tr->fres = f[1];
            tr->fmode = f[2];
            tr->fenv = (int8_t)f[3];
            tr->lfo[0].rate = f[4];
            tr->lfo[0].depth = (int8_t)f[5];
            tr->lfo[0].target = f[6];
            tr->lfo[0].shape = 0;
        }
    }
}
