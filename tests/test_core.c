/* SPDX-License-Identifier: MIT
 * Host tests for the ro:MINImal core: tests/run_tests.sh builds and runs this. It also writes a WAV of the factory
 * groove and the screen as PPM images into the directory given as argv[1]. */
#define _POSIX_C_SOURCE 200112L   /* (alarm: a hung show fails the test instead of hanging it) */
#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "romi.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int32_t blk[2 * 128];
static uint32_t now_ms;
static uint32_t held_b, held_k;

static uint32_t last_dirty;                 /* the strips the last frame drew */
static void frame(const int32_t *enc)       /* one UI frame, 16 ms of audio: the panel in, the picture out (as app.c) */
{
    static const int32_t none[ROMI_NE];
    int i;
    romi_input(held_b, held_k, enc ? enc : none, now_ms);
    last_dirty = romi_dirty();
    for (i = 0; i < 6; i++)
        romi_render(blk, 128, 4096);
    now_ms += 17;
}
static void tap_button(int b) { held_b |= 1u << b; frame(0); held_b &= ~(1u << b); frame(0); }
static void tap_key(int k) { held_k |= 1u << k; frame(0); held_k &= ~(1u << k); frame(0); }
static void turn(int e, int d) { int32_t enc[ROMI_NE] = {0}; enc[e] = d; frame(enc); }

static void write_wav(const char *path, const int16_t *pcm, uint32_t frames)
{
    FILE *f = fopen(path, "wb");
    uint32_t n = frames * 4, v;
    uint16_t w;
    if (!f) return;
    fwrite("RIFF", 1, 4, f); v = 36 + n; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); w = 1; fwrite(&w, 2, 1, f); w = 2; fwrite(&w, 2, 1, f);
    v = ROMI_SR; fwrite(&v, 4, 1, f); v = ROMI_SR * 4; fwrite(&v, 4, 1, f); w = 4; fwrite(&w, 2, 1, f);
    w = 16; fwrite(&w, 2, 1, f); fwrite("data", 1, 4, f); fwrite(&n, 4, 1, f); fwrite(pcm, 4, frames, f);
    fclose(f);
}

static void write_screen(const char *path)
{
    static uint16_t px[ROMI_W * ROMI_STRIP_H];
    FILE *f = fopen(path, "wb");
    int s, i;
    if (!f) return;
    fprintf(f, "P6\n%d %d\n255\n", ROMI_W, ROMI_H);
    for (s = 0; s < ROMI_STRIPS; s++) {
        romi_draw(px, s);
        for (i = 0; i < ROMI_W * ROMI_STRIP_H; i++) {
            uint8_t rgb[3] = {(uint8_t)((px[i] >> 11) << 3), (uint8_t)((px[i] >> 5 & 63) << 2), (uint8_t)((px[i] & 31) << 3)};
            fwrite(rgb, 1, 3, f);
        }
    }
    fclose(f);
}

/* HOME held 0.6 s: the genres; a white key takes one (its show starts) */
static void pick_genre(int to)
{
    static const uint8_t WKS[10] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16};
    int k;
    held_b |= 1u << ROMI_B_HOME;
    for (k = 0; k < 40; k++) frame(0);
    held_b &= ~(1u << ROMI_B_HOME);
    frame(0);
    tap_key(WKS[to]);
}

/* the other of ro:MINImal and suom1saundi, after its show */
static void secret(void)
{
    int k;
    pick_genre(romi_project()->style ? 0 : 1);
    for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
}

/* render seconds of the playing groove: peak, RMS, a hash, NaN-free */
static uint32_t run(double seconds, int16_t *pcm, double *peak, double *rms)
{
    uint32_t frames = (uint32_t)(seconds * ROMI_SR) / 128 * 128, i, k, h = 2166136261u;
    double sum = 0, pk = 0;
    for (i = 0; i < frames; i += 128) {
        romi_render(blk, 128, 4096);
        for (k = 0; k < 256; k++) {
            double v = blk[k] / 8388608.0;
            if (fabs(v) > pk) pk = fabs(v);
            sum += v * v;
            h = (h ^ (uint32_t)blk[k]) * 16777619u;
            if (pcm) pcm[2 * i + k] = (int16_t)(blk[k] >> 8);
        }
    }
    if (peak) *peak = pk;
    if (rms) *rms = sqrt(sum / (frames * 2.0));
    return h;
}

