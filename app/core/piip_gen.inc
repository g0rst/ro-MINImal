/* SPDX-License-Identifier: MIT
 * PIIP's generator, for track 5 or 6 when it plays the engine PIIP (8-BIT), in either style: a melody by the book.
 * A bar in two halves, question and answer, on the same rhythm: the answer repeats the question's motif and closes
 * it. The line moves mostly by steps; on the strong beats it lands on a tone of the chord that sounds there (the
 * stab's, or a minor key's i - VI - VII - i when no stab plays); the question ends open (on the fifth or the second),
 * the answer comes home (to the root, now and then the third). In suom1saundi it leaves room where the acid plays.
 * Included by romi.c ahead of gen_track(). */

/* the harmony at a step: the degree (0..6) of the stab chord sounding there, or i - VI - VII - i over the bar */
static int harmony_at(uint32_t i, uint32_t len)
{
    static const int8_t FALL[4] = {0, 5, 6, 0};
    int k;
    if (R.prj.style >= 2 && R.prj.style != 6)
        return 0;                       /* FRE3tek, schr4nz: one chord, the drone of the kick */
    for (k = ROMI_STAB; k < ROMI_TRACKS; k++) {
        const romi_track_t *st = &EDT->tr[k];
        uint32_t sl = st->len ? st->len : 1u, j;
        if (st->engine != ROMI_ENG_STAB)
            continue;
        for (j = 0; j < sl; j++) {      /* its last hit at or before the step */
            uint32_t p = (i % sl + sl - j) % sl;
            if (st->step[p].flags & ROMI_ST_ON) {
                int d;
                if (note_degree(st->step[p].note, &d))
                    return (d % 7 + 7) % 7;
                break;
            }
        }
    }
    return FALL[(i * 4u / (len ? len : 16u)) & 3u];
}

/* the degree nearest d whose place over h is one of the mask's (bit k: k degrees over h, 0..6) */
static int nearest_deg(int d, int h, uint32_t mask)
{
    int k;
    for (k = 0; k <= 3; k++) {
        if (mask >> (((d - k - h) % 7 + 7) % 7) & 1u)
            return d - k;
        if (mask >> (((d + k - h) % 7 + 7) % 7) & 1u)
            return d + k;
    }
    return d;
}

static void piip_gen(romi_track_t *tr, int t)
{
    /* rhythms for a half bar, bit k on step k: the sparse ones for ro:MINImal's sparse grooves */
    static const uint8_t RH[3][4] = {{73, 89, 101, 209}, {53, 43, 89, 101}, {173, 85, 43, 209}};
    static const int8_t MOVE[8] = {-1, -1, 1, 1, 1, -2, 2, 0};
    const romi_track_t *acid = &EDT->tr[ROMI_PERC];
    uint32_t i, half, m, nh = 0, alen = acid->len ? acid->len : 1u, pos[8];
    uint32_t rh = RH[R.density > 2 ? 2 : R.density][urand(4)];
    int q[8], d, prev = 0, oct = urand(3) == 0 ? 7 : 0;
    (void)t;
    tr->len = 16;
    for (i = 0; i < 8; i++)
        if (rh >> i & 1u)
            pos[nh++] = i;
    d = nearest_deg(urand(2) ? 2 : 0, harmony_at(0, 16), 0x15u);   /* starts on a chord tone */
    for (half = 0; half < 2; half++)
        for (m = 0; m < nh; m++) {
            uint32_t s = half * 8u + pos[m];
            int last = m + 1 == nh, h = harmony_at(s, 16);
            if (half == 0 && m == 0) {
                /* the opening tone, as chosen */
            } else if (last) {          /* the cadence: open, or home */
                d = half == 0 ? nearest_deg(d, 0, urand(3) ? 0x10u : 0x02u)        /* the fifth (or the second) */
                              : nearest_deg(d, 0, urand(4) ? 0x01u : 0x04u);       /* the root (or the third) */
            } else if (half == 1 && urand(4)) {
                d = q[m];               /* the answer repeats the question */
            } else {
                d += MOVE[urand(8)];
                if ((s & 3u) == 0u)     /* a strong beat: a tone of the chord there */
                    d = nearest_deg(d, h, 0x15u);
            }
            if (d < -2)
                d += 2;
            if (d > 9)
                d -= 2;
            if (half == 0)
                q[m] = d;
            if (STYLE && !last && m && (acid->step[s % alen].flags & ROMI_ST_ON) && urand(2)) {
                tr->step[s].flags = 0;  /* call and response with the acid */
                continue;
            }
            set_step(tr, s, m == 0, m == 0 || last ? 0 : (urand(6) == 0 ? 2 : 0), scale_note(d + oct));
            if ((half || m) && (d - prev == 1 || prev - d == 1) && urand(5) == 0)
                tr->slide |= (uint16_t)(1u << s);   /* a step slides now and then */
            prev = d;
        }
}

