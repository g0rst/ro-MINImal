/* SPDX-License-Identifier: MIT
 * ro:MINImal, style neur0funk (HOME held 2 s in schr4nz): neurofunk, the dark, technical drum & bass from techstep
 * on (Ed Rush & Optical, Noisia). Included by romi.c after psy_gen.inc (ROMI_SUOMI 1: it plays memetek's kick and
 * hats and two voices of its own from tek_voices.inc: the reese and the snare).
 *
 * What the guides agree on, and what is built from it: about 174 BPM (drum & bass sits at 170 to 176); the two-step,
 * a kick on the one, a snare on two and four, the second kick pushed to the "and" of three (in neuro often to the
 * last sixteenth before three); quiet ghost snares around the main hits; the snare pitched up; hats on the eighths,
 * a few sixteenths. The bass a reese: two saws detuned against each other, distorted, then filtered, a notch and a
 * low-pass that move, and the sub kept apart as a clean sine; it plays short, syncopated phrases on the root with a
 * minor sixth and a fifth for the menace, the kick ducking it.
 *
 *   track   0 KICK    memetek's kick, tight: the two-step (or neuro's kick before three)
 *           1 REESE   the reese (tek_voices.inc) with its sub: one of four syncopated phrases, root, b6, 5, b3, octave
 *           2 HAT     memetek's hats: the off-beat eighths, sixteenths now and then, an open one at the bar's end
 *           3 SNARE   a snare of its own (tek_voices.inc): two and four, accented; ghosts around them
 *           4 STAB    STAB: minor chords, sparse (the engine's rules)      5 RISER  NOISE: a riser over a bar, muted
 * 174 BPM, F minor. */

static void neu_gen(romi_track_t *tr, int t, uint32_t d)
{
    uint32_t i;
    switch (t) {
    case ROMI_KICK: {                           /* the two-step, or a variant */
        static const uint16_t KF[4] = {
            0x0401u,                            /* x.........x.....  the two-step: 1 and the "and" of 3 */
            0x0081u,                            /* x......x........  neuro: the last sixteenth before 3 */
            0x0405u,                            /* x.x.......x.....  a push up front */
            0x0C01u,                            /* x.........xx....  the double on 3 */
        };
        int key = kick_in_key(tr, 0);
        uint16_t m = KF[d < 1 ? 0 : urand(4)];
        tr->len = 16;
        for (i = 0; i < 16; i++)
            if (m >> i & 1u)
                set_step(tr, i, i == 0, 0, key);
        break;
    }
    case ROMI_SUB: {                            /* REESE: 0 rest; 1 root, 2 the b3, 3 the fifth, 4 the b6, 5 the
                                                 * octave; 9 the root, accented */
        static const uint8_t LN[4][16] = {
            {9, 0, 0, 1, 0, 0, 1, 0, 0, 0, 4, 0, 0, 3, 0, 0},   /* stabs with the kicks, the b6 and the fifth */
            {9, 0, 5, 0, 0, 0, 1, 1, 0, 0, 2, 0, 0, 0, 4, 1},   /* the octave flicks, the b3 (off the snares) */
            {9, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 4, 0, 0, 3, 0},   /* long, rolling */
            {9, 1, 0, 9, 0, 0, 1, 0, 0, 0, 1, 1, 0, 0, 2, 0},   /* stuttering */
        };
        static const int8_t DG[6] = {0, 0, 2, 4, 5, 7};
        const uint8_t *l = LN[d < 1 ? 0 : urand(4)];
        tr->len = 16;
        for (i = 0; i < 16; i++)
            if (l[i])
                set_step(tr, i, l[i] == 9u, 0, scale_note(DG[l[i] == 9u ? 1 : l[i]]));
        break;
    }
    case ROMI_HAT:                              /* the eighths through (drum & bass's top), a sixteenth into the
                                                 * snares, the last eighth open now and then */
        tr->len = 16;
        for (i = 0; i < 16; i += 2)
            set_step(tr, i, i == 14u && urand(3) == 0, 0, 0);
        for (i = 3; i < 16; i += 8)
            if (urand(2) == 0)
                set_step(tr, i, 0, d > 0 ? 2 : 0, 0);
        if (urand(2) == 0)
            set_step(tr, 15, 0, 2, 0);
        break;
    case ROMI_PERC: {                           /* SNARE: two and four; ghosts */
        static const uint8_t GH[5] = {7, 9, 11, 14, 15};
        tr->len = 16;
        set_step(tr, 4, 1, 0, 0);
        set_step(tr, 12, 1, 0, 0);
        for (i = 0; i < 5; i++)
            if (urand(d < 1 ? 4 : 2) == 0)
                set_step(tr, GH[i], 0, d > 0 ? 2 : 0, 0);   /* quiet: unaccented */
        break;
    }
    default:
        break;
    }
}

/* neur0funk's sound at the start: the kick tight, the reese moving, the hats crisp, the snare up front */
static void neu_defaults(romi_pattern_t *p)
{
    static const uint8_t DEF[4][9] = {
        /* p0   p1   p2   p3 level pan  dly  rev  q1 */
        {  44,  68,  80,  40, 110,  64,   0,   0,  60},   /* KICK: TUNE DECAY (0.4 s) SWEEP (x8) DRIVE (q1 CLICK) */
        {  40,  80,  80,  96, 100,  64,   0,   0,  50},   /* REESE: VOWEL (about O) MOVE DIRT DECAY (q1 DETUNE) */
        { 100,  92,  40,  50,  98,  80,   0,  12,   0},   /* HAT: DECAY (60 ms) TONE METAL (more noise) OPEN (q1 CHIP) */
        {  90,  33,  90,  70, 104,  64,   0,  34,  60},   /* SNARE: DECAY (the tail longer) TONE (190 Hz) SNAP CRACK
                                                         * (q1 CLICK: the body's punch) */
    };
    static const uint8_t SC[4] = {0, 120, 40, 0};
    int t, i;
    for (t = 0; t < 4; t++) {
        romi_track_t *tr = &p->tr[t];
        for (i = 0; i < 4; i++)
            tr->p[i] = DEF[t][i];
        tr->level = DEF[t][4];
        tr->pan = DEF[t][5];
        tr->dly = DEF[t][6];
        tr->rev = DEF[t][7];
        tr->q[0] = 24;
        tr->q[1] = DEF[t][8];
        tr->q[2] = t == ROMI_KICK ? 105 : 0;    /* KICK: SNAP (the drop in 33 ms) */
        tr->q[3] = 0;
        tr->glide = 0;
        tr->follow = 0;
        tr->sc = SC[t];
    }
}

/* tracks 5 and 6: the stab (STAB: minor chords, dark, sparse) plays; the riser (NOISE over a bar) comes in by hand */
static void neu_engines(romi_pattern_t *p)
{
    romi_track_t *s = &p->tr[ROMI_STAB], *n = &p->tr[ROMI_CLICK];
    s->p[1] = 44;                               /* BRIGHT: dark */
    s->level = 52;
    s->dly = 46;
    s->rev = 40;
    n->p[0] = NLEN_V(5);                        /* a bar */
    n->p[1] = 110;                              /* rising */
    n->p[2] = 70;
    n->p[3] = 60;
    n->q[1] = 127;                              /* swelling to the end */
    n->level = 58;
    n->rev = 50;
    n->mute = 1;
}