int main(int argc, char **argv)
{
    const char *out = argc > 1 ? argv[1] : ".";
    char path[512];
    double peak, rms;
    uint32_t h1, h2, n;
    static int16_t pcm[2 * ROMI_SR * 20];
    int i, v;

    /* silence until PLAY; then sound, bounded, deterministic for a seed */
    romi_init(1234);
    run(0.5, 0, &peak, &rms);
    CHECK(peak == 0.0, "sound before PLAY: peak %f", peak);
    tap_button(ROMI_B_PLAY);
    CHECK(romi_state(ROMI_Q_PLAYING) == 1, "PLAY did not start");
    h1 = run(15.2, pcm, &peak, &rms);
    printf("groove: peak %.3f rms %.3f hash %08x\n", peak, rms, h1);
    CHECK(peak > 0.3 && peak <= 1.0, "peak %f", peak);
    CHECK(rms > 0.03 && rms < 0.5, "rms %f", rms);
    snprintf(path, sizeof path, "%s/groove.wav", out);
    write_wav(path, pcm, (uint32_t)(15.2 * ROMI_SR) / 128 * 128);
    snprintf(path, sizeof path, "%s/screen-groove.ppm", out);
    write_screen(path);

    romi_init(1234);
    now_ms = 0;
    tap_button(ROMI_B_PLAY);
    h2 = run(15.2, 0, 0, 0);
    CHECK(h1 == h2, "same seed, different audio: %08x %08x", h1, h2);
    romi_init(99);
    tap_button(ROMI_B_PLAY);
    CHECK(run(15.2, 0, 0, 0) != h1, "another seed, the same audio");

    /* the clock: 126 BPM is 8.4 sixteenths a second; MIDI clock 6 a sixteenth */
    romi_init(5);
    tap_button(ROMI_B_PLAY);
    while (romi_midi_rt_pop() >= 0) {}
    v = romi_state(ROMI_Q_GSTEP);
    run(10.0, 0, 0, 0);
    v = romi_state(ROMI_Q_GSTEP) - v;
    CHECK(v >= 83 && v <= 85, "steps in 10 s at 126 BPM: %d", v);
    for (n = 0; romi_midi_rt_pop() >= 0;) n++;
    CHECK(n > 0, "no MIDI clock");
    tap_button(ROMI_B_PLAY);
    CHECK(romi_state(ROMI_Q_PLAYING) == 0, "PLAY did not stop");
    run(6.0, 0, 0, 0);
    run(0.5, 0, &peak, 0);
    CHECK(peak < 0.01, "tails after stop: %f", peak);

    /* steps: a white key toggles; hold and turn edits without toggling; ALGO sets the length (polymetre) */
    romi_init(7);
    tap_key(1 + 2 * 3 > 0 ? 8 : 8);                 /* black key 3 (key 8): the PERC track */
    CHECK(romi_state(ROMI_Q_TRACK) == ROMI_PERC, "track %d", romi_state(ROMI_Q_TRACK));
    tap_key(15);                                    /* black key 6: clear */
    CHECK(romi_state(ROMI_Q_STEPS_ON) == 0, "clear left %d steps", romi_state(ROMI_Q_STEPS_ON));
    turn(ROMI_E_ALGO, 16);
    turn(ROMI_E_ALGO, -9);
    CHECK(romi_state(ROMI_Q_LEN) == 7, "len %d", romi_state(ROMI_Q_LEN));
    tap_key(0);
    tap_key(4);
    CHECK(romi_state(ROMI_Q_STEPS_ON) == 2, "steps on %d", romi_state(ROMI_Q_STEPS_ON));
    held_k = 1u << 4; frame(0);                     /* hold step 3, turn K1: the note; no toggle on release */
    turn(ROMI_E_K1, 5);
    held_k = 0; frame(0); frame(0);
    CHECK(romi_state(ROMI_Q_STEPS_ON) == 2, "an edited step toggled: %d", romi_state(ROMI_Q_STEPS_ON));
    CHECK(romi_project()->pat[0].tr[ROMI_PERC].step[2].note == 5, "note %d", romi_project()->pat[0].tr[ROMI_PERC].step[2].note);
    tap_key(26);                                    /* step 16 is beyond the loop: nothing */
    CHECK(romi_state(ROMI_Q_STEPS_ON) == 2, "a step beyond the length was set");
    tap_button(ROMI_B_PLAY);
    for (i = 0; i < 400; i++) {                     /* the playhead never leaves the loop */
        run(0.01, 0, 0, 0);
        CHECK(romi_state(ROMI_Q_POS) < 7, "pos %d in a loop of 7", romi_state(ROMI_Q_POS));
    }
    tap_button(ROMI_B_PLAY);
    tap_key(25);                                    /* black key 10: undo (the last kept: before the clear) */

    /* pages, tempo, mute, generate */
    CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_HOME, "the start page: %d", romi_state(ROMI_Q_PAGE));
    turn(ROMI_E_K1, -6);
    CHECK(romi_state(ROMI_Q_BPM) == 120, "bpm %d", romi_state(ROMI_Q_BPM));
    tap_button(ROMI_B_FX);
    CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_FX, "page %d", romi_state(ROMI_Q_PAGE));
    tap_button(ROMI_B_SEL);
    CHECK(romi_state(ROMI_Q_MUTE) == 1, "mute");
    tap_button(ROMI_B_SEL);
    CHECK(romi_state(ROMI_Q_MUTE) == 0, "unmute");
    tap_key(22);                                    /* NEW: the track */
    CHECK(romi_state(ROMI_Q_STEPS_ON) > 0, "generate made nothing");
    snprintf(path, sizeof path, "%s/screen-fx.ppm", out);
    write_screen(path);
    held_k = 1u << 0; frame(0);
    snprintf(path, sizeof path, "%s/screen-step.ppm", out);
    write_screen(path);
    held_k = 0; frame(0);
    tap_key(0);                                     /* (put step 1 back as it was) */

    /* the store: settings and each pattern packed on their own; a damaged or short object refused, the others
     * load; all of it loads back the same; SAVE asks only for what changed */
    CHECK(romi_state(ROMI_Q_UNSAVED) == 1, "not marked unsaved");
    tap_button(ROMI_B_SAVE);
    {
        static uint8_t obj[ROMI_NOBJ][ROMI_OBJ_MAX], again[ROMI_OBJ_MAX];
        uint32_t len[ROMI_NOBJ], m;
        int k;
        m = romi_save_wanted();
        CHECK(m == 3u && romi_save_wanted() == 0, "first save: mask %x (the settings and A only)", m);
        for (k = 0; k < ROMI_NOBJ; k++) {
            len[k] = romi_store_get(k, obj[k], sizeof obj[k]);
            CHECK(len[k] > 0 && len[k] <= ROMI_OBJ_MAX && len[k] <= 3840, "object %d: %u bytes", k, len[k]);
            romi_store_saved(k);
        }
        printf("store: settings %u bytes, patterns %u %u %u %u bytes\n", len[0], len[1], len[2], len[3], len[4]);
        tap_button(ROMI_B_SAVE);
        CHECK(romi_save_wanted() == 0, "nothing changed, yet something to save");
        turn(ROMI_E_ALGO, -1);                      /* a change in pattern A only */
        tap_button(ROMI_B_SAVE);
        m = romi_save_wanted();
        CHECK(m == 1u << 1, "one change in A: mask %x", m);
        turn(ROMI_E_ALGO, 1);                       /* back as saved */
        romi_init(31337);
        obj[2][20] ^= 1;                            /* pattern B damaged */
        CHECK(romi_store_set(2, obj[2], len[2]) != 0, "a damaged pattern loaded");
        obj[2][20] ^= 1;
        CHECK(romi_store_set(1, obj[1], len[1] - 1) != 0, "a short pattern loaded");
        CHECK(romi_store_set(2, obj[1], len[1]) != 0, "pattern A loaded as B");
        for (k = 0; k < ROMI_NOBJ; k++)
            CHECK(romi_store_set(k, obj[k], len[k]) == 0, "object %d did not load", k);
        CHECK(romi_state(ROMI_Q_BPM) == 120, "bpm after load %d", romi_state(ROMI_Q_BPM));
        for (k = 0; k < ROMI_NOBJ; k++)
            CHECK(romi_store_get(k, again, sizeof again) == len[k] && !memcmp(obj[k], again, len[k]),
                  "object %d: load and save differ", k);
        tap_button(ROMI_B_SAVE);
        CHECK(romi_save_wanted() == 0, "just loaded, yet something to save");
    }

    /* the packed limits: shift and note at their ends, locks up to 32 a pattern and no more */
    romi_init(41);
    {
        static uint8_t obj[ROMI_OBJ_MAX];
        romi_track_t *tr = &romi_project()->pat[0].tr[ROMI_PERC];
        uint32_t n;
        int k, t2, got = 0;
        tr->step[3].flags = 0x80 | 0x40 | 0x02; tr->step[3].shift = -7; tr->step[3].note = -32; tr->step[3].chance = 37;
        tr->step[4].flags = 0x80; tr->step[4].shift = 7; tr->step[4].note = 31;
        n = romi_store_get(1, obj, sizeof obj);
        romi_init(42);
        CHECK(romi_store_set(1, obj, n) == 0, "limits: did not load");
        tr = &romi_project()->pat[0].tr[ROMI_PERC];
        CHECK(tr->step[3].flags == 0xC2 && tr->step[3].chance == 37 && tr->step[3].shift == -7 && tr->step[3].note == -32 &&
              tr->step[4].shift == 7 && tr->step[4].note == 31, "limits: %02x %d %d / %d %d", tr->step[3].flags,
              tr->step[3].shift, tr->step[3].note, tr->step[4].shift, tr->step[4].note);
        tap_button(ROMI_B_EDIT);                    /* 32 locks by hand: the kick's 16 steps, two knobs each */
        for (k = 0; k < 16; k++) {
            int wk[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
            held_k = 1u << wk[k]; frame(0);
            turn(ROMI_E_K1, 1);
            turn(ROMI_E_K2, 1);
            held_k = 0; frame(0); frame(0);
        }
        for (t2 = 0; t2 < ROMI_TRACKS; t2++)
            for (k = 0; k < ROMI_STEPS; k++)
                for (i = 0; i < 4; i++)
                    got += romi_project()->pat[0].tr[t2].step[k].lock[i] != 0;
        CHECK(got == 32, "locks set: %d", got);
        held_k = 1u << 0; frame(0);
        turn(ROMI_E_K3, 1);                         /* the 33rd: refused */
        held_k = 0; frame(0); frame(0);
        CHECK(romi_project()->pat[0].tr[0].step[0].lock[2] == 0, "a 33rd lock was set");
        held_k = 1u << 0; frame(0);
        turn(ROMI_E_K1, 2);                         /* an existing lock still turns */
        held_k = 0; frame(0); frame(0);
        n = romi_store_get(1, obj, sizeof obj);
        romi_init(43);
        CHECK(romi_store_set(1, obj, n) == 0 && n <= ROMI_OBJ_MAX, "32 locks: did not load (%u bytes)", n);
        for (got = 0, k = 0; k < ROMI_STEPS; k++)
            for (i = 0; i < 4; i++)
                got += romi_project()->pat[0].tr[0].step[k].lock[i] != 0;
        CHECK(got == 32, "locks after load: %d", got);
        printf("store: a pattern with 32 locks, %u bytes\n", n);
    }

    /* every generated groove of many seeds plays without clipping hard or going silent */
    for (i = 0; i < 40; i++) {
        romi_init(1000u + (uint32_t)i * 7919u);
        tap_button(ROMI_B_PLAY);
        run(4.0, 0, &peak, &rms);
        CHECK(peak > 0.2 && peak <= 1.0 && rms > 0.02, "seed %d: peak %f rms %f", i, peak, rms);
    }

    /* K4 on a held step: the ratchet; LFO held: solo; CHAIN walks the patterns every four bars */
    romi_init(11);
    held_k = 1u << 0; frame(0);
    turn(ROMI_E_K4, 2);
    held_k = 0; frame(0); frame(0);
    CHECK(ROMI_ST_RATCH(romi_project()->pat[0].tr[0].step[0].flags) == 3, "ratchet %u",
          ROMI_ST_RATCH(romi_project()->pat[0].tr[0].step[0].flags));
    held_b = 1u << ROMI_B_SEL;
    for (i = 0; i < 40; i++) frame(0);
    held_b = 0; frame(0);
    CHECK(romi_state(ROMI_Q_SOLO) == 0 && romi_state(ROMI_Q_MUTE) == 0, "solo %d mute %d", romi_state(ROMI_Q_SOLO), romi_state(ROMI_Q_MUTE));
    tap_button(ROMI_B_PLAY);
    run(4.0, 0, &peak, &rms);
    CHECK(peak > 0.2, "the solo kick is silent: %f", peak);
    held_b = 1u << ROMI_B_SEL;
    for (i = 0; i < 40; i++) frame(0);
    held_b = 0; frame(0);
    CHECK(romi_state(ROMI_Q_SOLO) == -1, "solo off: %d", romi_state(ROMI_Q_SOLO));
    tap_button(ROMI_B_PLAY);
    romi_project()->chain = 2;
    tap_button(ROMI_B_PLAY);
    run(64 * 15.0 / 126 + 0.3, 0, 0, 0);
    CHECK(romi_state(ROMI_Q_PATTERN) == 1, "chain after 4 bars: pattern %d", romi_state(ROMI_Q_PATTERN));
    run(2 * 64 * 15.0 / 126, 0, 0, 0);
    CHECK(romi_state(ROMI_Q_PATTERN) == 0, "chain after 12 bars: pattern %d", romi_state(ROMI_Q_PATTERN));

    /* SEQ: the EUCLID page spreads hits over the loop; UNDO brings the steps back */
    romi_init(21);
    tap_key(8);                                     /* PERC */
    v = romi_state(ROMI_Q_STEPS_ON);
    tap_button(ROMI_B_SEQ);
    CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_EUCLID, "SEQ: page %d", romi_state(ROMI_Q_PAGE));
    turn(ROMI_E_ALGO, 16);
    turn(ROMI_E_K1, -16);
    CHECK(romi_state(ROMI_Q_STEPS_ON) == 0, "0 hits: %d steps", romi_state(ROMI_Q_STEPS_ON));
    turn(ROMI_E_K1, 5);
    CHECK(romi_state(ROMI_Q_STEPS_ON) == 5, "5 hits: %d steps", romi_state(ROMI_Q_STEPS_ON));
    {
        const romi_track_t *tr = &romi_project()->pat[0].tr[ROMI_PERC];
        int gaps = 0, last = -1, lo = 99, hi = 0;
        for (i = 0; i < 32; i++)
            if (tr->step[i % 16].flags & ROMI_ST_ON) {
                if (last >= 0) { int g = i - last; if (g < lo) lo = g; if (g > hi) hi = g; gaps++; }
                last = i;
            }
        CHECK(gaps && hi - lo <= 1 && (tr->step[0].flags & ROMI_ST_ON), "5 in 16 uneven: gaps %d..%d", lo, hi);
        turn(ROMI_E_K2, 2);
        CHECK(!(tr->step[0].flags & ROMI_ST_ON) && (tr->step[2].flags & ROMI_ST_ON), "rotate by 2");
        turn(ROMI_E_K3, -2);                        /* chance: stepless, 1 % a click */
        CHECK(tr->eu_prob == 98 && ROMI_CHANCE(&tr->step[2]) == 98, "EUCLID chance: %d, the step's %d", tr->eu_prob,
              ROMI_CHANCE(&tr->step[2]));
        { int k; for (k = 0; k < 15; k++) turn(ROMI_E_K3, -3); }   /* down to 53 */
        CHECK(tr->eu_prob == 53 && ROMI_CHANCE(&tr->step[2]) == 53, "EUCLID chance down: %d", tr->eu_prob);
        turn(ROMI_E_K4, 2);
        CHECK(ROMI_CHANCE(&tr->step[2]) == 53 && (tr->step[2].flags & ROMI_ST_ACC), "chance and accent: %d %02x", ROMI_CHANCE(&tr->step[2]), tr->step[2].flags);        {                                           /* ACCENT RANDOM: some hits, at least one, thrown anew */
            int k, na, all = 0, differ = 0;
            uint32_t prev = 0, cur;
            turn(ROMI_E_K1, 3);                     /* 8 hits */
            turn(ROMI_E_K4, 3);
            CHECK(tr->eu_acc == 5, "ACCENT RANDOM: %d", tr->eu_acc);
            for (k = 0; k < 30; k++) {
                turn(ROMI_E_K2, 1);
                for (na = 0, cur = 0, i = 0; i < 16; i++)
                    if ((tr->step[i].flags & ROMI_ST_ON) && (tr->step[i].flags & ROMI_ST_ACC)) { na++; cur |= 1u << ((i + 16 - tr->eu_rot) % 16); }
                CHECK(na >= 1, "RANDOM: no accent");
                all += na;
                differ += k && cur != prev;
                prev = cur;
            }
            CHECK(all > 30 * 8 / 6 && all < 30 * 8 / 2 && differ > 20, "RANDOM: %d accents of 240, %d changed", all, differ);
        }
    }
    tap_key(25);                                    /* UNDO */
    CHECK(romi_state(ROMI_Q_STEPS_ON) == v, "undo after euclid: %d, was %d", romi_state(ROMI_Q_STEPS_ON), v);

    /* SAVE tapped: a save */
    romi_init(22);
    romi_save_wanted();
    tap_button(ROMI_B_SAVE);
    CHECK(romi_save_wanted() != 0, "a tap on SAVE did not save");

    /* the sidechain: the muted kick still ducks the rest; a track with AMOUNT 0 is left alone */
    {
        double loud, ducked;
        for (v = 0; v < 2; v++) {
            romi_init(23);
            romi_project()->pat[0].tr[ROMI_KICK].mute = 1;
            romi_project()->pat[0].tr[ROMI_SUB].mute = 1;   /* (the sub ducks only a little) */
            romi_project()->drift = 0;
            romi_project()->duck = v ? 127 : 0;
            tap_button(ROMI_B_PLAY);
            run(8.0, 0, 0, v ? &ducked : &loud);
        }
        CHECK(ducked < loud * 0.96, "ghost sidechain: rms %f against %f", ducked, loud);
        tap_button(ROMI_B_FX);
        tap_button(ROMI_B_FX);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SC, "FX twice: page %d", romi_state(ROMI_Q_PAGE));
    }

    /* microtiming: a step held, SELECT nudges it; it sounds that much early or late */
    for (v = -7; v <= 7; v += 7) {
        static const int32_t none[ROMI_NE];
        int t, first = -1;
        romi_init(24);
        for (t = 0; t < ROMI_TRACKS; t++)
            for (i = 0; i < ROMI_STEPS; i++)
                romi_project()->pat[0].tr[t].step[i].flags = 0;
        tap_key(7);                                 /* step 5 of the kick, set */
        if (v) {                                    /* (held without a turn, the release would toggle it) */
            held_k = 1u << 7; frame(0);
            turn(ROMI_E_SELECT, v);
            held_k = 0; frame(0); frame(0);
        }
        CHECK(romi_project()->pat[0].tr[0].step[4].shift == v && romi_state(ROMI_Q_STEPS_ON) == 1 &&
              romi_state(ROMI_Q_TRACK) == 0, "shift %d: %d", v, romi_project()->pat[0].tr[0].step[4].shift);
        run(1.0, 0, 0, 0);
        romi_input(1u << ROMI_B_PLAY, 0, none, now_ms);
        run(1.0, pcm, 0, 0);
        romi_input(0, 0, none, now_ms);
        for (i = 0; i < ROMI_SR - 128 && first < 0; i++)
            if (abs(pcm[2 * i]) > 300) first = i;
        /* step 5 starts 4 sixteenths in: 21000 samples at 126 BPM; a full shift is half a sixteenth, 2625 */
        CHECK(abs(first - (21000 + v * 2625 / 8)) < 200, "shift %d: the kick at sample %d", v, first);
    }

    /* locks: a step held on the sound page gets its own value; the track's stays; SEL makes the step plain */
    romi_init(25);
    tap_button(ROMI_B_EDIT);
    v = romi_project()->pat[0].tr[0].p[0];
    held_k = 1u << 0; frame(0);
    turn(ROMI_E_K1, 3);
    CHECK(romi_project()->pat[0].tr[0].step[0].lock[0] == v + 12 + 1 && romi_project()->pat[0].tr[0].p[0] == v,
          "lock %d, track %d (was %d)", romi_project()->pat[0].tr[0].step[0].lock[0], romi_project()->pat[0].tr[0].p[0], v);
    snprintf(path, sizeof path, "%s/screen-lock.ppm", out);
    write_screen(path);
    tap_button(ROMI_B_SEL);
    CHECK(romi_project()->pat[0].tr[0].step[0].lock[0] == 0, "SEL on a held step left its lock");
    held_k = 0; frame(0); frame(0);
    CHECK(romi_project()->pat[0].tr[0].step[0].flags & ROMI_ST_ON, "the step went off");
    {   /* a locked step sounds different from the same step without */
        uint32_t a, b;
        romi_init(26); romi_project()->drift = 0; tap_button(ROMI_B_PLAY); a = run(2.0, 0, 0, 0);
        romi_init(26); romi_project()->drift = 0; romi_project()->pat[0].tr[0].step[0].lock[1] = 128;
        tap_button(ROMI_B_PLAY); b = run(2.0, 0, 0, 0);
        CHECK(a != b, "a lock changed nothing");
    }

    /* LINK: a track's steps gated by another track's hits: with them, in their gaps, a step after them */
    for (v = 0; v < 3; v++) {
        int kick, hat, steps;
        romi_init(27);
        romi_project()->drift = 0;
        for (i = 0; i < ROMI_STEPS; i++) {
            romi_project()->pat[0].tr[ROMI_KICK].step[i].flags = (uint8_t)(i % 4 == 0 ? 0x80 : 0);
            romi_project()->pat[0].tr[ROMI_HAT].step[i].flags = 0x80;
            romi_project()->pat[0].tr[ROMI_KICK].step[i].chance = romi_project()->pat[0].tr[ROMI_HAT].step[i].chance = 0;
            romi_project()->pat[0].tr[ROMI_KICK].step[i].cond = romi_project()->pat[0].tr[ROMI_HAT].step[i].cond = 0;
        }
        romi_project()->pat[0].tr[ROMI_KICK].len = romi_project()->pat[0].tr[ROMI_HAT].len = 16;
        romi_project()->pat[0].tr[ROMI_KICK].mute = (uint8_t)(v == 1);   /* a muted source gates all the same */
        tap_key(5);                                 /* HAT */
        tap_button(ROMI_B_SEQ);
        tap_button(ROMI_B_SEQ);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_LINK, "SEQ twice: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K1, 1);
        if (v) turn(ROMI_E_K2, v);
        CHECK(romi_project()->pat[0].tr[ROMI_HAT].dep_src == 1 && romi_project()->pat[0].tr[ROMI_HAT].dep_mode == v,
              "link %d mode %d", romi_project()->pat[0].tr[ROMI_HAT].dep_src, romi_project()->pat[0].tr[ROMI_HAT].dep_mode);
        tap_button(ROMI_B_PLAY);
        run(64 * 15.0 / 126 + 0.05, 0, 0, 0);       /* four bars and a little: step 65 has begun */
        steps = romi_state(ROMI_Q_GSTEP);
        kick = romi_state(ROMI_Q_HITS + ROMI_KICK);
        hat = romi_state(ROMI_Q_HITS + ROMI_HAT);
        if (v == 0) CHECK(kick == 17 && hat == kick, "WITH: kick %d hat %d of %d steps", kick, hat, steps);
        if (v == 1) CHECK(kick == 0 && hat == steps - 17, "GAPS: kick %d hat %d of %d steps", kick, hat, steps);
        if (v == 2) CHECK(kick == 17 && hat == 16, "AFTER: kick %d hat %d of %d steps", kick, hat, steps);
    }

    /* the TIMING page: SELECT walks the hits, a key picks a step without toggling it; the first knob shifts that
     * step, the second the whole track; the track's choice and its steps stay */
    romi_init(28);
    {
        romi_track_t *tr = &romi_project()->pat[0].tr[ROMI_PERC];
        int on;
        for (i = 0; i < ROMI_STEPS; i++)
            tr->step[i].flags = (uint8_t)(i == 2 || i == 5 || i == 11 ? 0x80 : 0);
        tr->len = 16;
        tap_key(8);                                 /* PERC */
        tap_button(ROMI_B_SEQ); tap_button(ROMI_B_SEQ); tap_button(ROMI_B_SEQ);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_TIMING, "SEQ three times: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_SELECT, 1);
        CHECK(romi_state(ROMI_Q_CURSOR) == 2 && romi_state(ROMI_Q_TRACK) == ROMI_PERC, "cursor %d track %d",
              romi_state(ROMI_Q_CURSOR), romi_state(ROMI_Q_TRACK));
        turn(ROMI_E_K1, -3);
        turn(ROMI_E_SELECT, 2);
        CHECK(romi_state(ROMI_Q_CURSOR) == 11, "cursor %d", romi_state(ROMI_Q_CURSOR));
        turn(ROMI_E_K1, 5);
        turn(ROMI_E_SELECT, 1);                     /* round the end, to the first hit */
        CHECK(romi_state(ROMI_Q_CURSOR) == 2, "cursor wrapped to %d", romi_state(ROMI_Q_CURSOR));
        turn(ROMI_E_SELECT, -1);
        CHECK(romi_state(ROMI_Q_CURSOR) == 11, "cursor back to %d", romi_state(ROMI_Q_CURSOR));
        on = romi_state(ROMI_Q_STEPS_ON);
        tap_key(9);                                 /* the white key of step 6 */
        CHECK(romi_state(ROMI_Q_CURSOR) == 5 && romi_state(ROMI_Q_STEPS_ON) == on, "a key on the timing page: cursor %d, %d steps",
              romi_state(ROMI_Q_CURSOR), romi_state(ROMI_Q_STEPS_ON));
        turn(ROMI_E_K1, 20);
        turn(ROMI_E_K2, -2);
        CHECK(tr->step[2].shift == -3 && tr->step[11].shift == 5 && tr->step[5].shift == 7 && tr->tshift == -2,
              "shifts %d %d %d track %d", tr->step[2].shift, tr->step[11].shift, tr->step[5].shift, tr->tshift);
        snprintf(path, sizeof path, "%s/screen-timing.ppm", out);
        write_screen(path);
    }
    for (v = -8; v <= 8; v += 16) {                 /* the whole track early or late: heard */
        static const int32_t none[ROMI_NE];
        int t, first = -1;
        romi_init(29);
        for (t = 0; t < ROMI_TRACKS; t++)
            for (i = 0; i < ROMI_STEPS; i++)
                romi_project()->pat[0].tr[t].step[i].flags = (uint8_t)(t == 0 && i == 4 ? 0x80 : 0);
        romi_project()->pat[0].tr[0].tshift = (int8_t)v;
        romi_input(1u << ROMI_B_PLAY, 0, none, now_ms);
        run(1.0, pcm, 0, 0);
        romi_input(0, 0, none, now_ms);
        for (i = 0; i < ROMI_SR - 128 && first < 0; i++)
            if (abs(pcm[2 * i]) > 300) first = i;
        CHECK(abs(first - (21000 + v * 2625 / 8)) < 200, "track shift %d: the kick at sample %d", v, first);
    }

    /* the STAB generator: a phrase, not one tone. Over many seeds and all four scales: at least two hits, more than
     * one pitch, every note in the scale, in a playable register, and the phrases differ from seed to
     * seed */
    {
        static const uint8_t SC[4][7] = {{0, 2, 3, 5, 7, 8, 10}, {0, 2, 3, 5, 7, 9, 10}, {0, 1, 3, 5, 7, 8, 10},
                                         {0, 3, 5, 7, 10, 12, 15}};
        int seed, sc, one_tone = 0, total = 0, distinct_phrases = 0;
        uint32_t seen[64];
        int nseen = 0;
        for (sc = 0; sc < 4; sc++)
            for (seed = 0; seed < 60; seed++) {
                const romi_track_t *tr;
                int k, hits = 0, first = 99, lastn = 99, multi = 0, lastpos = -1;
                uint32_t h = 2166136261u;
                romi_init(5000u + (uint32_t)seed * 31u);
                romi_project()->scale = (uint8_t)sc;
                tap_key(10);                        /* STAB (black key 5) */
                tap_key(22);                        /* NEW: the track */
                tr = &romi_project()->pat[0].tr[ROMI_STAB];
                for (k = 0; k < tr->len; k++) {
                    int nt = tr->step[k].note, m = ((nt % 12) + 12) % 12, j, ok = 0;
                    if (!(tr->step[k].flags & ROMI_ST_ON))
                        continue;
                    hits++;
                    if (first == 99) first = nt;
                    if (nt != first) multi = 1;
                    lastn = nt;
                    lastpos = k;
                    h = (h ^ (uint32_t)(k * 64 + nt + 32)) * 16777619u;
                    for (j = 0; j < 7; j++)
                        ok |= SC[sc][j] % 12 == m;
                    CHECK(ok, "scale %d seed %d: note %d not in the scale", sc, seed, nt);
                    CHECK(nt >= -7 && nt <= 12, "scale %d seed %d: note %d out of the register", sc, seed, nt);
                }
                (void)lastpos;
                total++;
                CHECK(hits >= 2, "scale %d seed %d: %d hits", sc, seed, hits);
                if (!multi) one_tone++;
                (void)lastn;
                if (sc == 0) {
                    int j, dup = 0;
                    for (j = 0; j < nseen; j++) dup |= seen[j] == h;
                    if (!dup && nseen < 64) { seen[nseen++] = h; distinct_phrases++; }
                }
            }
        printf("stab: %d of %d phrases on one tone; %d different phrases in 60 seeds\n", one_tone, total, distinct_phrases);
        CHECK(one_tone * 50 <= total, "too many one-tone phrases: %d of %d", one_tone, total);
        CHECK(distinct_phrases >= 30, "only %d different phrases in 60 seeds", distinct_phrases);
    }

    /* FOLLOW: the sub transposed by the stab's written chord, from the stab's step on, through a mute; off: not */
    for (v = 0; v < 2; v++) {
        romi_track_t *sub, *stab;
        int got[16], k;
        romi_init(31);
        romi_project()->drift = 0;
        sub = &romi_project()->pat[0].tr[ROMI_SUB];
        stab = &romi_project()->pat[0].tr[ROMI_STAB];
        CHECK(sub->follow == ROMI_STAB + 1, "the sub does not follow the stab by default: %d", sub->follow);
        for (i = 0; i < ROMI_STEPS; i++) {
            sub->step[i].flags = 0x80; sub->step[i].note = 0;
            stab->step[i].flags = 0; stab->step[i].note = 0;
        }
        sub->len = stab->len = 16;
        stab->step[2].flags = 0xB0; stab->step[2].note = 0;    /* chance 25 %: the harmony is the written one */
        stab->step[6].flags = 0x80; stab->step[6].note = -4;   /* VI below */
        stab->step[11].flags = 0x80; stab->step[11].note = 7;  /* v: folded to a fourth below */
        stab->mute = 1;
        if (v) {                                               /* LINK page of the sub: FOLLOW off */
            tap_key(3);
            tap_button(ROMI_B_SEQ); tap_button(ROMI_B_SEQ);
            turn(ROMI_E_K3, -6);
            CHECK(sub->follow == 0, "FOLLOW not off: %d", sub->follow);
        }
        tap_button(ROMI_B_PLAY);
        for (k = 0; k < 16; k++) {                             /* the note of each sub hit, step by step */
            int g0 = romi_state(ROMI_Q_GSTEP);
            while (romi_state(ROMI_Q_GSTEP) == g0) run(0.003, 0, 0, 0);
            run(0.02, 0, 0, 0);
            got[k] = romi_state(ROMI_Q_NOTE + ROMI_SUB);
        }
        tap_button(ROMI_B_PLAY);
        if (!v) {
            /* (got[k] is step k + 1: read once the step after it has begun) the stab's chords on steps 3, 7, 12 */
            static const int8_t WANT[16] = {-5, 0, 0, 0, 0, -4, -4, -4, -4, -4, -5, -5, -5, -5, -5, -5};
            for (k = 0; k < 16; k++)
                CHECK(got[k] == WANT[k], "follow: step %d note %d, want %d", k + 1, got[k], WANT[k]);
        } else {
            for (k = 0; k < 16; k++) CHECK(got[k] == 0, "FOLLOW off: step %d note %d", k, got[k]);
        }
    }

    /* NEW (the whole groove): one groove, not six dice. Over many throws, roots and scales: the kick four on the
     * floor and tuned to the key; the sub never on a quarter (so never on the kick, in a 12- or 16-step loop) and
     * starting on the root; hats on every off-beat; the percussion's notes in the scale and its hits mostly off the
     * kick; every note of every melodic track in the scale; each throw different; and the groove plays clean */
    {
        static const uint8_t SC[4][7] = {{0, 2, 3, 5, 7, 8, 10}, {0, 2, 3, 5, 7, 9, 10}, {0, 1, 3, 5, 7, 8, 10},
                                         {0, 3, 5, 7, 10, 12, 15}};
        uint32_t seen[200];
        int nseen = 0, throw_, perc_on_kick = 0, perc_hits = 0, dens[3] = {0, 0, 0};
        for (throw_ = 0; throw_ < 200; throw_++) {
            const romi_pattern_t *pt;
            int t2, k, sc = throw_ % 4, root = 24 + (throw_ * 7) % 24, ok;
            uint32_t h = 2166136261u;
            romi_init(9000u + (uint32_t)throw_ * 101u);
            romi_project()->scale = (uint8_t)sc;
            romi_project()->root = (uint8_t)root;
            held_k = 1u << 22;                      /* NEW held: the whole groove */
            for (k = 0; k < 32; k++) frame(0);
            held_k = 0; frame(0);
            pt = &romi_project()->pat[0];
            /* the kick: four on the floor, all on one note, which puts its pitch on the root */
            for (k = 0; k < 16; k += 4)
                CHECK(pt->tr[ROMI_KICK].step[k].flags & ROMI_ST_ON, "throw %d: kick missing on %d", throw_, k);
            {
                double f0 = 36.0 * pow(2.0, pt->tr[ROMI_KICK].p[0] / 127.0) *
                            pow(2.0, pt->tr[ROMI_KICK].step[0].note / 12.0);
                double cents = fmod(1200.0 * log2(f0 / (440.0 * pow(2.0, (root - 69) / 12.0))) + 12000.0, 1200.0);
                if (cents > 600.0) cents = 1200.0 - cents;
                CHECK(cents < 60.0, "throw %d: the kick is %0.f cents off the key", throw_, cents);
            }
            /* the sub */
            {
                const romi_track_t *sub = &pt->tr[ROMI_SUB];
                int first = 1;
                for (k = 0; k < sub->len; k++) {
                    if (!(sub->step[k].flags & ROMI_ST_ON)) continue;
                    CHECK((k & 3) != 0, "throw %d: the sub on a quarter (%d)", throw_, k);
                    if (first) CHECK(sub->step[k].note == 0, "throw %d: the sub starts on %d", throw_, sub->step[k].note);
                    first = 0;
                }
                CHECK(!first, "throw %d: no sub", throw_);
            }
            /* the hats on the off-beat */
            for (k = 2; k < 16; k += 4)
                CHECK(pt->tr[ROMI_HAT].step[k].flags & ROMI_ST_ON, "throw %d: no hat on %d", throw_, k);
            /* notes in the scale: stab and percussion (the sub follows the stab: chord tones) */
            for (t2 = ROMI_PERC; t2 <= ROMI_STAB; t2++)
                for (k = 0; k < pt->tr[t2].len; k++) {
                    int m, j;
                    if (!(pt->tr[t2].step[k].flags & ROMI_ST_ON)) continue;
                    m = ((pt->tr[t2].step[k].note % 12) + 12) % 12;
                    for (ok = 0, j = 0; j < 7; j++) ok |= SC[sc][j] % 12 == m;
                    CHECK(ok, "throw %d: track %d note %d not in scale %d", throw_, t2, pt->tr[t2].step[k].note, sc);
                }
            /* the percussion against the kick, over four bars */
            {
                const romi_track_t *pc = &pt->tr[ROMI_PERC];
                int g;
                for (g = 0; g < 64; g++)
                    if (pc->step[g % pc->len].flags & ROMI_ST_ON) {
                        perc_hits++;
                        perc_on_kick += (g & 3) == 0;
                    }
            }
            /* every throw its own */
            for (t2 = 0; t2 < ROMI_TRACKS; t2++)
                for (k = 0; k < ROMI_STEPS; k++)
                    h = (h ^ (uint32_t)(pt->tr[t2].step[k].flags * 131 + pt->tr[t2].step[k].note + 64 + t2 * 977 + k)) *
                        16777619u;
            for (ok = 1, k = 0; k < nseen; k++) ok &= seen[k] != h;
            if (ok) seen[nseen++] = h;
            dens[romi_state(ROMI_Q_DENSITY)]++;
            /* and it plays clean */
            if (throw_ % 10 == 0) {
                tap_button(ROMI_B_PLAY);
                run(3.0, 0, &peak, &rms);
                CHECK(peak > 0.2 && peak <= 1.0 && rms > 0.02, "throw %d: peak %f rms %f", throw_, peak, rms);
            }
        }
        printf("new: %d different grooves in 200; percussion on the kick %d of %d hits; density %d %d %d\n", nseen,
               perc_on_kick, perc_hits, dens[0], dens[1], dens[2]);
        CHECK(nseen >= 195, "only %d different grooves in 200", nseen);
        CHECK(perc_on_kick * 6 <= perc_hits, "the percussion on the kick: %d of %d", perc_on_kick, perc_hits);
        CHECK(dens[0] && dens[1] && dens[2], "a density never chosen");
    }

    /* NEW tapped: the selected track alone, the other five as they were; UNDO brings the track back */
    {
        static romi_pattern_t before;
        int t2, k, changed_tr = 0;
        romi_init(77);
        tap_key(8);                                 /* PERC */
        before = romi_project()->pat[0];
        tap_key(22);                                /* NEW, tapped */
        for (t2 = 0; t2 < ROMI_TRACKS; t2++) {
            int same = !memcmp(&before.tr[t2], &romi_project()->pat[0].tr[t2], sizeof(romi_track_t));
            if (t2 != ROMI_PERC) CHECK(same, "NEW tapped changed track %d too", t2);
            else changed_tr = !same;
        }
        CHECK(changed_tr, "NEW tapped left the selected track as it was");
        tap_key(25);                                /* UNDO */
        CHECK(!memcmp(&before, &romi_project()->pat[0], sizeof before), "UNDO after NEW: not as before");
        held_k = 1u << 22;                          /* NEW held: every track */
        for (k = 0; k < 32; k++) frame(0);
        held_k = 0; frame(0);
        for (k = 0, t2 = 0; t2 < ROMI_TRACKS; t2++)
            k += !!memcmp(&before.tr[t2], &romi_project()->pat[0].tr[t2], sizeof(romi_track_t));
        CHECK(k >= 5, "NEW held changed only %d tracks", k);
        tap_key(25);
        CHECK(!memcmp(&before, &romi_project()->pat[0], sizeof before), "UNDO after NEW held: not as before");
    }

    /* LFOs: LFO opens LFO 1, again LFO 2, again LFO 1; the knobs set rate, depth, target, shape; a level LFO
     * (square, a bar) makes one half of the bar loud and the other quiet; a decay LFO changes the sound; both kept
     * by the store; off (depth 0) changes nothing */
    {
        static uint8_t obj[ROMI_OBJ_MAX];
        romi_track_t *hat;
        uint32_t n, h0, h1;
        double a, b2;
        int k;
        romi_init(55);
        romi_project()->drift = 0;
        for (k = 0; k < ROMI_TRACKS; k++)
            if (k != ROMI_HAT) romi_project()->pat[0].tr[k].mute = 1;
        hat = &romi_project()->pat[0].tr[ROMI_HAT];
        for (k = 0; k < 16; k++) { hat->step[k].flags = 0xC0; hat->step[k].note = 0; }   /* every step, accented */
        hat->len = 16; hat->dly = hat->rev = 0;
        tap_button(ROMI_B_PLAY);
        h0 = run(4 * 60.0 / 126 * 2, 0, 0, 0);       /* two bars, no LFO */
        tap_button(ROMI_B_PLAY);
        tap_key(5);                                 /* HAT */
        tap_button(ROMI_B_LFO);
        CHECK(romi_state(ROMI_Q_LFO_PAGE) == 1, "LFO: page %d", romi_state(ROMI_Q_LFO_PAGE));
        tap_button(ROMI_B_LFO);
        CHECK(romi_state(ROMI_Q_LFO_PAGE) == 2, "LFO twice: page %d", romi_state(ROMI_Q_LFO_PAGE));
        tap_button(ROMI_B_LFO);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_MOD, "LFO three times: page %d", romi_state(ROMI_Q_PAGE));
        tap_button(ROMI_B_LFO);
        CHECK(romi_state(ROMI_Q_LFO_PAGE) == 1, "LFO four times: page %d", romi_state(ROMI_Q_LFO_PAGE));
        turn(ROMI_E_K1, 20); turn(ROMI_E_K1, -4);   /* rate: 1 bar */
        turn(ROMI_E_K2, -40);                       /* depth: -64 */
        turn(ROMI_E_K3, -10); turn(ROMI_E_K3, 4);   /* target: level */
        turn(ROMI_E_K4, 3);                         /* shape: square */
        CHECK(hat->lfo[0].rate == 4 && hat->lfo[0].depth == -64 && hat->lfo[0].target == 4 && hat->lfo[0].shape == 3,
              "LFO 1: rate %d depth %d target %d shape %d", hat->lfo[0].rate, hat->lfo[0].depth, hat->lfo[0].target,
              hat->lfo[0].shape);
        snprintf(path, sizeof path, "%s/screen-lfo.ppm", out);
        write_screen(path);
        tap_button(ROMI_B_PLAY);
        run(4 * 60.0 / 126 / 2, 0, 0, &a);          /* the first half bar: square at +1, depth -64: quiet */
        run(4 * 60.0 / 126 / 2, 0, 0, &b2);         /* the second: loud */
        tap_button(ROMI_B_PLAY);
        printf("lfo: level square, half bars rms %.4f and %.4f\n", a, b2);
        CHECK(a < b2 * 0.7, "a level LFO did nothing: %.4f %.4f", a, b2);
        n = romi_store_get(1, obj, sizeof obj);
        CHECK(n <= ROMI_OBJ_MAX, "pattern object %u bytes", n);
        romi_init(56);
        CHECK(romi_store_set(1, obj, n) == 0, "LFOs: did not load");
        hat = &romi_project()->pat[0].tr[ROMI_HAT];
        CHECK(hat->lfo[0].rate == 4 && hat->lfo[0].depth == -64 && hat->lfo[0].target == 4 && hat->lfo[0].shape == 3,
              "LFO after load: %d %d %d %d", hat->lfo[0].rate, hat->lfo[0].depth, hat->lfo[0].target, hat->lfo[0].shape);
        /* a decay LFO, heard */
        hat->lfo[0].target = 0; hat->lfo[0].depth = 50; hat->lfo[0].shape = 1;
        romi_project()->drift = 0;
        for (k = 0; k < ROMI_TRACKS; k++)
            romi_project()->pat[0].tr[k].mute = (uint8_t)(k != ROMI_HAT);
        tap_button(ROMI_B_PLAY);
        h1 = run(4 * 60.0 / 126 * 2, 0, 0, 0);
        tap_button(ROMI_B_PLAY);
        CHECK(h0 != h1, "a decay LFO changed nothing");
    }

    /* SEL held + track keys: each mutes its own track, the selection stays; letting go adds no mute or solo;
     * pressed again under SEL, a track plays again; a long hold alone is still solo */
    {
        int k;
        romi_init(88);
        tap_key(8);                                 /* PERC selected */
        held_b = 1u << ROMI_B_SEL;
        for (k = 0; k < 40; k++) frame(0);         /* longer than a solo's hold */
        tap_key(1);                                 /* KICK */
        tap_key(5);                                 /* HAT */
        held_k = (1u << 3) | (1u << 10); frame(0); held_k = 0; frame(0);   /* SUB and STAB at once */
        held_b = 0; frame(0);
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].mute && romi_project()->pat[0].tr[ROMI_HAT].mute &&
              romi_project()->pat[0].tr[ROMI_SUB].mute && romi_project()->pat[0].tr[ROMI_STAB].mute,
              "SEL + track keys: mutes %d %d %d %d", romi_project()->pat[0].tr[ROMI_KICK].mute,
              romi_project()->pat[0].tr[ROMI_HAT].mute, romi_project()->pat[0].tr[ROMI_SUB].mute,
              romi_project()->pat[0].tr[ROMI_STAB].mute);
        CHECK(romi_state(ROMI_Q_TRACK) == ROMI_PERC && !romi_project()->pat[0].tr[ROMI_PERC].mute &&
              !romi_project()->pat[0].tr[ROMI_CLICK].mute && romi_state(ROMI_Q_SOLO) == -1,
              "SEL + track keys: track %d perc mute %d solo %d", romi_state(ROMI_Q_TRACK),
              romi_project()->pat[0].tr[ROMI_PERC].mute, romi_state(ROMI_Q_SOLO));
        held_b = 1u << ROMI_B_SEL; frame(0);
        tap_key(1);                                 /* KICK plays again */
        held_b = 0; frame(0);
        CHECK(!romi_project()->pat[0].tr[ROMI_KICK].mute && romi_project()->pat[0].tr[ROMI_HAT].mute,
              "SEL + KICK again: kick %d hat %d", romi_project()->pat[0].tr[ROMI_KICK].mute,
              romi_project()->pat[0].tr[ROMI_HAT].mute);
        held_b = 1u << ROMI_B_SEL;
        for (k = 0; k < 40; k++) frame(0);
        held_b = 0; frame(0);
        CHECK(romi_state(ROMI_Q_SOLO) == ROMI_PERC, "SEL held alone: solo %d", romi_state(ROMI_Q_SOLO));
        tap_button(ROMI_B_SEL);
        CHECK(romi_project()->pat[0].tr[ROMI_PERC].mute, "SEL tapped: not muted");
    }

    /* SOUND 2: EDIT twice; PITCH moves the track's notes; DRIVE, CRUSH and ATTACK change the sound and stay
     * bounded; a step held on SOUND 2 takes locks there (kept by the store); an LFO can aim at them */
    {
        static uint8_t obj[ROMI_OBJ_MAX];
        romi_track_t *sub, *hat;
        uint32_t h_plain, h, n;
        int k, which;
        tap_button(ROMI_B_PLAY);                    /* (stopped) */
        romi_init(66);
        tap_button(ROMI_B_EDIT);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SOUND, "EDIT: page %d", romi_state(ROMI_Q_PAGE));
        tap_button(ROMI_B_EDIT);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SOUND2, "EDIT twice: page %d", romi_state(ROMI_Q_PAGE));
        snprintf(path, sizeof path, "%s/screen-sound2.ppm", out);
        write_screen(path);
        tap_button(ROMI_B_EDIT);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_FILTER, "EDIT three times: page %d", romi_state(ROMI_Q_PAGE));
        snprintf(path, sizeof path, "%s/screen-filter.ppm", out);
        write_screen(path);
        tap_button(ROMI_B_EDIT);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SOUND, "EDIT four times: page %d", romi_state(ROMI_Q_PAGE));
        /* PITCH: the sub's notes, five up */
        sub = &romi_project()->pat[0].tr[ROMI_SUB];
        sub->follow = 0;
        for (k = 0; k < 16; k++) { sub->step[k].flags = (uint8_t)(k == 2 ? 0x80 : 0); sub->step[k].note = 3; }
        tap_key(3);                                 /* SUB */
        tap_button(ROMI_B_EDIT);                    /* (SOUND 2) */
        turn(ROMI_E_K1, 5);
        CHECK(sub->q[0] == 29, "PITCH +5: %d", sub->q[0]);
        tap_button(ROMI_B_PLAY);
        run(0.4, 0, 0, 0);
        tap_button(ROMI_B_PLAY);
        CHECK(romi_state(ROMI_Q_NOTE + ROMI_SUB) == 8, "PITCH +5 on a note 3: played %d",
              romi_state(ROMI_Q_NOTE + ROMI_SUB));
        /* DRIVE, CRUSH, ATTACK: each changes the hats, and the sound stays bounded */
        for (which = 0; which < 4; which++) {
            romi_init(67);
            romi_project()->drift = 0;
            for (k = 0; k < ROMI_TRACKS; k++) romi_project()->pat[0].tr[k].mute = (uint8_t)(k != ROMI_HAT);
            hat = &romi_project()->pat[0].tr[ROMI_HAT];
            if (which == 1) hat->q[2] = 110;        /* drive */
            if (which == 2) hat->q[3] = 100;        /* crush */
            if (which == 3) hat->q[1] = 90;         /* attack */
            tap_button(ROMI_B_PLAY);
            h = run(2.0, 0, &peak, &rms);
            tap_button(ROMI_B_PLAY);
            if (!which) h_plain = h;
            else CHECK(h != h_plain, "SOUND 2 %d changed nothing", which);
            CHECK(peak <= 1.0 && rms > 0.001, "SOUND 2 %d: peak %f rms %f", which, peak, rms);
        }
        /* a lock on SOUND 2 (the stab's DRIVE), kept by the store */
        romi_init(68);
        tap_key(10);                                /* STAB */
        tap_button(ROMI_B_EDIT); tap_button(ROMI_B_EDIT);
        held_k = 1u << 9; frame(0);                 /* step 6 */
        turn(ROMI_E_K3, 10);
        held_k = 0; frame(0); frame(0);
        CHECK(romi_project()->pat[0].tr[ROMI_STAB].step[5].lock[6] == 41 &&
              romi_project()->pat[0].tr[ROMI_STAB].q[2] == 0, "SOUND 2 lock: %d (track %d)",
              romi_project()->pat[0].tr[ROMI_STAB].step[5].lock[6], romi_project()->pat[0].tr[ROMI_STAB].q[2]);
        n = romi_store_get(1, obj, sizeof obj);
        romi_init(69);
        CHECK(romi_store_set(1, obj, n) == 0 && romi_project()->pat[0].tr[ROMI_STAB].step[5].lock[6] == 41,
              "SOUND 2 lock after load: %d", romi_project()->pat[0].tr[ROMI_STAB].step[5].lock[6]);
        /* an LFO aimed at SOUND 2 */
        tap_key(10);
        tap_button(ROMI_B_LFO);
        turn(ROMI_E_K3, 30);                        /* (the last: the FILTER's RESO, 13) */
        CHECK(romi_project()->pat[0].tr[ROMI_STAB].lfo[0].target == 13, "LFO target: %d",
              romi_project()->pat[0].tr[ROMI_STAB].lfo[0].target);
    }

    /* the track's FILTER (EDIT three times): a low-pass at its lowest takes the hats' highs away; HP takes the
     * sub's lows; stored and loaded (version 23) */
    {
        static uint8_t obj[ROMI_OBJ_MAX];
        double p0, r0, p1, r1;
        uint32_t n;
        int k, t;
        romi_init(67);
        romi_project()->drift = 0;
        for (t = 0; t < ROMI_TRACKS; t++)
            for (k = 0; k < ROMI_PATTERNS; k++)
                romi_project()->pat[k].tr[t].mute = t != ROMI_HAT;
        tap_button(ROMI_B_PLAY);
        run(2.0, 0, &p0, &r0);
        tap_key(5);                                 /* HAT */
        tap_button(ROMI_B_EDIT); tap_button(ROMI_B_EDIT); tap_button(ROMI_B_EDIT);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_FILTER, "FILTER: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K1, -40);                       /* the cutoff down: 127 - 4 x 40, at the bottom */
        CHECK(romi_project()->pat[0].tr[ROMI_HAT].fcut < 20, "FILTER: cutoff %d", romi_project()->pat[0].tr[ROMI_HAT].fcut);
        run(2.0, 0, &p1, &r1);
        tap_button(ROMI_B_PLAY);
        printf("FILTER: hats rms %.4f, low-passed %.5f\n", r0, r1);
        CHECK(r1 < r0 * 0.2, "FILTER: the low-pass took nothing (%g of %g)", r1, r0);
        romi_project()->pat[0].tr[ROMI_HAT].fmode = 2;
        romi_project()->pat[0].tr[ROMI_HAT].fres = 90;
        romi_project()->pat[0].tr[ROMI_HAT].fenv = -30;
        n = romi_store_get(1, obj, sizeof obj);
        romi_init(68);
        CHECK(romi_store_set(1, obj, n) == 0 && romi_project()->pat[0].tr[ROMI_HAT].fmode == 2 &&
              romi_project()->pat[0].tr[ROMI_HAT].fres == 90 && romi_project()->pat[0].tr[ROMI_HAT].fenv == -30 &&
              romi_project()->pat[0].tr[ROMI_HAT].fcut < 20, "FILTER not stored");
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].fcut == 127, "FILTER: a new groove's filter closed (%d)",
              romi_project()->pat[0].tr[ROMI_KICK].fcut);
    }

    /* the variations: B, C, D made from A. Over many grooves and every scale: each differs from A; all keep the
     * kick on 0 and 4 (B may leave out 8 or 12, C may pause for the last four steps); B keeps A's harmony (its stab notes are A's, in another order), C rolls in its last
     * four hat steps, D is A's stab moved by its key step; an edit made while B plays goes to A and B follows;
     * NEW on B throws only B again; EVOLVE gives new B..D after a round; the store keeps only the settings and
     * A and makes B..D again from them */
    {
        static const uint8_t SC[4][7] = {{0, 2, 3, 5, 7, 8, 10}, {0, 2, 3, 5, 7, 9, 10}, {0, 1, 3, 5, 7, 8, 10},
                                         {0, 3, 5, 7, 10, 12, 15}};
        static romi_pattern_t keep_b, keep_c, keep_d;
        static uint8_t obj[ROMI_NOBJ][ROMI_OBJ_MAX];
        uint32_t len[ROMI_NOBJ];
        int g, k, t2, drops[3] = {0, 0, 0}, rolls_c = 0;
        for (g = 0; g < 80; g++) {
            const romi_pattern_t *pa, *pb, *pc2, *pd;
            int sa[16], sb2[16], na = 0, nb = 0, iv, sc = g % 4, m, j, ok;
            romi_init(12000u + (uint32_t)g * 37u);
            romi_project()->scale = (uint8_t)sc;
            held_k = 1u << 22; for (k = 0; k < 32; k++) frame(0); held_k = 0; frame(0);   /* a whole groove */
            pa = &romi_project()->pat[0]; pb = &romi_project()->pat[1];
            pc2 = &romi_project()->pat[2]; pd = &romi_project()->pat[3];
            CHECK(memcmp(pa, pb, sizeof *pa) && memcmp(pa, pc2, sizeof *pa) && memcmp(pa, pd, sizeof *pa),
                  "groove %d: a variation the same as A", g);
            for (t2 = 1; t2 < 4; t2++)              /* the kick: D four on the floor; B and C may sit out 8 or 12 */
                for (k = 0; k < 16; k += 4) {
                    int on = romi_project()->pat[t2].tr[ROMI_KICK].step[k].flags & ROMI_ST_ON;
                    if (!on && t2 < 3 && k >= 8) { drops[t2]++; continue; }
                    CHECK(on, "groove %d: pattern %c without the kick on %d", g, 'A' + t2, k);
                }
            CHECK(!memcmp(&pd->tr[ROMI_KICK], &pa->tr[ROMI_KICK], sizeof pa->tr[0]), "groove %d: D's kick not A's", g);
            if (!(pc2->tr[ROMI_KICK].step[12].flags & ROMI_ST_ON))   /* C's pause: the whole last four steps */
                for (k = 13; k < 16; k++)
                    CHECK(!(pc2->tr[ROMI_KICK].step[k].flags & ROMI_ST_ON), "groove %d: C's kick pause on %d", g, k);
            for (k = 0; k < 16; k++) {              /* B: the same chords, maybe in another order */
                if (pa->tr[ROMI_STAB].step[k].flags & ROMI_ST_ON) sa[na++] = pa->tr[ROMI_STAB].step[k].note;
                if (pb->tr[ROMI_STAB].step[k].flags & ROMI_ST_ON) sb2[nb++] = pb->tr[ROMI_STAB].step[k].note;
            }
            CHECK(na == nb, "groove %d: B has %d stab hits, A %d", g, nb, na);
            for (k = 0; k < na && na == nb; k++) {
                for (ok = 0, j = 0; j < nb; j++) ok |= sa[k] == sb2[j];
                CHECK(ok, "groove %d: B's stab has a chord A has not", g);
            }
            {                                       /* C: the hats lead into the bar, a roll seldom and at a chance */
                int roll = ROMI_ST_RATCH(pc2->tr[ROMI_HAT].step[14].flags) >= 3;
                rolls_c += roll;
                CHECK((pc2->tr[ROMI_HAT].step[14].flags & ROMI_ST_ON) && (pc2->tr[ROMI_HAT].step[15].flags & ROMI_ST_ON),
                      "groove %d: C's hats do not lead into the bar", g);
                for (k = roll ? 13 : 15; k < 16; k++)
                    if (ROMI_ST_RATCH(pc2->tr[ROMI_HAT].step[k].flags) >= 2)
                        CHECK(ROMI_CHANCE(&pc2->tr[ROMI_HAT].step[k]) <= 50, "groove %d: a sure ratchet on %d", g, k);
            }
            iv = romi_state(ROMI_Q_KEY_STEP);       /* D: A's stab, moved by the key step */
            for (k = 0; k < 16; k++)
                if (pa->tr[ROMI_STAB].step[k].flags & ROMI_ST_ON) {
                    m = ((pd->tr[ROMI_STAB].step[k].note - pa->tr[ROMI_STAB].step[k].note - iv) % 12 + 12) % 12;
                    CHECK(m == 0, "groove %d: D's stab not moved by %d", g, iv);
                    m = ((pd->tr[ROMI_STAB].step[k].note - iv) % 12 + 12) % 12;
                    for (ok = 0, j = 0; j < 7; j++) ok |= SC[sc][j] % 12 == m;
                    CHECK(ok, "groove %d: D's note %d not in the scale moved by %d", g, pd->tr[ROMI_STAB].step[k].note, iv);
                }
            for (k = 0; k < 16; k++)                /* B and C: every melodic note in the scale */
                for (t2 = ROMI_PERC; t2 <= ROMI_STAB; t2++)
                    for (j = 1; j <= 2; j++) {
                        const romi_step_t *st = &romi_project()->pat[j].tr[t2].step[k];
                        int q, hit = 0;
                        if (!(st->flags & ROMI_ST_ON) || k >= romi_project()->pat[j].tr[t2].len) continue;
                        m = ((st->note % 12) + 12) % 12;
                        for (q = 0; q < 7; q++) hit |= SC[sc][q] % 12 == m;
                        CHECK(hit, "groove %d: pattern %c track %d note %d not in the scale", g, 'A' + j, t2, st->note);
                    }
        }
        CHECK(drops[1] > 5 && drops[1] < 60, "B left out a kick beat %d times in 80 grooves", drops[1]);
        CHECK(drops[2] > 20 && drops[2] < 70, "C paused the kick %d times in 80 grooves", drops[2]);
        CHECK(rolls_c > 8 && rolls_c < 35, "C rolled the hats %d times in 80 grooves (about one in four)", rolls_c);
        /* an edit while B plays goes to A, and B follows */
        romi_init(13);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);   /* (a knob no longer ends the intro) */
        for (k = 0; k < 20; k++) frame(0);
        turn(ROMI_E_PRESET, 1);
        CHECK(romi_state(ROMI_Q_PATTERN) == 1, "PRESETS: pattern %d", romi_state(ROMI_Q_PATTERN));
        tap_button(ROMI_B_ENV);
        turn(ROMI_E_K1, -5);                        /* the kick's level, on B: 92 - 5 x 4 (a fast turn) */
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].level == 72 && romi_project()->pat[1].tr[ROMI_KICK].level == 72 &&
              romi_project()->pat[3].tr[ROMI_KICK].level == 72, "an edit on B: A %d B %d D %d",
              romi_project()->pat[0].tr[ROMI_KICK].level, romi_project()->pat[1].tr[ROMI_KICK].level,
              romi_project()->pat[3].tr[ROMI_KICK].level);
        /* NEW on B: B again, A, C and D as they were */
        keep_c = romi_project()->pat[2]; keep_d = romi_project()->pat[3]; keep_b = romi_project()->pat[1];
        {
            static romi_pattern_t keep_a;
            keep_a = romi_project()->pat[0];
            tap_key(22);
            CHECK(!memcmp(&keep_a, &romi_project()->pat[0], sizeof keep_a), "NEW on B changed A");
        }
        CHECK(memcmp(&keep_b, &romi_project()->pat[1], sizeof keep_b), "NEW on B: B the same");
        CHECK(!memcmp(&keep_c, &romi_project()->pat[2], sizeof keep_c) &&
              !memcmp(&keep_d, &romi_project()->pat[3], sizeof keep_d), "NEW on B changed C or D");
        /* the store: the settings and A make B..D again, the same */
        turn(ROMI_E_PRESET, -1);
        tap_button(ROMI_B_SAVE);
        CHECK(romi_save_wanted() == 3u, "save: not the settings and A");
        for (k = 0; k < ROMI_NOBJ; k++) len[k] = romi_store_get(k, obj[k], sizeof obj[k]);
        keep_b = romi_project()->pat[1]; keep_c = romi_project()->pat[2]; keep_d = romi_project()->pat[3];
        romi_init(14);
        CHECK(romi_store_set(0, obj[0], len[0]) == 0 && romi_store_set(1, obj[1], len[1]) == 0, "load");
        CHECK(!memcmp(&keep_b, &romi_project()->pat[1], sizeof keep_b) && !memcmp(&keep_c, &romi_project()->pat[2],
              sizeof keep_c) && !memcmp(&keep_d, &romi_project()->pat[3], sizeof keep_d), "B..D not made again the same");
        /* EVOLVE: after a round A-D, new B..D */
        romi_init(15);
        romi_project()->chain = 4;
        keep_b = romi_project()->pat[1];
        tap_button(ROMI_B_PLAY);
        for (k = 0; k < 16 * 16 + 8; k++) {         /* a little over four times four bars, a frame a step */
            int g0 = romi_state(ROMI_Q_GSTEP);
            while (romi_state(ROMI_Q_GSTEP) == g0) run(0.01, 0, 0, 0);
            frame(0);
        }
        tap_button(ROMI_B_PLAY);
        CHECK(memcmp(&keep_b, &romi_project()->pat[1], sizeof keep_b), "EVOLVE: B the same after a round");
    }

    /* LAZY and HARD (GLOBAL 2): HARD makes B..D copies of A, edits and NEW go to the pattern playing, all five
     * objects are saved; back in LAZY B..D are made from A again and the HARD ones wait aside */
    {
        static romi_pattern_t keep_a, keep_b, hard_b;
        static uint8_t obj[ROMI_NOBJ][ROMI_OBJ_MAX];
        uint32_t len[ROMI_NOBJ];
        int k;
        romi_init(21);
        tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_GLOBAL2, "GLO twice: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K1, 1);
        CHECK(romi_project()->mode == 1, "MODE: %d", romi_project()->mode);
        for (k = 1; k < 4; k++)
            CHECK(!memcmp(&romi_project()->pat[0], &romi_project()->pat[k], sizeof keep_a), "HARD: %c not A", 'A' + k);
        keep_a = romi_project()->pat[0];
        turn(ROMI_E_PRESET, 1);                     /* on B */
        tap_button(ROMI_B_ENV);
        turn(ROMI_E_K1, -5);
        CHECK(romi_project()->pat[1].tr[ROMI_KICK].level == 72 && romi_project()->pat[0].tr[ROMI_KICK].level == 92,
              "HARD edit on B: A %d B %d", romi_project()->pat[0].tr[ROMI_KICK].level, romi_project()->pat[1].tr[ROMI_KICK].level);
        keep_b = romi_project()->pat[1];
        tap_key(22);                                /* NEW: B's current track, only B */
        CHECK(!memcmp(&keep_a, &romi_project()->pat[0], sizeof keep_a), "HARD NEW on B changed A");
        CHECK(memcmp(&keep_b, &romi_project()->pat[1], sizeof keep_b), "HARD NEW on B: B the same");
        hard_b = romi_project()->pat[1];
        tap_button(ROMI_B_SAVE);
        CHECK(romi_save_wanted() == 0x1fu, "HARD save: %x", romi_save_wanted());
        for (k = 0; k < ROMI_NOBJ; k++) len[k] = romi_store_get(k, obj[k], sizeof obj[k]);
        romi_init(22);
        for (k = 0; k < ROMI_NOBJ; k++) CHECK(romi_store_set(k, obj[k], len[k]) == 0, "HARD load %d", k);
        CHECK(romi_project()->mode == 1 && !memcmp(&hard_b, &romi_project()->pat[1], sizeof hard_b), "HARD: B not loaded");
        /* back to LAZY: B made from A; then HARD again: the HARD B is back */
        tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
        turn(ROMI_E_K1, -1);
        CHECK(romi_project()->mode == 0 && memcmp(&hard_b, &romi_project()->pat[1], sizeof hard_b), "LAZY: B not made from A");
        tap_button(ROMI_B_SAVE);
        { uint32_t w = romi_save_wanted(); CHECK(w == 1u, "LAZY save: %x (the settings only: A as loaded, B..D not kept)", w); }
        turn(ROMI_E_K1, 1);
        CHECK(!memcmp(&hard_b, &romi_project()->pat[1], sizeof hard_b), "HARD again: B lost");
        /* loaded in LAZY, the HARD patterns wait aside */
        romi_init(23);
        romi_project()->mode = 0;
        CHECK(romi_store_set(2, obj[2], len[2]) == 0, "LAZY load of B");
        CHECK(memcmp(&hard_b, &romi_project()->pat[1], sizeof hard_b), "LAZY: the loaded B plays");
        tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
        turn(ROMI_E_K1, 1);
        CHECK(!memcmp(&hard_b, &romi_project()->pat[1], sizeof hard_b), "HARD: the B kept aside not back");
    }

    /* PLAY on GLOBAL 2: LOOP stays on its pattern, A-D goes round, RANDOM picks another every four bars */
    {
        int o, k, seen[3][4] = {{0}}, order[8], no, same = 0;
        for (o = 0; o < 3; o++) {
            romi_init(31u + (uint32_t)o);
            tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
            turn(ROMI_E_K2, o);
            CHECK(romi_project()->order == o, "PLAY %d: %d", o, romi_project()->order);
            tap_button(ROMI_B_PLAY);
            for (no = 0, k = 0; k < 64 * 24 + 8; k++) {
                int g0 = romi_state(ROMI_Q_GSTEP), pnow;
                while (romi_state(ROMI_Q_GSTEP) == g0) run(0.01, 0, 0, 0);
                frame(0);
                pnow = romi_state(ROMI_Q_PATTERN);
                seen[o][pnow]++;
                if ((k & 63) == 32) {           /* the middle of each four bars */
                    if (no && order[(no - 1) & 7] == pnow && o == 2) same++;
                    order[no++ & 7] = pnow;
                    if (o == 1) CHECK(pnow == (no - 1) % 4, "PLAY A-D: %d after %d rounds", pnow, no - 1);
                }
            }
            tap_button(ROMI_B_PLAY);
        }
        CHECK(seen[0][0] && !seen[0][1] && !seen[0][2] && !seen[0][3], "PLAY LOOP left A");
        CHECK(seen[2][0] && seen[2][1] && seen[2][2] && seen[2][3] && !same, "PLAY RANDOM: %d %d %d %d, %d repeats",
              seen[2][0], seen[2][1], seen[2][2], seen[2][3], same);
    }

    /* a new kick after C's pause on 13..16, one time in three, the same in every pattern; in LAZY and HARD */
    {
        int mode, k, seed, changes;
        for (mode = 0; mode < 2; mode++) {
            uint8_t last[5] = {0};
            for (seed = 40; ; seed++) {         /* LAZY: a groove whose C pauses */
                romi_init((uint32_t)seed);
                if (mode || !(romi_project()->pat[2].tr[ROMI_KICK].step[12].flags & ROMI_ST_ON)) break;
            }
            tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
            turn(ROMI_E_K2, 1);                 /* PLAY A-D */
            if (mode) {
                turn(ROMI_E_K1, 1);             /* HARD; C's kick pauses by hand */
                for (k = 12; k < 16; k++) romi_project()->pat[2].tr[ROMI_KICK].step[k].flags = 0;
            }
            CHECK(romi_project()->order == 1 && romi_project()->mode == mode, "kick test setup");
            tap_button(ROMI_B_PLAY);
            for (changes = 0, k = 0; k < 64 * 4 * 30; k++) {
                const romi_track_t *ka = &romi_project()->pat[0].tr[ROMI_KICK];
                int g0 = romi_state(ROMI_Q_GSTEP), j;
                uint8_t now[5] = {ka->p[1], ka->p[2], ka->p[3], ka->q[1], (uint8_t)ka->step[0].note};
                while (romi_state(ROMI_Q_GSTEP) == g0) run(0.004, 0, 0, 0);
                frame(0);
                if (k && memcmp(now, last, 5)) {
                    changes++;
                    CHECK((g0 & 255) >= 128 + 12 && (g0 & 255) < 192, "mode %d: the kick changed outside C (%d)", mode, g0 & 255);
                }
                memcpy(last, now, 5);
                for (j = 1; j < 4; j++) {
                    const romi_track_t *kj = &romi_project()->pat[j].tr[ROMI_KICK];
                    CHECK(kj->p[1] == ka->p[1] && kj->p[2] == ka->p[2] && kj->p[3] == ka->p[3] && kj->q[1] == ka->q[1] &&
                          kj->step[0].note == ka->step[0].note, "mode %d: pattern %c's kick not A's", mode, 'A' + j);
                }
            }
            tap_button(ROMI_B_PLAY);
            printf("kick: mode %d, %d new kicks in 30 visits of C\n", mode, changes);
            CHECK(changes >= 3 && changes <= 20, "mode %d: %d new kicks in 30 visits", mode, changes);
        }
    }

    /* SLIDE and GLIDE (sub, stab): a held step's third knob runs OFF, ACC, SLIDE, ACC+SLIDE; LINK's fourth knob is
     * the GLIDE (the sub's p3, the stab's own); a slide sounds other than a new attack; both are stored, and a
     * version 13 pattern still loads (without them) */
    {
        static uint8_t obj[ROMI_OBJ_MAX], o13[ROMI_OBJ_MAX];
        static int16_t pa[2 * 44100], pb[2 * 44100];
        uint32_t n, m, k, t, a1, c1, diff = 0;
        int tt;
        romi_init(51);
        tap_key(3);                                 /* black key 2: the SUB */
        CHECK(romi_state(ROMI_Q_TRACK) == ROMI_SUB, "track %d", romi_state(ROMI_Q_TRACK));
        held_k = 1u << 4; frame(0);                 /* hold step 3 */
        turn(ROMI_E_K3, 1); turn(ROMI_E_K3, 1);     /* OFF -> ACC -> SLIDE (one step per turn) */
        held_k = 0; frame(0); frame(0);
        {
            const romi_track_t *sb = &romi_project()->pat[0].tr[ROMI_SUB];
            CHECK((sb->slide >> 2 & 1u) && (sb->step[2].flags & ROMI_ST_ON), "SLIDE on the sub's step 3: %04x", sb->slide);
        }
        tap_button(ROMI_B_SEQ); tap_button(ROMI_B_SEQ); tap_button(ROMI_B_SEQ);   /* TIMING */
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_TIMING, "SEQ x3: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K3, 3);
        CHECK(romi_project()->pat[0].tr[ROMI_SUB].p[3] > 45, "GLIDE on TIMING: sub p3 %d", romi_project()->pat[0].tr[ROMI_SUB].p[3]);
        tap_key(10);                                /* the STAB */
        tt = romi_project()->pat[0].tr[ROMI_STAB].glide;
        turn(ROMI_E_K3, 2);
        CHECK(romi_project()->pat[0].tr[ROMI_STAB].glide > tt, "GLIDE on TIMING: stab %d", romi_project()->pat[0].tr[ROMI_STAB].glide);
        /* the sound: the sub alone, steps 1 and 3, 3 sliding or not */
        for (k = 0; k < 2; k++) {
            romi_init(52);
            romi_project()->drift = 0;
            for (t = 0; t < ROMI_TRACKS; t++)
                romi_project()->pat[0].tr[t].mute = t != ROMI_SUB;
            {
                romi_track_t *sb = &romi_project()->pat[0].tr[ROMI_SUB];
                for (t = 0; t < 16; t++) sb->step[t].flags = 0;
                sb->follow = 0;
                sb->step[0].flags = ROMI_ST_ON; sb->step[0].note = 0;
                sb->step[2].flags = ROMI_ST_ON; sb->step[2].note = 7;
                sb->slide = k ? 1u << 2 : 0;
                sb->p[3] = 0;
            }
            tap_button(ROMI_B_PLAY);
            run(1.0, k ? pb : pa, 0, 0);
        }
        for (t = 0; t < 2 * 44100; t++) diff += pa[t] != pb[t];
        CHECK(diff > 1000, "a slide sounds like a new attack (%u samples differ)", diff);
        /* stored, and version 13 still loads */
        romi_init(53);
        romi_project()->pat[0].tr[ROMI_STAB].slide = 0x0110;
        romi_project()->pat[0].tr[ROMI_STAB].glide = 77;
        n = romi_store_get(1, obj, sizeof obj);
        romi_init(54);
        CHECK(romi_store_set(1, obj, n) == 0 && romi_project()->pat[0].tr[ROMI_STAB].slide == 0x0110 &&
              romi_project()->pat[0].tr[ROMI_STAB].glide == 77, "slide and glide not stored");
        /* the same object as version 13: drop each track's three bytes, new sum */
        memcpy(o13, obj, 5); o13[3] = 13;
        for (m = 5, k = 5, t = 0; t < ROMI_TRACKS; t++) {
            memcpy(o13 + m, obj + k, 19 + 4 * ROMI_LFOS + 4); m += 19 + 4 * ROMI_LFOS + 4; k += 19 + 4 * ROMI_LFOS + 4 + 3 + 5 + 4 + 5 + 4;
            {
                uint32_t q;
                for (q = 0; q < ROMI_STEPS; q++, k += 4) {   /* (chance 0: sure, the old bits 0) */
                    o13[m++] = obj[k];
                    o13[m++] = obj[k + 1];
                }
            }
        }
        memcpy(o13 + m, obj + k, n - 4 - k); m += n - 4 - k;
        for (a1 = 1, c1 = 0, k = 0; k < m; k++) { a1 = (a1 + o13[k]) % 65521u; c1 = (c1 + a1) % 65521u; }
        a1 = c1 << 16 | a1;
        o13[m++] = (uint8_t)a1; o13[m++] = (uint8_t)(a1 >> 8); o13[m++] = (uint8_t)(a1 >> 16); o13[m++] = (uint8_t)(a1 >> 24);
        romi_init(55);
        CHECK(romi_store_set(1, o13, m) == 0, "a version 13 pattern did not load (%d)", romi_store_set(1, o13, m));
        CHECK(romi_project()->pat[0].tr[ROMI_STAB].slide == 0 && romi_project()->pat[0].tr[ROMI_STAB].glide == 24,
              "version 13: slide %04x glide %d", romi_project()->pat[0].tr[ROMI_STAB].slide, romi_project()->pat[0].tr[ROMI_STAB].glide);
    }

    /* the step chance, stepless: a held step's second knob, 1 % a click (x4 when fast), 1..100; it plays that often */
    {
        romi_track_t *tr;
        int k, hits;
        romi_init(61);
        tap_key(8);                                 /* PERC */
        tap_key(15);                                /* clear */
        tap_key(0);                                 /* step 1 on */
        tr = &romi_project()->pat[0].tr[ROMI_PERC];
        held_k = 1u << 0; frame(0);
        turn(ROMI_E_K2, -1);
        CHECK(ROMI_CHANCE(&tr->step[0]) == 99 || ROMI_CHANCE(&tr->step[0]) == 96, "chance after one click: %d", ROMI_CHANCE(&tr->step[0]));
        for (k = 0; k < 120; k++) turn(ROMI_E_K2, -1);
        CHECK(ROMI_CHANCE(&tr->step[0]) == 1, "chance at the bottom: %d", ROMI_CHANCE(&tr->step[0]));
        {
            int len0 = tr->len;
            turn(ROMI_E_ALGO, 6);                   /* held: ALGORITHM, the trig condition (not the length) */
            CHECK(tr->step[0].cond == 6 && tr->len == len0, "condition %d, length %d (was %d)", tr->step[0].cond, tr->len, len0);
        }
        turn(ROMI_E_ALGO, -6);
        held_k = 0; frame(0); frame(0);
        CHECK(tr->step[0].flags & ROMI_ST_ON, "the step went off");
        tr->step[0].chance = 33;
        tr->len = 1;                                /* every step is step 1 */
        romi_project()->drift = 0;
        tap_button(ROMI_B_PLAY);
        hits = romi_state(ROMI_Q_HITS + ROMI_PERC);
        for (k = 0; k < 600; k++) {
            int g0 = romi_state(ROMI_Q_GSTEP);
            while (romi_state(ROMI_Q_GSTEP) == g0) run(0.004, 0, 0, 0);
        }
        hits = romi_state(ROMI_Q_HITS + ROMI_PERC) - hits;
        CHECK(hits > 600 * 25 / 100 && hits < 600 * 41 / 100, "chance 33 %%: %d hits in 600 steps", hits);
    }

    /* the screensaver: after 2 minutes without a touch, drawn 30 times a second, lit by the music; a touch wakes it and
     * still acts (a knob still turns) */
    {
        int k, frames = 0, bpm;
        romi_init(71);
        tap_button(ROMI_B_PLAY);
        for (k = 0; k < 119000 / 17; k++) frame(0), run(0.017, 0, 0, 0);
        CHECK(!romi_state(ROMI_Q_SAVER), "screensaver before 2 minutes");
        for (k = 0; k < 2000 / 17; k++) frame(0), run(0.017, 0, 0, 0);
        CHECK(romi_state(ROMI_Q_SAVER), "no screensaver after 2 minutes");
        for (k = 0; k < 60; k++) { frame(0); run(0.017, 0, 0, 0); frames += last_dirty != 0; }
        CHECK(frames >= 25 && frames <= 36, "screensaver: %d frames drawn in a second", frames);
        snprintf(path, sizeof path, "%s/screen-saver.ppm", out);
        write_screen(path);
        bpm = romi_state(ROMI_Q_BPM);
        turn(ROMI_E_K1, 1);                         /* HOME: tempo */
        CHECK(!romi_state(ROMI_Q_SAVER) && romi_state(ROMI_Q_BPM) != bpm, "a knob: saver %d, bpm %d", romi_state(ROMI_Q_SAVER), romi_state(ROMI_Q_BPM));
        CHECK(last_dirty != 0, "woken: nothing redrawn");
    }

    /* the screensaver's mascot: in 30 % of the savers the style's own picture pumps with the kick instead of its
     * name (ro:MINImal a cone, suom1saundi the UFO, FRE3tek a speaker, schr4nz the gas mask, p5ydub the Om) */
    {
        static const char *const NM[5] = {"romi", "suomi", "tek", "sch", "psy"};
        int st, k, n, mascots = 0, tries = 300;
        romi_init(72);
        frame(0);
        tap_key(3);
        tap_button(ROMI_B_PLAY);
        for (k = 0; k < tries; k++) {
            now_ms += 121000u;
            frame(0);
            mascots += romi_state(ROMI_Q_MASCOT);
            tap_key(3);
        }
        CHECK(mascots > tries * 22 / 100 && mascots < tries * 38 / 100, "mascot: %d of %d savers (30 %%)", mascots, tries);
        for (st = 0; st < 5; st++) {
            int shot = 0;
            romi_project()->style = (uint8_t)st;
            for (n = 0; n < 80 && !shot; n++) {
                now_ms += 121000u;
                frame(0);
                if (romi_state(ROMI_Q_MASCOT)) {
                    for (k = 0; k < 40; k++) { frame(0); run(0.017, 0, 0, 0); }
                    snprintf(path, sizeof path, "%s/screen-mascot-%s.ppm", out, NM[st]);
                    write_screen(path);
                    shot = 1;
                }
                tap_key(3);
            }
            CHECK(shot, "mascot: none shown for style %d in 80 savers", st);
        }
        romi_project()->style = 0;
    }

    /* play variations: the first phrase as written; afterwards, over many phrases, the hits differ from what is
     * written now and then (ROT, THIN, GHOST, FILL, DROP), in every style; PROD: never */
    {
        int st2, w, k;
        for (w = 0; w < 2; w++)
            for (st2 = 0; st2 < (w ? 1 : 5); st2++) {
                int bar, first = -1, diff = 0;
                romi_init(91);
                frame(0);
                romi_project()->style = (uint8_t)st2;
                romi_project()->work = (uint8_t)w;
                romi_project()->drift = 0;
                romi_project()->chain = 0;      /* (one pattern, A, looping) */
                romi_project()->order = 0;
                for (k = 0; k < ROMI_TRACKS; k++) {
                    int j;
                    romi_track_t *tr = &romi_project()->pat[0].tr[k];
                    for (j = 0; j < 16; j++) tr->step[j].chance = 0, tr->step[j].cond = 0;
                    tr->dep_src = 0;
                    tr->acc_src = 0;
                    tr->len = 16;               /* (no polymeter: each bar the same as written) */
                }
                tap_button(ROMI_B_PLAY);
                for (bar = 0; bar < 64; bar++) {
                    int h = 0, prev = 0;
                    for (k = 0; k < ROMI_TRACKS; k++) prev += romi_state(ROMI_Q_HITS + k);
                    while (romi_state(ROMI_Q_GSTEP) < 16 * (bar + 1)) run(0.004, 0, 0, 0);
                    for (k = 0; k < ROMI_TRACKS; k++) h += romi_state(ROMI_Q_HITS + k);
                    h -= prev;
                    if (bar < 4) {
                        if (bar == 1) first = h;    /* (bar 0 counts the first step before PLAY's frame) */
                    } else if (h != first && bar % 4 != 0) {
                        diff++;
                    }
                }
                tap_button(ROMI_B_PLAY);
                if (w)
                    CHECK(diff == 0, "PROD: the bars played differently %d times", diff);
                else
                    CHECK(diff >= 4, "style %d: the play variations changed only %d of 48 bars", st2, diff);
                printf("play variations, style %d %s: %d of 48 bars differ\n", st2, w ? "PROD" : "LIVE", diff);
            }
        romi_project()->style = 0;
    }

    /* the links of version 15: trig conditions, FILL on ARP held, accents from another track, the LFOs restarted
     * by a track's hits, the ENV follower; and a version 14 pattern still loads */
    {
        static const struct { uint8_t cond; uint8_t bars; } C[6] = {
            {1, 0x55}, {2, 0xAA}, {7, 0x22}, {12, 0x04}, {ROMI_COND_FIRST, 0x01}, {ROMI_COND_NFIRST, 0xFE}};
        static uint8_t obj[ROMI_OBJ_MAX], o14[ROMI_OBJ_MAX];
        int c, bar, k;
        romi_track_t *tr;
        /* A:B and 1ST: a perc hit on step 1 of each bar, over 8 bars; which bars it played in */
        for (c = 0; c < 6; c++) {
            uint32_t played = 0;
            romi_init(81);
            romi_project()->drift = 0;
            romi_project()->work = 1;           /* PROD: as written, no play variations */
            tr = &romi_project()->pat[0].tr[ROMI_PERC];
            for (k = 0; k < 16; k++) tr->step[k].flags = 0;
            tr->len = 16;
            tr->dep_src = 0;
            tr->step[0].flags = ROMI_ST_ON; tr->step[0].chance = 0; tr->step[0].cond = C[c].cond; tr->step[0].shift = 0;
            tr->tshift = 0;
            {
                int prev = 0;                   /* (hits count from PLAY) */
                tap_button(ROMI_B_PLAY);
                for (bar = 0; bar < 8; bar++) { /* bar b's step 1 has fired once the step counter is past 16 b */
                    while (romi_state(ROMI_Q_GSTEP) < 16 * bar + 1) run(0.004, 0, 0, 0);
                    if (romi_state(ROMI_Q_HITS + ROMI_PERC) != prev) played |= 1u << bar;
                    prev = romi_state(ROMI_Q_HITS + ROMI_PERC);
                }
            }
            CHECK(played == C[c].bars, "condition %d: bars %02x, wanted %02x", C[c].cond, played, C[c].bars);
        }
        /* FILL: ARP held a while; a tap still mutates */
        romi_init(82);
        romi_project()->drift = 0;
        tr = &romi_project()->pat[0].tr[ROMI_PERC];
        for (k = 0; k < 16; k++) tr->step[k].flags = 0;
        tr->len = 16; tr->dep_src = 0; tr->tshift = 0;
        tr->step[0].flags = ROMI_ST_ON; tr->step[0].chance = 0; tr->step[0].cond = ROMI_COND_FILL; tr->step[0].shift = 0;
        tr->step[8].flags = ROMI_ST_ON; tr->step[8].chance = 0; tr->step[8].cond = ROMI_COND_PRE; tr->step[8].shift = 0;
        tap_button(ROMI_B_PLAY);
        {
            int h0 = romi_state(ROMI_Q_HITS + ROMI_PERC);
            run(64 * 15.0 / 126, 0, 0, 0);          /* four bars without FILL: neither (PRE follows the FILL step) */
            CHECK(romi_state(ROMI_Q_HITS + ROMI_PERC) == h0, "FILL off: %d hits", romi_state(ROMI_Q_HITS + ROMI_PERC) - h0);
            held_b = 1u << ROMI_B_ARP;
            for (k = 0; k < 20; k++) frame(0);      /* 340 ms */
            CHECK(romi_state(ROMI_Q_FILL), "ARP held: no FILL");
            {                                       /* two whole bars with FILL: both, twice */
                int g1 = (romi_state(ROMI_Q_GSTEP) + 15) / 16 * 16;
                while (romi_state(ROMI_Q_GSTEP) < g1) { run(0.004, 0, 0, 0); frame(0); }
                h0 = romi_state(ROMI_Q_HITS + ROMI_PERC);
                while (romi_state(ROMI_Q_GSTEP) < g1 + 32) { run(0.004, 0, 0, 0); frame(0); }
            }
            k = romi_state(ROMI_Q_HITS + ROMI_PERC) - h0;
            CHECK(k == 4, "FILL on: %d hits in two bars (FILL and PRE)", k);
            held_b = 0; frame(0);
            CHECK(!romi_state(ROMI_Q_FILL), "ARP let go: FILL still on");
        }
        /* accent from another track: the hat takes the kick's accents */
        romi_init(83);
        romi_project()->drift = 0;
        {
            romi_track_t *kk = &romi_project()->pat[0].tr[ROMI_KICK], *hh = &romi_project()->pat[0].tr[ROMI_HAT];
            int acc_on = 0, acc_off = 0;
            for (k = 0; k < 16; k++) {
                kk->step[k].flags = (uint8_t)(k % 4 == 0 ? ROMI_ST_ON | (k == 0 ? ROMI_ST_ACC : 0u) : 0u);
                kk->step[k].chance = 0; kk->step[k].cond = 0; kk->step[k].shift = 0;
                hh->step[k].flags = k % 4 == 0 ? ROMI_ST_ON : 0; hh->step[k].chance = 0; hh->step[k].cond = 0; hh->step[k].shift = 0;
            }
            kk->len = hh->len = 16; hh->dep_src = 0; hh->tshift = kk->tshift = 0;
            tap_key(5);                             /* HAT */
            tap_button(ROMI_B_SEQ); tap_button(ROMI_B_SEQ);   /* LINK */
            turn(ROMI_E_K4, 1);
            CHECK(hh->acc_src == 1, "ACCENT on LINK: %d", hh->acc_src);
            tap_button(ROMI_B_PLAY);
            for (k = 0; k < 64; k++) {
                int g0 = romi_state(ROMI_Q_GSTEP);
                while (romi_state(ROMI_Q_GSTEP) == g0) run(0.004, 0, 0, 0);
                if ((g0 & 3) == 0) {
                    if ((g0 & 15) == 0) acc_on += romi_state(ROMI_Q_ACC + ROMI_HAT);
                    else acc_off += romi_state(ROMI_Q_ACC + ROMI_HAT);
                }
            }
            CHECK(acc_on == 4 && acc_off == 0, "accent link: %d on the kick's accents (of 4), %d elsewhere", acc_on, acc_off);
        }
        /* RESTART: the hat's LFO starts again on every kick (a beat apart: its 4-bar LFO never passes a beat) */
        romi_init(84);
        romi_project()->drift = 0;
        {
            romi_track_t *hh = &romi_project()->pat[0].tr[ROMI_HAT];
            int maxph = 0, ph;
            hh->lfo[0].rate = 8; hh->lfo[0].depth = 40;
            tap_key(5);
            tap_button(ROMI_B_LFO); tap_button(ROMI_B_LFO); tap_button(ROMI_B_LFO);
            CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_MOD, "MOD page: %d", romi_state(ROMI_Q_PAGE));
            turn(ROMI_E_K1, 1);
            CHECK(hh->lfo_rst == 1, "RESTART: %d", hh->lfo_rst);
            tap_button(ROMI_B_PLAY);
            for (k = 0; k < 400; k++) {
                run(0.01, 0, 0, 0);
                ph = romi_state(ROMI_Q_LFOPH + ROMI_HAT);
                if (ph > maxph) maxph = ph;
            }
            CHECK(maxph > 5 && maxph < 70, "RESTART: the LFO's phase went to %d/1000 (a beat of a long LFO: < 70)", maxph);
            /* ENV: the hat's level follows the kick, down */
            turn(ROMI_E_K2, 1);
            turn(ROMI_E_K3, -40);
            CHECK(hh->env_src == 1 && hh->env_depth == -64 && hh->env_tgt == 4, "ENV: src %d depth %d target %d",
                  hh->env_src, hh->env_depth, hh->env_tgt);
        }
        {
            double a, b2;
            for (k = 0; k < 2; k++) {
                romi_init(85);
                romi_project()->drift = 0;
                for (c = 0; c < ROMI_TRACKS; c++) romi_project()->pat[0].tr[c].mute = c != ROMI_HAT && c != ROMI_KICK;
                romi_project()->pat[0].tr[ROMI_KICK].level = 0;   /* the kick unheard, still followed */
                if (k) { romi_project()->pat[0].tr[ROMI_HAT].env_src = 1; romi_project()->pat[0].tr[ROMI_HAT].env_depth = -64; }
                tap_button(ROMI_B_PLAY);
                run(4.0, 0, 0, k ? &b2 : &a);
            }
            CHECK(b2 < a * 0.9 && b2 > 0.0, "ENV: hat rms %f with the kick ducking it, %f without", b2, a);
        }
        /* stored; a version 14 pattern loads without them */
        romi_init(86);
        tr = &romi_project()->pat[0].tr[ROMI_PERC];
        tr->acc_src = 1; tr->lfo_rst = 2; tr->env_src = 3; tr->env_depth = -20; tr->env_tgt = 7; tr->step[5].cond = 9;
        {
            uint32_t n = romi_store_get(1, obj, sizeof obj), m, kk, t, a1, c1;
            romi_init(87);
            tr = &romi_project()->pat[0].tr[ROMI_PERC];
            CHECK(romi_store_set(1, obj, n) == 0 && tr->acc_src == 1 && tr->lfo_rst == 2 && tr->env_src == 3 &&
                  tr->env_depth == -20 && tr->env_tgt == 7 && tr->step[5].cond == 9, "the links not stored");
            memcpy(o14, obj, 5); o14[3] = 14;
            for (m = 5, kk = 5, t = 0; t < ROMI_TRACKS; t++) {
                uint32_t q, hd = 19 + 4 * ROMI_LFOS + 4 + 3;
                memcpy(o14 + m, obj + kk, hd); m += hd; kk += hd + 5 + 4 + 5;
                for (q = 0; q < ROMI_STEPS; q++, kk += 4) {
                    o14[m++] = obj[kk]; o14[m++] = obj[kk + 1]; o14[m++] = obj[kk + 2];
                }
            }
            memcpy(o14 + m, obj + kk, n - 4 - kk); m += n - 4 - kk;
            for (a1 = 1, c1 = 0, kk = 0; kk < m; kk++) { a1 = (a1 + o14[kk]) % 65521u; c1 = (c1 + a1) % 65521u; }
            a1 = c1 << 16 | a1;
            o14[m++] = (uint8_t)a1; o14[m++] = (uint8_t)(a1 >> 8); o14[m++] = (uint8_t)(a1 >> 16); o14[m++] = (uint8_t)(a1 >> 24);
            romi_init(88);
            tr = &romi_project()->pat[0].tr[ROMI_PERC];
            CHECK(romi_store_set(1, o14, m) == 0 && tr->acc_src == 0 && tr->env_src == 0 && tr->step[5].cond == 0,
                  "version 14 did not load (%d)", romi_store_set(1, o14, m));
        }
    }

    /* GLO held 2 s: the other style. The picture collapses (a beep); to suom1saundi the UFO (3.9 s, a jingle), to
     * ro:MINImal the name flies in (2 s); then the style changes. A tap on GLO still turns its pages, a short hold
     * nothing; a touch skips the show */
    {
        int k, f, m;
        double e = 0.0, mid = 0.0, after;
        romi_init(90);
        tap_button(ROMI_B_PLAY);                /* the music goes out with the picture and comes back with the fade */
        tap_button(ROMI_B_GLO);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_GLOBAL && !romi_state(ROMI_Q_UFO), "GLO tap: page %d", romi_state(ROMI_Q_PAGE));
        held_b |= 1u << ROMI_B_GLO;
        for (k = 0; k < 60; k++) frame(0);      /* 1 s: not yet */
        held_b &= ~(1u << ROMI_B_GLO);
        frame(0);
        CHECK(!romi_state(ROMI_Q_UFO) && romi_project()->style == ROMI_START_STYLE && romi_state(ROMI_Q_PAGE) == ROMI_PG_GLOBAL,
              "GLO held 1 s: ufo %d page %d", romi_state(ROMI_Q_UFO), romi_state(ROMI_Q_PAGE));
        for (m = 1; m <= 2; m++) {
            pick_genre(m == 1 ? 1 : 0);
            CHECK(romi_state(ROMI_Q_UFO) == m, "GLO held 2 s: show %d, not %d", romi_state(ROMI_Q_UFO), m);
            for (f = 0, e = 0.0, mid = 0.0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
                romi_input(held_b, held_k, (const int32_t[ROMI_NE]){0}, now_ms);
                last_dirty = romi_dirty();
                for (k = 0; k < 6; k++) {
                    int i;
                    romi_render(blk, 128, 4096);
                    for (i = 0; i < 256; i++) e += (double)blk[i] * blk[i];
                    if (m == 2 && f >= 30 && f < 100)   /* the fly-in after the smack: nothing */
                        for (i = 0; i < 256; i++) mid += (double)blk[i] * blk[i];
                }
                if ((m == 1 && (f == 4 || f == 12 || f == 22 || f == 60 || f == 135 || f == 160 || f == 175 || f == 220)) ||
                    (m == 2 && (f == 8 || f == 30 || f == 40 || f == 50 || f == 60 || f == 100))) {
                    snprintf(path, sizeof path, "%s/screen-change%d-%03d.ppm", out, m, f);
                    write_screen(path);
                }
                now_ms += 17;
            }
            printf("style change %d: %d frames of 17 ms, sound %.3g, quiet %.3g\n", m, f, e, mid);
            CHECK(m == 1 || mid < 1e9, "fly-in: the music still plays (%g)", mid);
            CHECK(m == 1 ? f > 220 && f < 240 : f > 108 && f < 125, "show %d: %d frames", m, f);
            CHECK(e > (m == 1 ? 1e15 : 1e13), "show %d: no sound (%g)", m, e);
            snprintf(path, sizeof path, "%s/screen-change%d-fade.ppm", out, m);
            frame(0); frame(0); frame(0); frame(0);
            write_screen(path);
            for (k = 0; k < 40; k++) frame(0);
            for (after = 0.0, k = 0; k < 60; k++) {
                int i;
                romi_render(blk, 128, 4096);
                for (i = 0; i < 256; i++) after += (double)blk[i] * blk[i];
            }
            CHECK(after > 1e13 && romi_state(ROMI_Q_PLAYING), "after show %d: no music (%g)", m, after);
            CHECK(romi_project()->style == (m == 1) && romi_state(ROMI_Q_PAGE) == ROMI_PG_GLOBAL,
                  "after show %d: style %d page %d", m, romi_project()->style, romi_state(ROMI_Q_PAGE));
        }
        pick_genre(1);
        frame(0); frame(0);
        tap_key(3);                     /* a touch: straight to the end */
        CHECK(!romi_state(ROMI_Q_UFO) && romi_project()->style == 1, "show skipped: %d style %d",
              romi_state(ROMI_Q_UFO), romi_project()->style);
    }

    /* the show on the FM-1's loop: the panel read every millisecond (app_input_only) and a slow screen, one picture
     * in 120 ms. The show waits for its pictures: it takes longer, and every second of its 80 frames at least is drawn
     * (before, it stepped on at every read and ran past the screen in real time, most pictures never shown) */
    {
        int k, pics = 0, ms;
        romi_init(91);
        for (k = 0; k < 10; k++) frame(0);
        pick_genre(2);
        CHECK(romi_state(ROMI_Q_UFO) == 3, "HOME held: show %d", romi_state(ROMI_Q_UFO));
        for (ms = 0; ms < 120000 && romi_state(ROMI_Q_UFO); ms++) {
            romi_input(held_b, held_k, (const int32_t[ROMI_NE]){0}, now_ms);
            if (ms % 120 == 0)
                pics += romi_dirty() != 0;
            if (ms % 3 == 0)
                romi_render(blk, 128, 4096);
            now_ms += 1;
        }
        printf("FRE3tek's show on a slow screen: %d pictures in %d ms\n", pics, ms);
        CHECK(!romi_state(ROMI_Q_UFO) && romi_project()->style == 2, "slow screen: show %d style %d",
              romi_state(ROMI_Q_UFO), romi_project()->style);
        CHECK(pics >= 38, "slow screen: only %d pictures of the show drawn (80 frames, at most two a picture)", pics);   /* (before: 22) */
    }

    /* power-on: the style's own show without the collapse (ro:MINImal: the name flies in), then the fade; a touch
     * ends it and still acts. SAVE held long: no standby any more */
    {
        int k, f;
        uint32_t lb, lk, db, dk;
        double e;
        romi_init(93);
        frame(0);
        CHECK(romi_state(ROMI_Q_UFO) == (ROMI_START_STYLE ? 1 : 2), "power-on: show %d", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 300 && romi_state(ROMI_Q_UFO); f++) frame(0);
        CHECK(!romi_state(ROMI_Q_UFO) && f > 70 && f < (ROMI_START_STYLE ? 230 : 100), "power-on show: %d frames", f);
        CHECK(romi_project()->style == ROMI_START_STYLE, "power-on show changed the style");
        romi_init(94);
        frame(0);
        tap_button(ROMI_B_PLAY);                /* a touch: the intro ends and PLAY plays */
        CHECK(!romi_state(ROMI_Q_UFO) && romi_state(ROMI_Q_PLAYING), "intro: %d, playing %d", romi_state(ROMI_Q_UFO),
              romi_state(ROMI_Q_PLAYING));
        for (k = 0; k < 30; k++) frame(0);
        held_b |= 1u << ROMI_B_SAVE;               /* SAVE held 3 s: saved, the slots shown, nothing else (no standby) */
        for (k = 0; k < 180; k++) frame(0);
        CHECK(romi_state(ROMI_Q_SLOTSHOW) && romi_state(ROMI_Q_PLAYING), "SAVE held: slots %d, playing %d",
              romi_state(ROMI_Q_SLOTSHOW), romi_state(ROMI_Q_PLAYING));
        held_b &= ~(1u << ROMI_B_SAVE);
        frame(0);
        romi_lights(&lb, &lk, &db, &dk);
        for (e = 0.0, k = 0; k < 60; k++) {
            int i;
            romi_render(blk, 128, 4096);
            for (i = 0; i < 256; i++) e += (double)blk[i] * blk[i];
        }
        CHECK(lb && e > 1e9 && !romi_state(ROMI_Q_SLOTSHOW), "after SAVE held: lights %u, sound %g", lb, e);
    }

    /* FRE3tek (HOME held 2 s): the tube collapses, a wall of speakers pumps, the name slams in; free tekno at 180,
     * F phrygian, KICK ACID HAT TRIBE SCREAM SIREN; HOME held again goes home to ro:MINImal. A tap on HOME
     * still turns its pages, a shorter hold nothing */
    {
        int k, f, i, kicks = 0, acid = 0;
        double peak, rms;
        romi_init(150);
        frame(0);
        tap_key(3);                                 /* (the intro away) */
        tap_button(ROMI_B_HOME);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_ENGINE && !romi_state(ROMI_Q_UFO), "HOME tap: page %d",
              romi_state(ROMI_Q_PAGE));
        tap_button(ROMI_B_HOME);
        pick_genre(2);
        CHECK(romi_state(ROMI_Q_UFO) == 3, "HOME held: no FRE3tek show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
            frame(0);
            if (f == 30 || f == 60 || f == 82 || f == 95) {
                snprintf(path, sizeof path, "%s/screen-tek-%03d.ppm", out, f);
                write_screen(path);
            }
        }
        CHECK(romi_project()->style == 2 && romi_project()->bpm == 180 && romi_project()->scale == 2,
              "FRE3tek: style %d bpm %d scale %d", romi_project()->style, romi_project()->bpm, romi_project()->scale);
        for (k = 0; k < 40; k++) frame(0);
        snprintf(path, sizeof path, "%s/screen-tek.ppm", out);
        write_screen(path);
        {
            const romi_pattern_t *a = &romi_project()->pat[0];
            for (i = 0; i < 16; i++) {
                kicks += (a->tr[ROMI_KICK].step[i].flags & ROMI_ST_ON) && (i & 3) == 0;
                acid += (a->tr[ROMI_SUB].step[i].flags & ROMI_ST_ON) != 0;
            }
            CHECK(kicks == 4 && acid >= 8, "FRE3tek: %d kicks on the beats, %d acid steps", kicks, acid);
            CHECK(a->tr[ROMI_CLICK].engine == ROMI_ENG_NOISE && a->tr[ROMI_STAB].engine == ROMI_ENG_PIIP,
                  "FRE3tek engines: %d %d", a->tr[ROMI_STAB].engine, a->tr[ROMI_CLICK].engine);
        }
        tap_button(ROMI_B_PLAY);
        run(4.0, 0, &peak, &rms);
        printf("fre3tek: peak %.3f rms %.3f\n", peak, rms);
        CHECK(peak > 0.2 && peak < 1.01 && rms > 0.03, "FRE3tek sound: peak %g rms %g", peak, rms);

        /* schr4nz: GLO held 2 s in FRE3tek (and only there): stripes, a gas mask breathing, the name pressed down;
         * Schranz at 150, G minor, KICK RUMBLE HAT METAL CLAP ALARM. GLO held again: back to FRE3tek */
        pick_genre(3);
        CHECK(romi_state(ROMI_Q_UFO) == 4, "GLO held in FRE3tek: no schr4nz show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
            frame(0);
            if (f == 30 || f == 70 || f == 110 || f == 118 || f == 150) {
                snprintf(path, sizeof path, "%s/screen-sch-%03d.ppm", out, f);
                write_screen(path);
            }
        }
        CHECK(romi_project()->style == 3 && romi_project()->bpm == 150 && romi_project()->scale == 0,
              "schr4nz: style %d bpm %d scale %d", romi_project()->style, romi_project()->bpm, romi_project()->scale);
        for (k = 0; k < 40; k++) frame(0);
        snprintf(path, sizeof path, "%s/screen-sch.ppm", out);
        write_screen(path);
        {
            const romi_pattern_t *a = &romi_project()->pat[0];
            int rum = 0, met = 0, hats = 0;
            kicks = 0;
            for (i = 0; i < 16; i++) {
                kicks += (a->tr[ROMI_KICK].step[i].flags & ROMI_ST_ON) && (i & 3) == 0;
                rum += (a->tr[ROMI_SUB].step[i].flags & ROMI_ST_ON) && (i & 3) != 0;
                hats += (a->tr[ROMI_HAT].step[i].flags & ROMI_ST_ON) != 0;
                met += (a->tr[ROMI_PERC].step[i].flags & ROMI_ST_ON) != 0;
            }
            CHECK(kicks == 4 && rum >= 8 && hats >= 12 && met >= 5, "schr4nz: kicks %d rumble %d hats %d metal %d",
                  kicks, rum, hats, met);
            CHECK(a->tr[ROMI_STAB].engine == ROMI_ENG_NOISE && a->tr[ROMI_CLICK].engine == ROMI_ENG_PIIP &&
                  a->tr[ROMI_CLICK].mute && a->tr[ROMI_SUB].sc == 127, "schr4nz engines: %d %d",
                  a->tr[ROMI_STAB].engine, a->tr[ROMI_CLICK].engine);
            for (i = 0; i < 16; i++)
                if (a->tr[ROMI_STAB].step[i].flags & ROMI_ST_ON)
                    CHECK(i == 4 || i == 12 || i == 3 || i == 11 || i == 15, "schr4nz clap on step %d", i + 1);
        }
        tap_button(ROMI_B_PLAY);
        tap_button(ROMI_B_PLAY);
        run(4.0, 0, &peak, &rms);
        printf("schr4nz: peak %.3f rms %.3f\n", peak, rms);
        CHECK(peak > 0.2 && peak < 1.01 && rms > 0.03, "schr4nz sound: peak %g rms %g", peak, rms);

        /* neur0funk: HOME held 2 s in schr4nz: an oscilloscope, a sine beating into a reese, glitches, the name
         * coming in letter by letter; drum & bass at 174, F minor: KICK REESE HAT SNARE STAB RISER; the two-step,
         * the snare on two and four. GLO held: back to schr4nz */
        pick_genre(5);
        CHECK(romi_state(ROMI_Q_UFO) == 6, "HOME held in schr4nz: no neur0funk show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
            frame(0);
            if (f == 20 || f == 60 || f == 100 || f == 120 || f == 150) {
                snprintf(path, sizeof path, "%s/screen-neu-%03d.ppm", out, f);
                write_screen(path);
            }
        }
        CHECK(romi_project()->style == 5 && romi_project()->bpm == 174 && romi_project()->scale == 0 &&
              romi_project()->root == 29, "neur0funk: style %d bpm %d scale %d root %d", romi_project()->style,
              romi_project()->bpm, romi_project()->scale, romi_project()->root);
        for (k = 0; k < 40; k++) frame(0);
        snprintf(path, sizeof path, "%s/screen-neu.ppm", out);
        write_screen(path);
        {
            const romi_pattern_t *a = &romi_project()->pat[0];
            int ks = 0, sn2 = 0, ree = 0, hats = 0;
            for (i = 0; i < 16; i++) {
                ks += (a->tr[ROMI_KICK].step[i].flags & ROMI_ST_ON) != 0;
                ree += (a->tr[ROMI_SUB].step[i].flags & ROMI_ST_ON) != 0;
                hats += (a->tr[ROMI_HAT].step[i].flags & ROMI_ST_ON) != 0;
            }
            sn2 = (a->tr[ROMI_PERC].step[4].flags & (ROMI_ST_ON | ROMI_ST_ACC)) == (ROMI_ST_ON | ROMI_ST_ACC) &&
                  (a->tr[ROMI_PERC].step[12].flags & (ROMI_ST_ON | ROMI_ST_ACC)) == (ROMI_ST_ON | ROMI_ST_ACC);
            CHECK((a->tr[ROMI_KICK].step[0].flags & ROMI_ST_ON) && ks >= 2 && ks <= 3 &&
                  !(a->tr[ROMI_KICK].step[4].flags & ROMI_ST_ON) && !(a->tr[ROMI_KICK].step[12].flags & ROMI_ST_ON),
                  "neur0funk: the kick not a two-step (%d kicks)", ks);
            CHECK(sn2, "neur0funk: the snare not on two and four");
            CHECK(ree >= 4 && hats >= 4, "neur0funk: reese %d hats %d", ree, hats);
            CHECK(a->tr[ROMI_STAB].engine == ROMI_ENG_STAB && a->tr[ROMI_CLICK].engine == ROMI_ENG_NOISE &&
                  a->tr[ROMI_CLICK].mute, "neur0funk engines: %d %d", a->tr[ROMI_STAB].engine, a->tr[ROMI_CLICK].engine);
        }
        tap_button(ROMI_B_PLAY);
        tap_button(ROMI_B_PLAY);
        run(4.0, 0, &peak, &rms);
        printf("neur0funk: peak %.3f rms %.3f\n", peak, rms);
        CHECK(peak > 0.2 && peak < 1.01 && rms > 0.03, "neur0funk sound: peak %g rms %g", peak, rms);
        pick_genre(3);
        CHECK(romi_state(ROMI_Q_UFO) == 4, "GLO held in neur0funk: back with schr4nz's show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) frame(0);
        CHECK(romi_project()->style == 3, "back from neur0funk: style %d", romi_project()->style);
        pick_genre(2);
        CHECK(romi_state(ROMI_Q_UFO) == 3, "GLO held in schr4nz: back with FRE3tek's show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) frame(0);
        CHECK(romi_project()->style == 2, "back from schr4nz: style %d", romi_project()->style);

        pick_genre(0);
        CHECK(romi_state(ROMI_Q_UFO) == 2, "HOME held in FRE3tek: back with the fly-in (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) frame(0);
        CHECK(romi_project()->style == 0, "back from FRE3tek: style %d", romi_project()->style);
    }

    /* psydub (HOME held 2 s in suom1saundi): the tube collapses, an Om is drawn in earth tones on sand, the name
     * arrives with its echoes; psytrance and dub at 100, D phrygian, KICK DUB HAT BUBBLE CHORD PING. HOME held again
     * goes back to suom1saundi, GLO held home to ro:MINImal. From ro:MINImal HOME still leads to FRE3tek. */
    {
        int k, f, i, kicks = 0, dub = 0, bub = 0;
        double peak, rms;
        romi_init(160);
        frame(0);
        tap_key(3);                                 /* (the intro away) */
        pick_genre(1);
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) frame(0);
        CHECK(romi_project()->style == 1, "psydub test: suom1saundi first (style %d)", romi_project()->style);
        pick_genre(4);
        CHECK(romi_state(ROMI_Q_UFO) == 5, "HOME held in suom1saundi: no psydub show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
            frame(0);
            if (f == 100 || f == 130 || f == 160 || f == 185) {
                snprintf(path, sizeof path, "%s/screen-psy-%03d.ppm", out, f);
                write_screen(path);
            }
        }
        CHECK(romi_project()->style == 4 && romi_project()->bpm == 100 && romi_project()->scale == 2,
              "psydub: style %d bpm %d scale %d", romi_project()->style, romi_project()->bpm, romi_project()->scale);
        for (k = 0; k < 40; k++) frame(0);
        snprintf(path, sizeof path, "%s/screen-psy.ppm", out);
        write_screen(path);
        {
            const romi_pattern_t *a = &romi_project()->pat[0];
            for (i = 0; i < 16; i++) {
                kicks += (a->tr[ROMI_KICK].step[i].flags & ROMI_ST_ON) && (i & 3) == 0;
                dub += (a->tr[ROMI_SUB].step[i].flags & ROMI_ST_ON) != 0;
                bub += (a->tr[ROMI_PERC].step[i].flags & ROMI_ST_ON) != 0;
                if (a->tr[ROMI_SUB].step[i].flags & ROMI_ST_ON)
                    CHECK((i & 3) != 0, "psydub: the dub bass sits on the kick (step %d)", i + 1);
            }
            CHECK(kicks == 4 && dub >= 3 && dub <= 7 && bub >= 3, "psydub: kicks %d dub %d bubble %d", kicks, dub, bub);
            CHECK(a->tr[ROMI_STAB].engine == ROMI_ENG_STAB && a->tr[ROMI_CLICK].engine == ROMI_ENG_PIIP,
                  "psydub engines: %d %d", a->tr[ROMI_STAB].engine, a->tr[ROMI_CLICK].engine);
            CHECK(a->tr[ROMI_STAB].dly > 100 && a->tr[ROMI_SUB].sc == 90, "psydub: chord send %d, bass duck %d",
                  a->tr[ROMI_STAB].dly, a->tr[ROMI_SUB].sc);
        }
        tap_button(ROMI_B_PLAY);
        run(5.0, 0, &peak, &rms);
        printf("psydub: peak %.3f rms %.3f\n", peak, rms);
        CHECK(peak > 0.15 && peak < 1.01 && rms > 0.02, "psydub sound: peak %g rms %g", peak, rms);
        tap_button(ROMI_B_PLAY);
        pick_genre(1);
        CHECK(romi_state(ROMI_Q_UFO) == 1, "HOME held in psydub: back with suom1saundi's show (%d)", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) frame(0);
        CHECK(romi_project()->style == 1, "back from psydub: style %d", romi_project()->style);
    }

    /* the mixer (ENV held 0.6 s, in every style): the six levels on K1..K4, ALGO, SELECT; a black key a track in or
     * out at once (and its sound with it, tails too), held: only while held; white keys the group, SEL + a knob moves
     * it, black key 7 takes it in and out; ENV tapped: the page MIX, the mixer closed */
    {
        int k, st;
        double peak, rms, peak2, rms2;
        romi_init(33);
        frame(0);
        tap_key(3);
        tap_button(ROMI_B_PLAY);
        held_b |= 1u << ROMI_B_ENV;
        for (k = 0; k < 40; k++) frame(0);
        held_b &= ~(1u << ROMI_B_ENV);
        frame(0);
        CHECK(romi_state(ROMI_Q_MIXER) == 1 && romi_state(ROMI_Q_PAGE) != ROMI_PG_MIX, "ENV held: no mixer (%d, page %d)",
              romi_state(ROMI_Q_MIXER), romi_state(ROMI_Q_PAGE));
        snprintf(path, sizeof path, "%s/screen-mixer.ppm", out);
        for (k = 0; k < 20; k++) frame(0);
        write_screen(path);
        st = romi_project()->pat[0].tr[ROMI_SUB].level;
        turn(ROMI_E_K2, -10);
        CHECK(romi_project()->pat[0].tr[ROMI_SUB].level == st - 10, "mixer K2: sub level %d (was %d)",
              romi_project()->pat[0].tr[ROMI_SUB].level, st);
        st = romi_project()->pat[0].tr[ROMI_CLICK].level;
        k = romi_state(ROMI_Q_TRACK);
        turn(ROMI_E_SELECT, 5);
        CHECK(romi_project()->pat[0].tr[ROMI_CLICK].level == (st + 5 > 127 ? 127 : st + 5), "mixer SELECT: track 6");
        CHECK(romi_state(ROMI_Q_TRACK) == k, "mixer SELECT moved the track (%d)", romi_state(ROMI_Q_TRACK));
        for (k = 0; k < 6; k++)                     /* all out but the kick, at once */
            if (k)
                tap_key((int[]){1, 3, 5, 8, 10, 13}[k]);
        for (k = 1; k < 6; k++)
            CHECK(romi_project()->pat[0].tr[k].mute != romi_project()->pat[1].tr[k].mute ||
                  romi_project()->pat[0].tr[k].mute, "mixer: black key %d did not mute", k + 1);
        run(1.0, 0, &peak, &rms);
        held_k |= 1u << 1;                          /* the kick held: out while held */
        for (k = 0; k < 20; k++) frame(0);
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].mute == 1, "mixer: kick not out while held");
        run(0.5, 0, &peak2, &rms2);
        CHECK(rms2 < rms * 0.05, "mixer: all out, still sound (rms %g of %g)", rms2, rms);
        held_k &= ~(1u << 1);
        frame(0);
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].mute == 0, "mixer: kick not back at the release");
        tap_key(0);                                 /* the group: hat and perc */
        tap_key(0);
        tap_key(4);
        tap_key(6);
        tap_key(15);                                /* black key 7: the group in */
        CHECK(!romi_project()->pat[0].tr[ROMI_HAT].mute && !romi_project()->pat[0].tr[ROMI_PERC].mute &&
              romi_project()->pat[0].tr[ROMI_SUB].mute, "mixer: group key: hat %d perc %d sub %d",
              romi_project()->pat[0].tr[ROMI_HAT].mute, romi_project()->pat[0].tr[ROMI_PERC].mute,
              romi_project()->pat[0].tr[ROMI_SUB].mute);
        {
            int h = romi_project()->pat[0].tr[ROMI_HAT].level, pc = romi_project()->pat[0].tr[ROMI_PERC].level;
            int s0 = romi_project()->pat[0].tr[ROMI_SUB].level, k1 = romi_project()->pat[0].tr[ROMI_KICK].level;
            held_b |= 1u << ROMI_B_SEL;
            frame(0);
            turn(ROMI_E_K1, -8);
            held_b &= ~(1u << ROMI_B_SEL);
            frame(0);
            CHECK(romi_project()->pat[0].tr[ROMI_HAT].level == h - 8 && romi_project()->pat[0].tr[ROMI_PERC].level == pc - 8 &&
                  romi_project()->pat[0].tr[ROMI_SUB].level == s0 && romi_project()->pat[0].tr[ROMI_KICK].level == k1,
                  "mixer group: hat %d perc %d (were %d %d)", romi_project()->pat[0].tr[ROMI_HAT].level,
                  romi_project()->pat[0].tr[ROMI_PERC].level, h, pc);
            CHECK(romi_project()->pat[0].tr[ROMI_HAT].mute == 0, "mixer: SEL let go muted a track");
        }
        tap_button(ROMI_B_ENV);
        CHECK(romi_state(ROMI_Q_MIXER) == 0 && romi_state(ROMI_Q_PAGE) == ROMI_PG_MIX, "ENV tap: mixer %d page %d",
              romi_state(ROMI_Q_MIXER), romi_state(ROMI_Q_PAGE));
        printf("mixer: all out rms %.5f of %.4f\n", rms2, rms);
    }

    /* the style SUOMI (GLO held 2 s): suom1saundi's voices and rules; the bass pumps, three sixteenths after the
     * kick or two, never on it; it plays clean; B..D from A; stored; back to ro:MINImal */
    {
        static uint8_t obj[ROMI_NOBJ][ROMI_OBJ_MAX];
        uint32_t len[ROMI_NOBJ];
        int g, k, pumping = 0, rolls = 0;
        double peak, rms;
        romi_init(91);
        CHECK(romi_project()->style == ROMI_START_STYLE, "start style %d", romi_project()->style);
        secret();
        CHECK(romi_project()->style == 1 && romi_project()->bpm == 145 && romi_project()->scale == 4,
              "SUOMI: style %d bpm %d scale %d", romi_project()->style, romi_project()->bpm, romi_project()->scale);
        CHECK(romi_project()->pat[0].tr[ROMI_SUB].sc == 127 && romi_project()->pat[0].tr[ROMI_SUB].glide == 50,
              "SUOMI: the bass's duck %d glide %d", romi_project()->pat[0].tr[ROMI_SUB].sc, romi_project()->pat[0].tr[ROMI_SUB].glide);
        snprintf(path, sizeof path, "%s/screen-suomi.ppm", out);
        write_screen(path);
        for (g = 0; g < 60; g++) {              /* NEW held: whole grooves */
            const romi_track_t *kk, *bs;
            int on_kick = 0, hits = 0, roll = 0;
            held_k = 1u << 22; for (k = 0; k < 32; k++) frame(0); held_k = 0; frame(0);
            kk = &romi_project()->pat[0].tr[ROMI_KICK]; bs = &romi_project()->pat[0].tr[ROMI_SUB];
            for (k = 0; k < 16; k += 4)
                CHECK(kk->step[k].flags & ROMI_ST_ON, "SUOMI groove %d: no kick on %d", g, k);
            for (k = 0; k < 16; k++)
                if (bs->step[k].flags & ROMI_ST_ON) {
                    hits++;
                    on_kick += (k & 3) == 0;
                }
            for (k = 0; k < 12; k += 4)
                roll += (bs->step[k + 1].flags & ROMI_ST_ON) && (bs->step[k + 2].flags & ROMI_ST_ON) && (bs->step[k + 3].flags & ROMI_ST_ON);
            CHECK(on_kick == 0, "SUOMI groove %d: the bass on the kick %d times", g, on_kick);
            pumping += hits >= 8;
            rolls += roll == 3;
            CHECK(memcmp(&romi_project()->pat[0], &romi_project()->pat[1], sizeof romi_project()->pat[0]) &&
                  memcmp(&romi_project()->pat[0], &romi_project()->pat[3], sizeof romi_project()->pat[0]),
                  "SUOMI groove %d: a variation the same as A", g);
        }
        printf("suomi: %d of 60 grooves with a pumping bass, %d rolling (kick bass bass bass)\n", pumping, rolls);
        CHECK(pumping >= 55 && rolls >= 25, "SUOMI: pumping %d, rolling %d of 60", pumping, rolls);
        tap_button(ROMI_B_PLAY);
        run(6.0, 0, &peak, &rms);
        printf("suomi: peak %.3f rms %.3f\n", peak, rms);
        CHECK(peak > 0.3 && peak <= 1.0 && rms > 0.05 && rms < 0.5, "SUOMI plays: peak %f rms %f", peak, rms);
        tap_button(ROMI_B_SAVE);
        romi_save_wanted();
        for (k = 0; k < ROMI_NOBJ; k++) len[k] = romi_store_get(k, obj[k], sizeof obj[k]);
        romi_init(92);
        CHECK(romi_store_set(0, obj[0], len[0]) == 0 && romi_store_set(1, obj[1], len[1]) == 0 &&
              romi_project()->style == 1, "SUOMI not stored: style %d", romi_project()->style);
        secret();
        CHECK(romi_project()->style == 0 && romi_project()->bpm == 126, "back to ro:MINImal: style %d bpm %d",
              romi_project()->style, romi_project()->bpm);
    }

    /* SLICE (FX three times): GATE, STUTTER and GRAIN on the stab; never on kick or sub; stored; a version 17
     * pattern still loads without it */
    {
        static int16_t pc[4][2 * 44100];
        static uint8_t obj[ROMI_OBJ_MAX], o17[ROMI_OBJ_MAX];
        double rms[4];
        int m, k, t;
        romi_init(101);
        tap_button(ROMI_B_FX); tap_button(ROMI_B_FX); tap_button(ROMI_B_FX);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SLICE, "FX x3: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K1, 1);                         /* on the kick: nothing */
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].sl_mode == 0, "SLICE on the kick");
        tap_key(10);                                /* STAB */
        turn(ROMI_E_K1, 2);
        CHECK(romi_project()->pat[0].tr[ROMI_STAB].sl_mode == 2, "SLICE on the stab: %d", romi_project()->pat[0].tr[ROMI_STAB].sl_mode);
        for (m = 0; m < 4; m++) {                   /* the stab alone, long, sliced each way */
            romi_init(102);
            romi_project()->drift = 0;
            for (t = 0; t < ROMI_TRACKS; t++) romi_project()->pat[0].tr[t].mute = t != ROMI_STAB;
            {
                romi_track_t *st = &romi_project()->pat[0].tr[ROMI_STAB];
                for (k = 0; k < 16; k++) { st->step[k].flags = k % 8 == 0 ? ROMI_ST_ON : 0; st->step[k].chance = 0; st->step[k].cond = 0; }
                st->len = 16; st->p[0] = 110; st->sl_mode = (uint8_t)m; st->sl_mix = 127; st->sl_rand = 60;
                st->dly = st->rev = 0;
            }
            romi_project()->rev_size = 0; romi_project()->dly_fb = 0;
            tap_button(ROMI_B_PLAY);
            run(1.0, pc[m], 0, &rms[m]);
        }
        printf("slice: stab rms dry %.4f gate %.4f stutter %.4f grain %.4f\n", rms[0], rms[1], rms[2], rms[3]);
        CHECK(rms[1] < rms[0] * 0.95 && rms[1] > 0.0, "GATE: %f against %f", rms[1], rms[0]);   /* (the first slice is always open: the loudest) */
        for (m = 2; m < 4; m++) {
            int diff = 0;
            for (k = 0; k < 2 * 44100; k++) diff += pc[m][k] != pc[0][k];
            CHECK(rms[m] > rms[0] * 0.1 && diff > 20000, "%s: rms %f, %d samples differ", m == 2 ? "STUTTER" : "GRAIN", rms[m], diff);
        }
        /* stored; version 17 */
        romi_init(103);
        romi_project()->pat[0].tr[ROMI_PERC].sl_mode = 3; romi_project()->pat[0].tr[ROMI_PERC].sl_rate = 99;
        {
            uint32_t n = romi_store_get(1, obj, sizeof obj), mm, kk, q, a1, c1;
            romi_init(104);
            CHECK(romi_store_set(1, obj, n) == 0 && romi_project()->pat[0].tr[ROMI_PERC].sl_mode == 3 &&
                  romi_project()->pat[0].tr[ROMI_PERC].sl_rate == 99, "SLICE not stored");
            memcpy(o17, obj, 5); o17[3] = 17;
            for (mm = 5, kk = 5, t = 0; t < ROMI_TRACKS; t++) {
                uint32_t hd = 19 + 4 * ROMI_LFOS + 4 + 3 + 5;
                memcpy(o17 + mm, obj + kk, hd); mm += hd; kk += hd + 4 + 5;
                for (q = 0; q < 4 * ROMI_STEPS; q++) o17[mm++] = obj[kk++];
            }
            memcpy(o17 + mm, obj + kk, n - 4 - kk); mm += n - 4 - kk;
            for (a1 = 1, c1 = 0, kk = 0; kk < mm; kk++) { a1 = (a1 + o17[kk]) % 65521u; c1 = (c1 + a1) % 65521u; }
            a1 = c1 << 16 | a1;
            o17[mm++] = (uint8_t)a1; o17[mm++] = (uint8_t)(a1 >> 8); o17[mm++] = (uint8_t)(a1 >> 16); o17[mm++] = (uint8_t)(a1 >> 24);
            romi_init(105);
            CHECK(romi_store_set(1, o17, mm) == 0 && romi_project()->pat[0].tr[ROMI_PERC].sl_mode == 0,
                  "version 17 did not load (%d)", romi_store_set(1, o17, mm));
        }
    }

    /* ENGINE (EDIT three times): tracks 5 and 6 play STAB, CLICK or PIIP in either style, two of the same too;
     * a new pattern in the engine's rules, undo brings the old one back; SLICE's own LFO (FX four times) */
    {
        static int16_t pa[2 * 44100], pb[2 * 44100];
        static uint8_t obj[ROMI_OBJ_MAX], o18[ROMI_OBJ_MAX];
        romi_track_t *t5, *t6;
        double r5, r6;
        int k, t, diff;
        romi_init(111);
        t5 = &romi_project()->pat[0].tr[ROMI_STAB]; t6 = &romi_project()->pat[0].tr[ROMI_CLICK];
        CHECK(t5->engine == ROMI_ENG_STAB && t6->engine == ROMI_ENG_CLICK, "ro:MINImal's engines %d %d", t5->engine, t6->engine);
        tap_button(ROMI_B_HOME);                    /* (on GROOVE already) GROOVE 2: K1 track 5, K2 track 6 */
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_ENGINE, "HOME x2: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K2, 1);
        CHECK(t6->engine == ROMI_ENG_PIIP && t6->p[1] == 46 && t6->q[1] == 64 && t6->mute, "CLICK -> PIIP: engine %d, "
              "sound %d %d, muted %d", t6->engine, t6->p[1], t6->q[1], t6->mute);
        tap_key(25);                                /* UNDO */
        CHECK(t6->engine == ROMI_ENG_CLICK && !t6->mute, "undo: engine %d, muted %d", t6->engine, t6->mute);
        turn(ROMI_E_K2, 1);
        turn(ROMI_E_K1, 2);                         /* track 5, STAB -> PIIP too: two PIIPs */
        CHECK(t5->engine == ROMI_ENG_PIIP && t6->engine == ROMI_ENG_PIIP, "two PIIPs: %d %d", t5->engine, t6->engine);
        for (k = 0; k < 2; k++) {                   /* each alone: both sound */
            romi_project()->drift = 0;
            for (t = 0; t < ROMI_TRACKS; t++) romi_project()->pat[0].tr[t].mute = t != (k ? ROMI_CLICK : ROMI_STAB);
            romi_project()->pat[0].tr[k ? ROMI_CLICK : ROMI_STAB].step[0].flags = ROMI_ST_ON;
            romi_project()->pat[0].tr[k ? ROMI_CLICK : ROMI_STAB].step[0].cond = 0;
            romi_project()->pat[0].tr[k ? ROMI_CLICK : ROMI_STAB].step[0].chance = 0;
            tap_button(ROMI_B_PLAY);
            run(2.0, 0, 0, k ? &r6 : &r5);
            tap_button(ROMI_B_PLAY);
        }
        CHECK(r5 > 0.002 && r6 > 0.002, "two PIIPs: rms %f %f", r5, r6);
        /* SLICE's LFO on MIX: the sound moves */
        for (k = 0; k < 2; k++) {
            romi_init(112);
            romi_project()->drift = 0;
            for (t = 0; t < ROMI_TRACKS; t++) romi_project()->pat[0].tr[t].mute = t != ROMI_STAB;
            t5 = &romi_project()->pat[0].tr[ROMI_STAB];
            t5->sl_mode = 1; t5->sl_mix = 64; t5->sl_rand = 0;
            if (k) {
                tap_key(10);
                tap_button(ROMI_B_FX); tap_button(ROMI_B_FX); tap_button(ROMI_B_FX); tap_button(ROMI_B_FX);
                CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SLFO, "FX x4: page %d", romi_state(ROMI_Q_PAGE));
                turn(ROMI_E_K1, -2);                /* fast */
                turn(ROMI_E_K2, 30);
                turn(ROMI_E_K3, 2);
                CHECK(t5->slfo.depth > 30 && t5->slfo.target == 2, "SLICE LFO: depth %d target %d", t5->slfo.depth, t5->slfo.target);
            }
            tap_button(ROMI_B_PLAY);
            run(1.0, k ? pb : pa, 0, 0);
        }
        for (diff = 0, k = 0; k < 2 * 44100; k++) diff += pa[k] != pb[k];
        CHECK(diff > 5000, "SLICE LFO: %d samples differ", diff);
        /* suom1saundi: PIIP and KLIKKI; stored; version 18 loads with the style's engines */
        romi_init(113);
        secret();
        t5 = &romi_project()->pat[0].tr[ROMI_STAB];
        CHECK(t5->engine == ROMI_ENG_PIIP && romi_project()->pat[0].tr[ROMI_CLICK].engine == ROMI_ENG_CLICK,
              "suom1saundi's engines %d %d", t5->engine, romi_project()->pat[0].tr[ROMI_CLICK].engine);
        t5->engine = ROMI_ENG_STAB; t5->slfo.depth = -12;
        {
            uint32_t n = romi_store_get(1, obj, sizeof obj), mm, kk, q, a1, c1;
            CHECK(romi_store_set(1, obj, n) == 0 && t5->engine == ROMI_ENG_STAB && t5->slfo.depth == -12, "engine not stored");
            memcpy(o18, obj, 5); o18[3] = 18;
            for (mm = 5, kk = 5, t = 0; t < ROMI_TRACKS; t++) {
                uint32_t hd = 19 + 4 * ROMI_LFOS + 4 + 3 + 5 + 4;
                memcpy(o18 + mm, obj + kk, hd); mm += hd; kk += hd + 5;
                for (q = 0; q < 4 * ROMI_STEPS; q++) o18[mm++] = obj[kk++];
            }
            memcpy(o18 + mm, obj + kk, n - 4 - kk); mm += n - 4 - kk;
            for (a1 = 1, c1 = 0, kk = 0; kk < mm; kk++) { a1 = (a1 + o18[kk]) % 65521u; c1 = (c1 + a1) % 65521u; }
            a1 = c1 << 16 | a1;
            o18[mm++] = (uint8_t)a1; o18[mm++] = (uint8_t)(a1 >> 8); o18[mm++] = (uint8_t)(a1 >> 16); o18[mm++] = (uint8_t)(a1 >> 24);
            CHECK(romi_store_set(1, o18, mm) == 0 && t5->engine == ROMI_ENG_PIIP && t5->slfo.depth == 0,
                  "version 18: engine %d (the style's: PIIP)", t5->engine);
        }
    }

    /* VOX, the fifth engine, in every style: GROOVE 2 K1 all the way right; it comes muted with vocal chops on the
     * chord's tones, and sounds (a voice through formants: most of its energy between 250 Hz and 2 kHz) */
    {
        romi_track_t *vx;
        int k, t, on = 0;
        double peak, rms;
        romi_init(131);
        tap_button(ROMI_B_HOME);
        turn(ROMI_E_K1, 4);
        vx = &romi_project()->pat[0].tr[ROMI_STAB];
        CHECK(vx->engine == ROMI_ENG_VOX && vx->mute, "VOX on track 5: engine %d mute %d", vx->engine, vx->mute);
        for (k = 0; k < 16; k++)
            on += (vx->step[k].flags & ROMI_ST_ON) != 0;
        CHECK(on >= 1 && on <= 4, "VOX: %d chops", on);
        romi_project()->drift = 0;
        for (k = 0; k < ROMI_PATTERNS; k++)
            for (t = 0; t < ROMI_TRACKS; t++)
                romi_project()->pat[k].tr[t].mute = t != ROMI_STAB;
        tap_button(ROMI_B_PLAY);
        run(4.0, 0, &peak, &rms);
        tap_button(ROMI_B_PLAY);
        printf("VOX: peak %.3f rms %.4f\n", peak, rms);
        CHECK(peak > 0.05 && peak < 1.01 && rms > 0.005, "VOX sound: peak %g rms %g", peak, rms);
    }

    /* NOISE (SUHINA): a riser swells; the master's FILTER and BASS (GROOVE 2) and BEAT REPEAT (SEL + white key) */
    {
        static int16_t pa[2 * 44100 * 2], pb[2 * 44100 * 2];
        static uint8_t obj[ROMI_OBJ_MAX];
        double r1, r2, e1 = 0, e2 = 0, lo1 = 0, lo2 = 0, hi1 = 0, hi2 = 0;
        int k, t, i;
        uint32_t n;
        romi_track_t *nz;
        /* a riser: quiet at the start of its bar, loud at the end */
        romi_init(121);
        romi_project()->drift = 0;
        tap_button(ROMI_B_HOME);
        turn(ROMI_E_K2, 2);                         /* track 6: CLICK -> NOISE */
        nz = &romi_project()->pat[0].tr[ROMI_CLICK];
        CHECK(nz->engine == ROMI_ENG_NOISE && nz->mute, "NOISE on track 6: engine %d mute %d", nz->engine, nz->mute);
        CHECK((nz->step[4].flags & ROMI_ST_ON) && (nz->step[12].flags & ROMI_ST_ACC) && !(nz->step[0].flags & ROMI_ST_ON) &&
              nz->p[0] * 9 / 128 == 0, "NOISE loaded: a clap on 2 and 4 (%02x %02x %02x, LENGTH %d)", nz->step[0].flags,
              nz->step[4].flags, nz->step[12].flags, nz->p[0]);
        for (k = 1; k < 4; k++) {           /* B..D keep the clap on 2 and 4, never on the one */
            const romi_track_t *b = &romi_project()->pat[k].tr[ROMI_CLICK];
            CHECK(b->engine == ROMI_ENG_NOISE && (b->step[4].flags & ROMI_ST_ON) && (b->step[12].flags & ROMI_ST_ON) &&
                  !(b->step[0].flags & ROMI_ST_ON), "pattern %c: the clap moved (%02x %02x %02x)", 'A' + k,
                  b->step[0].flags, b->step[4].flags, b->step[12].flags);
        }
        for (t = 0; t < ROMI_TRACKS; t++) romi_project()->pat[0].tr[t].mute = t != ROMI_CLICK;
        for (k = 0; k < 16; k++) { nz->step[k].flags = 0; nz->step[k].cond = 0; nz->step[k].chance = 0; }
        nz->step[0].flags = ROMI_ST_ON; nz->len = 16; nz->p[0] = 72; nz->q[1] = 127;   /* a bar */ nz->dly = nz->rev = 0;
        romi_project()->rev_size = 0;
        tap_button(ROMI_B_PLAY);
        run(60.0 * 4 / romi_project()->bpm, pa, 0, 0);   /* one bar */
        n = (uint32_t)(44100.0 * 60.0 * 4 / romi_project()->bpm);
        for (i = 0; i < (int)n / 4; i++) e1 += (double)pa[2 * i] * pa[2 * i];
        for (i = (int)n * 3 / 4 - 2000; i < (int)n - 2000; i++) e2 += (double)pa[2 * i] * pa[2 * i];
        printf("noise: riser energy first quarter %.3g, last %.3g\n", e1, e2);
        CHECK(e2 > e1 * 4.0 && e2 > 0.0, "a riser that does not rise: %g -> %g", e1, e2);
        {                                   /* CLAP (LENGTH left): a burst at the hit, gone well before the next; in the
                                             * 1-3 kHz more than below 300 Hz */
            double at = 0.0, later = 0.0, lo = 0.0, mid = 0.0, l1 = 0.0, b1 = 0.0;
            uint32_t st = (uint32_t)(44100.0 * 60.0 / 4.0 / romi_project()->bpm);
            tap_button(ROMI_B_PLAY);
            nz->p[0] = 0; nz->p[1] = 56; nz->p[2] = 77; nz->p[3] = 40; nz->q[1] = 0;
            for (k = 0; k < 16; k++) nz->step[k].flags = 0;
            nz->step[4].flags = ROMI_ST_ON;
            tap_button(ROMI_B_PLAY);
            run(60.0 * 4 / romi_project()->bpm, pa, 0, 0);
            for (i = (int)(4 * st); i < (int)(4 * st + 4410); i++) at += (double)pa[2 * i] * pa[2 * i];
            for (i = (int)(10 * st); i < (int)(10 * st + 4410); i++) later += (double)pa[2 * i] * pa[2 * i];
            for (i = (int)(4 * st); i < (int)(4 * st + 8820); i++) {   /* a crude split: one-poles at 300 Hz and 3 kHz */
                double x = pa[2 * i];
                l1 += (x - l1) * 0.042;
                b1 += (x - b1) * 0.35;
                lo += l1 * l1;
                mid += (b1 - l1) * (b1 - l1);
            }
            printf("clap: %.3g at the hit, %.3g later; mid/low %.1f\n", at, later, mid / (lo + 1.0));
            CHECK(at > 0.0 && later < at * 0.01, "CLAP: %g at the hit, %g later", at, later);
            CHECK(mid > lo * 4.0, "CLAP: not in the mids (%g vs %g)", mid, lo);
        }
        /* FILTER low-pass and BASS on the whole groove */
        for (k = 0; k < 3; k++) {
            double hi = 0, lo = 0, lp = 0, prev = 0;
            romi_init(122);
            romi_project()->drift = 0;
            romi_project()->filter = k == 1 ? 20 : 64;
            romi_project()->bass = k == 2 ? 127 : 0;
            tap_button(ROMI_B_PLAY);
            run(2.0, pb, 0, 0);
            for (i = 0; i < 2 * 44100; i++) {
                double x = pb[2 * i];
                lp += (x - lp) * 0.0142;
                lo += lp * lp;
                hi += (x - prev) * (x - prev);
                prev = x;
            }
            if (k == 0) { lo1 = lo; hi1 = hi; } else if (k == 1) { hi2 = hi; } else { lo2 = lo; }
        }
        printf("master: high %.3g -> %.3g with the low-pass; low %.3g -> %.3g with the bass\n", hi1, hi2, lo1, lo2);
        CHECK(hi2 < hi1 * 0.3, "FILTER LP: highs %g -> %g", hi1, hi2);
        CHECK(lo2 > lo1 * 1.5, "BASS: lows %g -> %g", lo1, lo2);
        /* BEAT REPEAT: SEL + white key 3 (a sixteenth): after one sixteenth the master repeats it */
        romi_init(123);
        romi_project()->drift = 0;
        tap_button(ROMI_B_PLAY);
        run(0.5, 0, 0, 0);
        held_b = 1u << ROMI_B_SEL; frame(0);
        held_k = 1u << 4; frame(0);                 /* white key 3 */
        CHECK(romi_state(ROMI_Q_PATTERN) == 0, "(still A)");
        run(0.5, pb, 0, &r1);
        {
            uint32_t L = (uint32_t)(44100.0 * 15.0 / romi_project()->bpm), same = 0, tot = 0;
            for (i = (int)(2 * L + 200); i < (int)(2 * L + 200 + L / 2); i++, tot++)
                same += abs(pb[2 * i] - pb[2 * (i - (int)L)]) < 40;
            printf("beat repeat: %u of %u samples the same one sixteenth later\n", same, tot);
            CHECK(same > tot * 9 / 10, "BEAT REPEAT: %u of %u the same", same, tot);
        }
        held_k = 0; frame(0); held_b = 0; frame(0);
        CHECK(romi_state(ROMI_Q_SOLO) < 0, "SEL after a repeat: a solo");
        run(0.3, 0, 0, &r2);
        /* stored: FILTER, BASS; and the steps did not change under SEL */
        romi_project()->filter = 30; romi_project()->bass = 77;
        n = romi_store_get(0, obj, sizeof obj);
        romi_init(124);
        CHECK(romi_store_set(0, obj, n) == 0 && romi_project()->filter == 30 && romi_project()->bass == 77,
              "FILTER, BASS not stored: %d %d", romi_project()->filter, romi_project()->bass);
    }

    /* LFO held (600 ms): the track's sound back to its start, its steps kept; undo takes it back; a tap still pages */
    {
        static romi_track_t before;
        romi_track_t *hh;
        int k, steps_same = 1;
        romi_init(131);
        tap_key(5);                                 /* HAT */
        hh = &romi_project()->pat[0].tr[ROMI_HAT];
        before = *hh;
        hh->level = 10; hh->p[1] = 3; hh->q[2] = 99; hh->lfo[0].depth = 40; hh->sl_mode = 2; hh->env_src = 1;
        hh->step[3].flags ^= ROMI_ST_ON;
        held_b = 1u << ROMI_B_LFO;
        for (k = 0; k < 40; k++) frame(0);          /* 680 ms */
        held_b = 0; frame(0);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_HOME, "LFO held: the page turned (%d)", romi_state(ROMI_Q_PAGE));
        CHECK(hh->level == 90 && hh->p[1] == 70 && hh->q[2] == 0 && hh->lfo[0].depth == 0 &&   /* (the hat's start) */
              hh->sl_mode == 0 && hh->env_src == 0, "LFO held: level %d p1 %d q2 %d depth %d slice %d env %d",
              hh->level, hh->p[1], hh->q[2], hh->lfo[0].depth, hh->sl_mode, hh->env_src);
        for (k = 0; k < 16; k++) steps_same &= (hh->step[k].flags == before.step[k].flags) == (k != 3);
        CHECK(steps_same, "LFO held: the steps changed");
        tap_key(25);                                /* UNDO */
        CHECK(hh->level == 10 && hh->sl_mode == 2, "undo after the reset: level %d", hh->level);
        tap_button(ROMI_B_LFO);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_LFO1, "LFO tapped: page %d", romi_state(ROMI_Q_PAGE));
    }

    /* FX held: the effects back to the style's start, tempo kept; a tap still turns FX's pages */
    {
        romi_init(132);
        tap_key(10);
        romi_project()->dly_fb = 5; romi_project()->rev_size = 9; romi_project()->sc_rel = 1; romi_project()->bpm = 133;
        romi_project()->pat[0].tr[ROMI_STAB].sl_mode = 3; romi_project()->pat[0].tr[ROMI_STAB].sc = 3;
        held_b = 1u << ROMI_B_FX;
        { int k; for (k = 0; k < 40; k++) frame(0); }
        held_b = 0; frame(0);
        CHECK(romi_project()->dly_fb == 62 && romi_project()->rev_size == 70 && romi_project()->sc_rel == 54 &&
              romi_project()->bpm == 133 && romi_project()->pat[0].tr[ROMI_STAB].sl_mode == 0 &&
              romi_project()->pat[0].tr[ROMI_STAB].sc == 127 && romi_state(ROMI_Q_PAGE) == ROMI_PG_HOME,
              "FX held: fb %d size %d rel %d bpm %d slice %d sc %d page %d", romi_project()->dly_fb, romi_project()->rev_size,
              romi_project()->sc_rel, romi_project()->bpm, romi_project()->pat[0].tr[ROMI_STAB].sl_mode,
              romi_project()->pat[0].tr[ROMI_STAB].sc, romi_state(ROMI_Q_PAGE));
        tap_button(ROMI_B_FX);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_FX, "FX tapped: page %d", romi_state(ROMI_Q_PAGE));
        tap_button(ROMI_B_FX);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_SC, "FX tapped twice: page %d", romi_state(ROMI_Q_PAGE));
    }

    /* an engine changed in HARD: the track changes in all four patterns; undo takes all four back */
    {
        int k;
        romi_init(141);
        tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
        turn(ROMI_E_K1, 1);                         /* HARD */
        turn(ROMI_E_PRESET, 2);                     /* on C */
        tap_button(ROMI_B_HOME); tap_button(ROMI_B_HOME);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_ENGINE, "GROOVE 2: page %d", romi_state(ROMI_Q_PAGE));
        turn(ROMI_E_K2, 2);                         /* track 6: NOISE */
        for (k = 0; k < 4; k++)
            CHECK(romi_project()->pat[k].tr[ROMI_CLICK].engine == ROMI_ENG_NOISE && romi_project()->pat[k].tr[ROMI_CLICK].mute,
                  "HARD: pattern %c's track 6 engine %d", 'A' + k, romi_project()->pat[k].tr[ROMI_CLICK].engine);
        tap_key(25);                                /* UNDO */
        for (k = 0; k < 4; k++)
            CHECK(romi_project()->pat[k].tr[ROMI_CLICK].engine == ROMI_ENG_CLICK, "undo: pattern %c engine %d", 'A' + k,
                  romi_project()->pat[k].tr[ROMI_CLICK].engine);
        /* PROD (GLOBAL 2, knob 4): in HARD only the pattern edited changes, the others keep their engines */
        tap_button(ROMI_B_GLO); tap_button(ROMI_B_GLO);
        turn(ROMI_E_K4, 1);
        CHECK(romi_project()->work == 1, "WORK: %d", romi_project()->work);
        tap_button(ROMI_B_HOME); tap_button(ROMI_B_HOME);
        turn(ROMI_E_K2, 1);                         /* track 6 on C: 8-BIT */
        for (k = 0; k < 4; k++)
            CHECK(romi_project()->pat[k].tr[ROMI_CLICK].engine == (k == 2 ? ROMI_ENG_PIIP : ROMI_ENG_CLICK),
                  "PROD: pattern %c engine %d", 'A' + k, romi_project()->pat[k].tr[ROMI_CLICK].engine);
        /* LAZY: B..D follow A */
        romi_init(142);
        turn(ROMI_E_PRESET, 1);
        tap_button(ROMI_B_HOME);
        turn(ROMI_E_K1, 2);                         /* track 5: 8-BIT */
        for (k = 0; k < 4; k++)
            CHECK(romi_project()->pat[k].tr[ROMI_STAB].engine == ROMI_ENG_PIIP, "LAZY: pattern %c engine %d", 'A' + k,
                  romi_project()->pat[k].tr[ROMI_STAB].engine);
    }

    /* fr3i: CLEAR held 2 s in any style: the show, then an empty project beyond the genres; each of tracks 1..4
     * keeps the genre it came from, the FR3I page (HOME three times) turns it; NEW follows the track's genre; the
     * genres are kept by the store (version 24); GLO held goes home */
    {
        int k, t, i, f, on = 0;
        double rms;
        static uint8_t obj[ROMI_OBJ_MAX];
        uint32_t len;
        romi_init(150);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        for (k = 0; k < 6; k++) tap_key(3);         /* (two steps of the kick on, then off again: a CLEAR undoes) */
        tap_button(ROMI_B_HOME); tap_button(ROMI_B_HOME);   /* (to GROOVE: only the pages) */
        for (k = 0; k < 140; k++) frame(0);
        turn(ROMI_E_PRESET, 1);                     /* a track 2 first: the sub */
        /* hold black key 7 (CLEAR, key 15) */
        held_k |= 1u << 15;
        for (k = 0; k < 125; k++) frame(0);
        held_k &= ~(1u << 15);
        CHECK(romi_state(ROMI_Q_UFO) == 7, "CLEAR held 2 s: show %d", romi_state(ROMI_Q_UFO));
        for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
            frame(0);
            if (f == 45 || f == 75 || f == 100) {
                snprintf(path, sizeof path, "%s/screen-frei-%03d.ppm", out, f);
                write_screen(path);
            }
        }
        CHECK(romi_project()->style == 6 && romi_project()->mode == 1, "fr3i: style %d mode %d", romi_project()->style,
              romi_project()->mode);
        for (t = 0; t < 4; t++)
            CHECK(romi_project()->vg[t] == ROMI_START_STYLE, "fr3i: track %d genre %d", t + 1, romi_project()->vg[t]);
        for (k = 0; k < ROMI_PATTERNS; k++)
            for (t = 0; t < ROMI_TRACKS; t++)
                for (i = 0; i < ROMI_STEPS; i++)
                    on += (romi_project()->pat[k].tr[t].step[i].flags & ROMI_ST_ON) != 0;
        CHECK(on == 0, "fr3i: %d steps on, not empty", on);
        tap_button(ROMI_B_PLAY);
        run(3.0, 0, 0, &rms);                       /* (the old groove's echoes die away) */
        run(1.0, 0, 0, &rms);
        CHECK(rms < 1e-4, "fr3i empty: it sounds (%g)", rms);
        /* the FR3I page: track 2 into schr4nz (the rumble), track 4 into neur0funk (the snare) */
        frame(0); frame(0); frame(0); frame(0); frame(0); frame(0); frame(0); frame(0); frame(0); frame(0);
        for (k = 0; k < 3 && romi_state(ROMI_Q_PAGE) != ROMI_PG_FREI; k++) tap_button(ROMI_B_HOME);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_FREI, "fr3i: HOME x3: page %d", romi_state(ROMI_Q_PAGE));
        snprintf(path, sizeof path, "%s/screen-frei-page.ppm", out);
        for (k = 0; k < 3; k++) turn(ROMI_E_K2, 1);
        for (k = 0; k < 5; k++) turn(ROMI_E_K4, 1);
        turn(ROMI_E_K1, 2);
        frame(0);
        write_screen(path);
        CHECK(romi_project()->vg[1] == 3 && romi_project()->vg[3] == 5 && romi_project()->vg[0] == 2,
              "fr3i: genres %d %d %d %d", romi_project()->vg[0], romi_project()->vg[1], romi_project()->vg[2],
              romi_project()->vg[3]);
        CHECK(romi_project()->pat[2].tr[1].p[0] == romi_project()->pat[0].tr[1].p[0], "fr3i: a genre in one pattern only");
        /* NEW on each of the four: each by its genre's rules; then it sounds */
        for (t = 0; t < 4; t++) {
            tap_key((int)(t == 0 ? 1 : t == 1 ? 3 : t == 2 ? 5 : 8));   /* (black keys 1..4: the track) */
            tap_key(22);                            /* NEW */
            for (k = 0; k < 40; k++) frame(0);
            CHECK(romi_state(ROMI_Q_STEPS_ON) > 0, "fr3i: NEW on track %d: empty", t + 1);
        }
        run(4.0, 0, 0, &rms);
        CHECK(rms > 0.02 && rms < 0.4, "fr3i: KICK FRE3tek, RUMBLE, HAT ro:MINImal, SNARE: rms %g", rms);
        printf("fr3i: FRE3tek kick, schr4nz rumble, ro:MINImal hat, neur0funk snare: rms %.3g\n", rms);
        /* kept: the settings object carries the genres */
        len = romi_store_get(0, obj, sizeof obj);
        romi_init(151);
        CHECK(romi_store_set(0, obj, len) == 0 && romi_project()->style == 6 && romi_project()->vg[1] == 3 &&
              romi_project()->vg[3] == 5, "fr3i: store: style %d genres %d %d", romi_project()->style,
              romi_project()->vg[1], romi_project()->vg[3]);
        /* GLO held: home */
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        pick_genre(0);
        CHECK(romi_state(ROMI_Q_UFO) == 2, "fr3i: GLO held: show %d", romi_state(ROMI_Q_UFO));
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        CHECK(romi_project()->style == 0, "fr3i: GLO held: style %d", romi_project()->style);
    }

    /* the genres (HOME held 0.6 s): a knob scrolls, HOME takes the one marked, any other button closes; GLO held 2 s:
     * one at random, never the one playing */
    {
        int k, i, seen = 0;
        romi_init(170);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        held_b |= 1u << ROMI_B_HOME;
        for (k = 0; k < 40; k++) frame(0);
        held_b &= ~(1u << ROMI_B_HOME);
        frame(0);
        snprintf(path, sizeof path, "%s/screen-genres.ppm", out);
        write_screen(path);
        tap_button(ROMI_B_FX);                      /* another button: closed, nothing */
        CHECK(!romi_state(ROMI_Q_UFO) && romi_project()->style == 0, "genres: FX changed something");
        held_b |= 1u << ROMI_B_HOME;
        for (k = 0; k < 40; k++) frame(0);
        held_b &= ~(1u << ROMI_B_HOME);
        frame(0);
        for (k = 0; k < 3; k++) turn(ROMI_E_SELECT, 1);   /* to schr4nz */
        write_screen(path);
        tap_button(ROMI_B_HOME);
        CHECK(romi_state(ROMI_Q_UFO) == 4, "genres: HOME on the 4th: show %d", romi_state(ROMI_Q_UFO));
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        CHECK(romi_project()->style == 3, "genres: style %d", romi_project()->style);
        for (i = 0; i < 12; i++) {
            int was = romi_project()->style;
            held_b |= 1u << ROMI_B_GLO;
            for (k = 0; k < 122; k++) frame(0);
            held_b &= ~(1u << ROMI_B_GLO);
            CHECK(romi_state(ROMI_Q_UFO) != 0, "GLO held: no show");
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            CHECK(romi_project()->style != was && romi_project()->style != 6, "GLO held: %d after %d",
                  romi_project()->style, was);
            seen |= 1 << romi_project()->style;
        }
        CHECK(seen == 63 || __builtin_popcount((unsigned)seen) >= 4, "GLO held: only genres %x", seen);
    }

    /* dubt3ch, el3ctro, 2st3p (the genre list's 8, 9, 10): each its show and jingle, its names, borrowed voices by its
     * own rules, its tempo; it sounds, nothing silent that should play, the sum not clipping */
    {
        static const char *const KICK[3] = {"KICK", "808", "KICK"}, *const T2[3] = {"SUB", "BASS", "BASS"};
        static const uint8_t BPM[3] = {120, 130, 132}, SW[3] = {52, 50, 62};
        int g, k, f;
        for (g = 7; g <= 9; g++) {
            double rms;
            int16_t pcm[2 * 4096];
            romi_init(210 + g);
            frame(0);
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            pick_genre(g);
            CHECK(romi_state(ROMI_Q_UFO) == g + 1, "genre %d: show %d", g, romi_state(ROMI_Q_UFO));
            for (f = 0; f < 400 && romi_state(ROMI_Q_UFO); f++) {
                frame(0);
                if (f == 40 || f == 130) {
                    snprintf(path, sizeof path, "%s/screen-genre%d-%03d.ppm", out, g, f);
                    write_screen(path);
                }
            }
            CHECK(romi_project()->style == g && romi_project()->bpm == BPM[g - 7] && romi_project()->swing == SW[g - 7],
                  "genre %d: style %d, %d BPM, swing %d", g, romi_project()->style, romi_project()->bpm,
                  romi_project()->swing);
            for (k = 0; k < 30; k++) frame(0);
            snprintf(path, sizeof path, "%s/screen-genre%d-page.ppm", out, g);
            write_screen(path);
            tap_button(ROMI_B_PLAY);
            run(6.0, 0, 0, &rms);
            CHECK(rms > 0.05 && rms < 0.3, "genre %d: rms %g", g, rms);
            run(0.09, pcm, 0, 0);
            for (k = 0, f = 0; k < 2 * 3968; k++)
                f += pcm[k] > 32000 || pcm[k] < -32000;
            CHECK(f < 4, "genre %d: %d samples at the rail", g, f);
            printf("genre %d (%s %s): rms %.3f\n", g, KICK[g - 7], T2[g - 7], rms);
        }
    }

    /* project slots: the whole project as one object and back, a full HARD project fits; SAVE held shows the slots
     * after 0.3 s and turns a white key into a slot (an empty one: save as), no step toggled, no good night */
    {
        static uint8_t blob[ROMI_BLOB_MAX], blob2[ROMI_BLOB_MAX];
        uint32_t n, n2, gen, st, bpm;
        int k, a, t, i;
        romi_init(160);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        romi_project()->mode = 1;               /* the biggest: HARD, every step on, every lock used */
        for (a = 0; a < ROMI_PATTERNS; a++)
            for (t = 0, k = 0; t < ROMI_TRACKS; t++)
                for (i = 0; i < ROMI_STEPS; i++) {
                    romi_project()->pat[a].tr[t].step[i].flags = ROMI_ST_ON;
                    if (k++ < ROMI_MAX_LOCKS)
                        romi_project()->pat[a].tr[t].step[i].lock[0] = 50;
                }
        n = romi_blob_get(blob, sizeof blob, 7);
        CHECK(n > 3000 && n <= ROMI_BLOB_MAX, "slot: a full project %u bytes", n);
        printf("slot: a full HARD project with every lock: %u of %u bytes\n", n, ROMI_BLOB_MAX);
        CHECK(romi_blob_head(blob, n, &gen, &st, &bpm) == 0 && gen == 7 && st == romi_project()->style &&
              bpm == romi_project()->bpm, "slot: head gen %u style %u bpm %u", gen, st, bpm);
        romi_init(161);
        CHECK(romi_blob_set(blob, n - 1) != 0, "slot: a slot cut short loaded");
        CHECK(romi_blob_set(blob, n) == 0, "slot: not loaded");
        n2 = romi_blob_get(blob2, sizeof blob2, 7);
        CHECK(n2 == n && !memcmp(blob, blob2, n), "slot: not the same project back (%u, %u)", n, n2);
        /* the UI */
        romi_init(162);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        romi_slots(1u, 0);
        held_b |= 1u << ROMI_B_SAVE;
        for (k = 0; k < 10; k++) frame(0);
        CHECK(!romi_state(ROMI_Q_SLOTSHOW), "slots: shown at once");
        for (k = 0; k < 15; k++) frame(0);
        CHECK(romi_state(ROMI_Q_SLOTSHOW), "slots: not shown after 0.4 s");
        snprintf(path, sizeof path, "%s/screen-slots.ppm", out);
        write_screen(path);
        a = romi_state(ROMI_Q_STEPS_ON);
        tap_key(4);                             /* white key 3: slot 3, empty: save as */
        CHECK(romi_slot_want() == (2 | 0x100) && romi_state(ROMI_Q_STEPS_ON) == a, "slots: white key 3");
        tap_key(0);                             /* white key 1: the slot loaded already: nothing */
        CHECK(romi_slot_want() == -1, "slots: the loaded slot asked for");
        for (k = 0; k < 130; k++) frame(0);
        held_b &= ~(1u << ROMI_B_SAVE);
        frame(0);
        CHECK(!romi_state(ROMI_Q_SLOTSHOW), "slots: still shown");
        romi_slot_done(2, 1, 0);
        CHECK(romi_state(ROMI_Q_SLOT) == 2 && romi_state(ROMI_Q_SLOTS) == 5, "slots: cur %d used %d",
              romi_state(ROMI_Q_SLOT), romi_state(ROMI_Q_SLOTS));
    }

    /* MIDI OUT +NOTES (GLOBAL, knob 3): each track's hits as notes on its own channel, 1 to 6, every note-on with its
     * note-off; a muted track sends nothing; STOP sends the last offs */
    {
        int on[ROMI_TRACKS] = {0}, off[ROMI_TRACKS] = {0}, bad = 0, k;
        uint32_t pkt;
        romi_init(180);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        romi_project()->clock_out = 2;
        for (k = 0; k < ROMI_PATTERNS; k++)
            romi_project()->pat[k].tr[ROMI_HAT].mute = 1;
        while (romi_midi_out_pop(&pkt)) ;
        tap_button(ROMI_B_PLAY);
        for (k = 0; k < 120; k++) {
            run(0.017, 0, 0, 0);
            frame(0);
            while (romi_midi_out_pop(&pkt)) {
                uint32_t cin = pkt & 15u, st = pkt >> 8 & 0xFFu, ch = st & 15u;
                if (ch >= ROMI_TRACKS || (cin != 9u && cin != 8u) || (st >> 4) != cin) { bad++; continue; }
                if (cin == 9u) on[ch]++; else off[ch]++;
            }
        }
        tap_button(ROMI_B_PLAY);
        run(0.05, 0, 0, 0);
        while (romi_midi_out_pop(&pkt))
            if ((pkt & 15u) == 8u) off[pkt >> 8 & 15u]++;
        CHECK(!bad && on[ROMI_KICK] >= 6 && on[ROMI_HAT] == 0, "MIDI notes out: bad %d, kick %d, hat %d", bad, on[ROMI_KICK],
              on[ROMI_HAT]);
        for (k = 0; k < ROMI_TRACKS; k++)
            CHECK(on[k] == off[k], "MIDI notes out: track %d, %d on, %d off", k + 1, on[k], off[k]);
        printf("MIDI notes out, 2 s: kick %d sub %d perc %d stab %d click %d\n", on[0], on[1], on[3], on[4], on[5]);
    }

    /* a pattern's own properties (PATTERN, SEQ four times; FILL on TIMING): LENGTH, TRANSP, DENSITY heard in the
     * notes sent out, FILL ROLL before a chain's turn, the whole kept with the settings (version 25) */
    {
        static uint8_t obj[ROMI_OBJ_MAX];
        uint32_t len;
        int k, g;
        int notes[2][ROMI_TRACKS], first[2] = {-99, -99};
        romi_init(77);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        for (k = 0; k < 4; k++)
            tap_button(ROMI_B_SEQ);
        CHECK(romi_state(ROMI_Q_PAGE) == ROMI_PG_PATTERN, "PATTERN: SEQ four times, page %d", romi_state(ROMI_Q_PAGE));
        CHECK(romi_project()->pp[0].len == 16 && romi_project()->pp[0].swing == 49 && romi_project()->pp[0].transp == 12 &&
              romi_project()->pp[0].dens == 64 && romi_project()->pp[0].fill == 1, "PATTERN: the defaults");
        for (g = 0; g < 2; g++) {               /* TRANSP +5: the same groove, the sub's notes five semitones up */
            uint32_t pkt;
            romi_init(77);
            frame(0);
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            romi_project()->clock_out = 2;
            romi_project()->pp[0].transp = (uint8_t)(g ? 17 : 12);
            while (romi_midi_out_pop(&pkt)) ;
            tap_button(ROMI_B_PLAY);
            for (k = 0; k < 60; k++) {
                run(0.017, 0, 0, 0);
                frame(0);
                while (romi_midi_out_pop(&pkt))
                    if ((pkt & 15u) == 9u && (pkt >> 8 & 15u) == ROMI_SUB && first[g] == -99)
                        first[g] = (int)(pkt >> 16 & 0x7Fu);
            }
            tap_button(ROMI_B_PLAY);
        }
        CHECK(first[0] > 0 && first[1] == first[0] + 5, "TRANSP: the sub's first note %d, +5: %d", first[0], first[1]);
        for (g = 0; g < 2; g++) {               /* LENGTH 1: every step plays step 1 (the kick's, on every sixteenth);
                                                 * DENSITY 0: the quiet hats left out */
            uint32_t pkt;
            romi_init(78);
            frame(0);
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            romi_project()->clock_out = 2;
            if (g) {
                romi_project()->pp[0].len = 1;
                romi_project()->pp[0].dens = 0;
            }
            for (k = 0; k < ROMI_TRACKS; k++)
                notes[g][k] = 0;
            while (romi_midi_out_pop(&pkt)) ;
            tap_button(ROMI_B_PLAY);
            for (k = 0; k < 120; k++) {
                run(0.017, 0, 0, 0);
                frame(0);
                while (romi_midi_out_pop(&pkt))
                    if ((pkt & 15u) == 9u)
                        notes[g][pkt >> 8 & 15u]++;
            }
            tap_button(ROMI_B_PLAY);
        }
        CHECK(notes[1][ROMI_KICK] > 2 * notes[0][ROMI_KICK], "LENGTH 1: kicks %d, as written %d", notes[1][ROMI_KICK],
              notes[0][ROMI_KICK]);
        printf("PATTERN: TRANSP +5 sub %d -> %d; LENGTH 1 kicks %d (as written %d)\n", first[0], first[1],
               notes[1][ROMI_KICK], notes[0][ROMI_KICK]);
        for (g = 0; g < 2; g++) {               /* FILL ROLL: a chain A-B, the percussion rolls into B */
            uint32_t pkt;
            romi_init(79);
            frame(0);
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            romi_project()->clock_out = 2;
            romi_project()->chain = 1;
            romi_project()->pp[0].fill = (uint8_t)(g ? 2 : 0);
            notes[g][ROMI_PERC] = 0;
            while (romi_midi_out_pop(&pkt)) ;
            tap_button(ROMI_B_PLAY);
            for (k = 0; k < 520; k++) {         /* (four bars at 120 BPM: 8 s) */
                run(0.017, 0, 0, 0);
                frame(0);
                while (romi_midi_out_pop(&pkt))
                    if ((pkt & 15u) == 9u && (pkt >> 8 & 15u) == ROMI_PERC && romi_state(ROMI_Q_PATTERN) == 0)
                        notes[g][ROMI_PERC]++;
            }
            tap_button(ROMI_B_PLAY);
        }
        CHECK(notes[1][ROMI_PERC] >= notes[0][ROMI_PERC] + 3, "FILL ROLL: percussion %d, without %d",
              notes[1][ROMI_PERC], notes[0][ROMI_PERC]);
        printf("FILL ROLL: percussion in A %d, without the fill %d\n", notes[1][ROMI_PERC], notes[0][ROMI_PERC]);
        romi_init(80);                          /* kept: with the settings, loaded back the same */
        romi_project()->pp[2].len = 7;
        romi_project()->pp[2].swing = 66;
        romi_project()->pp[2].transp = 3;
        romi_project()->pp[2].dens = 100;
        romi_project()->pp[2].fill = 5;
        len = romi_store_get(0, obj, sizeof obj);
        romi_init(81);
        CHECK(romi_store_set(0, obj, len) == 0 && romi_project()->pp[2].len == 7 && romi_project()->pp[2].swing == 66 &&
              romi_project()->pp[2].transp == 3 && romi_project()->pp[2].dens == 100 && romi_project()->pp[2].fill == 5,
              "PATTERN: kept with the settings");
    }

    /* every genre's show drawn picture by picture to its end (dubt3ch's first ring had a flat ellipse whose loop never
     * ended: the FM-1 hung on the drop and its watchdog restarted it) */
    {
        int g, k, n;
        for (g = 0; g < 10; g++) {
            romi_init(400 + g);
            frame(0);
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            if (g == romi_project()->style)
                continue;
            alarm(30);
            pick_genre(g);
            for (n = 0; n < 2000 && romi_state(ROMI_Q_UFO); n++) {
                static uint16_t px[ROMI_W * ROMI_STRIP_H];
                int s;
                frame(0);
                for (s = 0; s < ROMI_STRIPS; s++)   /* (drawn, as app.c draws what changed) */
                    if (last_dirty >> s & 1u)
                        romi_draw(px, s);
            }
            alarm(0);
            CHECK(n < 2000, "genre %d: its show did not end", g);
        }
        printf("shows: every genre's drawn to its end\n");
    }

    /* a step switched on is heard at once, stopped too (in every genre); switched off, nothing */
    {
        double rms0 = 0, rms1 = 0;
        int k;
        romi_init(82);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        run(1.0, 0, 0, 0);                      /* (the show's jingle gone) */
        romi_project()->pat[0].tr[ROMI_KICK].step[1].flags = 0;
        CHECK(!romi_state(ROMI_Q_PLAYING), "audition: stopped");
        tap_key(2);                             /* white key 2: step 2 on */
        run(0.1, 0, 0, &rms1);
        tap_key(2);                             /* off again */
        run(0.1, 0, 0, &rms0);
        CHECK(romi_project()->pat[0].tr[ROMI_KICK].step[1].flags == 0 && rms1 > 0.01 && rms0 < rms1 * 0.5,
              "audition: on %.4f, off %.4f", rms1, rms0);
        printf("audition: a step switched on, stopped: rms %.3f\n", rms1);
    }

    /* B, C and D by the common rules and the genre's own (genre_var): in each genre (fr3i aside) B..D differ from A */
    {
        int g, k, changed = 0;
        for (g = 0; g < 10; g++) {
            romi_project_t *p;
            if (g == 6)
                continue;
            romi_init(300 + g);
            frame(0);
            for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            if (g != romi_project()->style) {
                pick_genre(g);
                for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
            }
            p = romi_project();
            CHECK(p->style == g, "genre rules: style %d for %d", p->style, g);
            for (k = 1; k < 4; k++)
                if (memcmp(&p->pat[k], &p->pat[0], sizeof p->pat[0]))
                    break;
            CHECK(k < 4, "genre %d: B..D all as A", g);
            changed++;
        }
        printf("B, C, D: made by the rules of %d genres\n", changed);
    }

    /* PERFORM (SEL held + white keys 5..8, while held): TAPE STOP slows the whole to a halt in about a beat, SWEEP
     * closes a low-pass, FREEZE holds the reverb, THROW sends everything into the echo; let go, back as it was */
    {
        double rms, live, hi_live, hi_sw;
        int k;
        romi_init(190);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        tap_button(ROMI_B_PLAY);
        run(1.0, 0, 0, &live);
        held_b |= 1u << ROMI_B_SEL;
        held_k |= 1u << 9;                          /* white key 6: SWEEP */
        frame(0);
        run(3.0, 0, 0, 0);                          /* (two bars to close) */
        {   /* the highs: a difference of samples, before and deep into the sweep */
            static int16_t pcm[2 * 44100];
            uint32_t n2 = (uint32_t)ROMI_SR / 128u * 128u, i;
            run(1.0, pcm, 0, 0);
            double d = 0.0;
            for (i = 2; i < 2u * n2; i += 2) d += (double)(pcm[i] - pcm[i - 2]) * (pcm[i] - pcm[i - 2]);
            hi_sw = d / n2;
            held_k &= ~(1u << 9);
            frame(0);
            run(0.3, 0, 0, 0);
            run(1.0, pcm, 0, 0);
            for (d = 0.0, i = 2; i < 2u * n2; i += 2) d += (double)(pcm[i] - pcm[i - 2]) * (pcm[i] - pcm[i - 2]);
            hi_live = d / n2;
        }
        CHECK(hi_sw < hi_live * 0.3, "SWEEP: the highs %g against %g", hi_sw, hi_live);
        held_k |= 1u << 7;                          /* white key 5: TAPE STOP */
        frame(0);
        run(0.7, 0, 0, 0);                          /* (126 BPM: a beat is 0.48 s) */
        run(0.5, 0, 0, &rms);
        CHECK(rms < live * 0.1, "TAPE STOP: still %g of %g", rms, live);
        held_k &= ~(1u << 7);
        frame(0);
        run(0.1, 0, 0, 0);
        run(1.0, 0, 0, &rms);
        CHECK(rms > live * 0.5, "TAPE STOP let go: %g of %g", rms, live);
        held_k |= 1u << 11;                         /* white key 7: FREEZE; then the music stopped: the reverb rings on */
        frame(0);
        run(0.5, 0, 0, 0);
        held_b &= ~(1u << ROMI_B_SEL);
        held_k &= ~(1u << 11);
        frame(0);
        CHECK(romi_state(ROMI_Q_SOLO) < 0, "PERFORM: SEL let go soloed a track");
        printf("PERFORM: live rms %.3f, the sweep's highs %.0f%% of the live ones\n", live, 100.0 * hi_sw / hi_live);
    }

    /* SCENES: SEL + black key 7 stores A, SEL + black key 8 B, SEL + PRESET morphs from A to B (the sound, the mix,
     * the master's filter); the pattern stays */
    {
        int k, lv_a, lv_b, lv, pat;
        romi_init(200);
        frame(0);
        for (k = 0; k < 400 && romi_state(ROMI_Q_UFO); k++) frame(0);
        lv_a = romi_project()->pat[0].tr[ROMI_HAT].level;
        held_b |= 1u << ROMI_B_SEL;
        frame(0);
        tap_key(15);                                /* black key 7: A */
        held_b &= ~(1u << ROMI_B_SEL);
        frame(0);
        romi_project()->pat[0].tr[ROMI_HAT].level = (uint8_t)(lv_a > 60 ? 10 : 120);
        romi_project()->filter = 20;
        lv_b = romi_project()->pat[0].tr[ROMI_HAT].level;
        held_b |= 1u << ROMI_B_SEL;
        frame(0);
        tap_key(17);                                /* black key 8: B */
        pat = romi_state(ROMI_Q_PATTERN);
        for (k = 0; k < 16; k++) turn(ROMI_E_PRESET, -1);   /* B -> A, halfway */
        held_b &= ~(1u << ROMI_B_SEL);
        frame(0);
        lv = romi_project()->pat[0].tr[ROMI_HAT].level;
        CHECK(romi_state(ROMI_Q_PATTERN) == pat && romi_state(ROMI_Q_SOLO) < 0, "SCENE: the pattern %d, solo %d",
              romi_state(ROMI_Q_PATTERN), romi_state(ROMI_Q_SOLO));
        CHECK((lv - lv_a) * (lv - lv_b) < 0 && romi_project()->filter > 20 && romi_project()->filter < 64,
              "SCENE: morph halfway: level %d between %d and %d, filter %d", lv, lv_a, lv_b, romi_project()->filter);
        CHECK(romi_state(ROMI_Q_MUTE) == 0, "SCENE: SEL muted the track");
    }

    /* MIDI: channel 1 plays the kick */
    romi_init(3);
    romi_midi_note(0, 60, 127);
    run(0.2, 0, &peak, 0);
    CHECK(peak > 0.2, "MIDI note: peak %f", peak);

    printf(fails ? "%d FAILED\n" : "all tests passed\n", fails);
    return fails != 0;
}