/* VOX's rules: vocal chops, as each genre uses them, on the chord's tones, each chop its own vowel (a lock on
 * VOWEL: the chops say something, not the same "a" four times). One of four figures, picked each time:
 *   WORDS    single syllables on the style's places (ro:MINImal a word or two off the beat; suom1saundi three or
 *            four, syncopated; FRE3tek and schr4nz a shout on the off-beat; psydub one or two long chants;
 *            neur0funk chops before the snares)
 *   STUTTER  a syllable twice on neighbouring sixteenths ("ta-ta"), the second quieter
 *   RUN      three syllables in a row that slide into each other ("ya-o-i"), on one breath
 *   ANSWER   a syllable in the first half bar, answered in the second a sixteenth later and on another tone */
static void vox_lock_vowel(romi_track_t *tr, uint32_t s, int v)   /* VOWEL for this chop: 0 U .. 4 I */
{
    tr->step[s].lock[0] = (uint8_t)(1 + (v < 0 ? 0 : v > 4 ? 4 : v) * 31);
}
static void vox_gen(romi_track_t *tr)
{
    static const uint8_t POS[6][6] = {          /* candidate steps, the first ones likeliest */
        {6, 14, 3, 11, 10, 7},
        {3, 6, 10, 13, 14, 7},
        {6, 14, 2, 10, 7, 15},
        {6, 14, 7, 15, 2, 10},
        {2, 10, 6, 14, 3, 11},
        {3, 11, 6, 14, 9, 15},
    };
    static const uint8_t N[6][2] = {{2, 3}, {3, 4}, {1, 2}, {1, 2}, {1, 2}, {2, 3}};
    static const int8_t DEG[6] = {0, 0, 2, 4, 4, 7};   /* the root, the third, the fifth, the octave */
    static const uint8_t FIG_W[6][4] = {        /* how likely each figure is, per style: WORDS STUTTER RUN ANSWER */
        {4, 2, 1, 3}, {3, 2, 3, 2}, {3, 4, 1, 1}, {3, 4, 0, 2}, {4, 0, 3, 2}, {3, 4, 2, 2}};
    int st = STYLE > 5 ? 0 : STYLE, i, used = 0, fig = 0, w = 0, r, v0 = (int)urand(5);
    for (i = 0; i < 4; i++)
        w += FIG_W[st][i];
    r = (int)urand((uint32_t)w);
    while (r >= FIG_W[st][fig])
        r -= FIG_W[st][fig++];
    tr->len = 16;
    tr->slide = 0;
    if (fig == 1) {                             /* STUTTER: a syllable twice, then once more somewhere */
        uint32_t s = POS[st][urand(2)] & 14u;
        int d = nearest_deg(DEG[urand(6)], harmony_at(s, 16), 0x15u);
        set_step(tr, s, 1, 0, scale_note(d));
        set_step(tr, s + 1u, 0, 0, scale_note(d));
        vox_lock_vowel(tr, s, v0);
        vox_lock_vowel(tr, s + 1u, v0);
        s = (s + 8u) & 15u;
        set_step(tr, s, 0, 2, scale_note(nearest_deg(DEG[urand(6)], harmony_at(s, 16), 0x15u)));
        vox_lock_vowel(tr, s, (v0 + 2) % 5);
        return;
    }
    if (fig == 2) {                             /* RUN: three in a row, sliding, the vowel moving on */
        uint32_t s = POS[st][urand(3)] > 13u ? 12u : POS[st][urand(3)], k;
        int d = nearest_deg(0, harmony_at(s, 16), 0x15u);
        for (k = 0; k < 3; k++) {
            set_step(tr, s + k, k == 0, 0, scale_note(d));
            vox_lock_vowel(tr, s + k, v0 + (int)k);
            if (k)
                tr->slide |= (uint16_t)(1u << (s + k));
            d = nearest_deg(d + (urand(2) ? 1 : 2), harmony_at(s + k + 1u, 16), 0x15u);
        }
        return;
    }
    if (fig == 3) {                             /* ANSWER: a question, the answer a sixteenth later, elsewhere */
        uint32_t s = POS[st][urand(2)] % 8u;
        int d = nearest_deg(DEG[urand(6)], harmony_at(s, 16), 0x15u);
        set_step(tr, s, 1, 0, scale_note(d));
        vox_lock_vowel(tr, s, v0);
        d = nearest_deg(d + (urand(2) ? 2 : -2), harmony_at(s + 9u, 16), 0x15u);
        set_step(tr, (s + 9u) & 15u, 0, 0, scale_note(d));
        vox_lock_vowel(tr, (s + 9u) & 15u, (v0 + 3) % 5);
        return;
    }
    {                                           /* WORDS */
        int n = N[st][0] + (int)urand((uint32_t)(N[st][1] - N[st][0] + 1));
        for (i = 0; i < 6 && used < n; i++)
            if (urand(4) != 0) {
                uint32_t s = POS[st][i];
                int h = harmony_at(s, 16), d = nearest_deg(DEG[urand(6)], h, 0x15u);
                set_step(tr, s, used == 0, 0, scale_note(d));
                vox_lock_vowel(tr, s, (int)urand(5));
                used++;
            }
        if (!used)
            set_step(tr, POS[st][0], 1, 0, 0);
    }
}
