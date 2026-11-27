/* SPDX-License-Identifier: MIT
 * ro:MINImal -- a rominimal / microhouse groove engine for the M-VAVE FM-1.
 *
 * The core is portable C99 with no libc and no platform calls: the same file runs on the FM-1 (app/app.c, on
 * fm1-base), in the browser test page (sim/, WebAssembly) and in the host tests (tests/).
 *
 * Threads: romi_render and romi_midi_note run in the audio context; everything else in the main loop.
 */
#ifndef ROMI_CORE_H
#define ROMI_CORE_H
#include <stdint.h>

#define ROMI_SR 44100
#define ROMI_TRACKS 6
#define ROMI_STEPS 16
#define ROMI_PATTERNS 4
#define ROMI_W 240
#define ROMI_H 240
#define ROMI_STRIP_H 48                 /* the screen is redrawn in 5 strips of 48 rows */
#define ROMI_STRIPS (ROMI_H / ROMI_STRIP_H)
#define ROMI_NKEYS 27                   /* F3 .. G5 */

enum { ROMI_KICK, ROMI_SUB, ROMI_HAT, ROMI_PERC, ROMI_STAB, ROMI_CLICK };

/* panel controls, in fm1-base's order (plat.h); app.c asserts they match */
enum { ROMI_B_FX, ROMI_B_SEL, ROMI_B_ENV, ROMI_B_LFO, ROMI_B_EDIT, ROMI_B_GLO, ROMI_B_HOME, ROMI_B_SAVE,
       ROMI_B_ARP, ROMI_B_SEQ, ROMI_B_PLAY, ROMI_B_REC, ROMI_B_OCTDN, ROMI_B_OCTUP, ROMI_NB };
enum { ROMI_E_SELECT, ROMI_E_ALGO, ROMI_E_PRESET, ROMI_E_K1, ROMI_E_K2, ROMI_E_K3, ROMI_E_K4, ROMI_NE };

enum { ROMI_PG_HOME, ROMI_PG_SOUND, ROMI_PG_MIX, ROMI_PG_FX, ROMI_PG_GLOBAL, ROMI_PG_EUCLID, ROMI_PG_SC, ROMI_PG_LINK,
       ROMI_PG_TIMING, ROMI_PG_LFO1, ROMI_PG_LFO2, ROMI_PG_SOUND2, ROMI_PG_GLOBAL2, ROMI_PG_MOD, ROMI_PG_SLICE, ROMI_PG_ENGINE, ROMI_PG_SLFO, ROMI_PG_FILTER, ROMI_PG_FREI,
       ROMI_PG_PATTERN, ROMI_NPAGES };

/* step flags */
#define ROMI_ST_ON 0x80u
#define ROMI_ST_ACC 0x40u
#define ROMI_CHANCE(st) ((st)->chance ? (st)->chance : 100u)   /* a step's chance in %, 1..100 (0 stored: sure) */
#define ROMI_ST_RATCH(f) (((f) & 3u) + 1u)  /* 1..4 hits within the step */

typedef struct {
    uint8_t flags;
    int8_t note;                        /* semitones from the track's base note, -32..31 */
    int8_t shift;                       /* microtiming, -7..7: sixteenths of a step early or late */
    uint8_t lock[8];                    /* a sound parameter for this step alone: 0 none, else value + 1
                                         * (0..3 the SOUND page's, 4..7 the SOUND 2 page's) */
    uint8_t chance;                     /* 1..100 %: how likely it plays, stepless; 0 = 100 % (a plain step) */
    uint8_t cond;                       /* the trig condition: 0 none, else ROMI_COND_* (held step + ALGORITHM) */
} romi_step_t;
/* the engines tracks 5 and 6 can play, in either style */
enum { ROMI_ENG_STAB, ROMI_ENG_CLICK, ROMI_ENG_PIIP, ROMI_ENG_NOISE, ROMI_ENG_VOX, ROMI_NENG };
/* trig conditions: 1..17 A:B (plays in bar A of every B: 1:2 2:2, 1:3..3:3, 1:4..4:4, 1:8..8:8), then: */
enum { ROMI_COND_FILL = 18, ROMI_COND_NFILL, ROMI_COND_PRE, ROMI_COND_NPRE, ROMI_COND_FIRST, ROMI_COND_NFIRST,
       ROMI_NCOND };

/* an LFO: a slow wave in time with the groove, added to one of the track's values */
typedef struct {
    uint8_t rate;                       /* 0..8: 1/16, 1/8, 1/4, 1/2, 1, 2, 4, 8, 16 bars a cycle */
    int8_t depth;                       /* -64..63: how far it moves the value (0..127), either way */
    uint8_t target;                     /* 0..3 the sound's parameters, 4 level, 5 pan, 6 delay send, 7 reverb send,
                                         * 8..11 the SOUND 2 parameters */
    uint8_t shape;                      /* 0 sine, 1 triangle, 2 saw down, 3 square, 4 random (a new value a cycle) */
} romi_lfo_t;
#define ROMI_LFOS 2

typedef struct {
    romi_step_t step[ROMI_STEPS];
    uint8_t len;                        /* 1..16: each track loops on its own length (polymetre) */
    uint8_t mute;
    uint8_t p[4];                       /* the sound's four parameters, 0..127 */
    uint8_t q[4];                       /* SOUND 2: pitch (0..48, 24 = none), then per track: kick click, sub FM
                                         * time, perc bend time, else attack; drive (kick: pitch time); crush */
    uint8_t level, pan, dly, rev;       /* 0..127 */
    uint8_t eu_hits, eu_rot;            /* the EUCLID page: hits spread over the loop, rotated */
    uint8_t eu_prob;                    /* 1..100 %: the chance of all of them, stepless */
    uint8_t eu_acc;                     /* 0: none; n: every n-th hit accented; 5 RANDOM: about one hit in three */
    uint8_t sc;                         /* 0..127: how much the sidechain ducks this track */
    uint8_t dep_src;                    /* the LINK page: 0 none, else track + 1 whose hits gate this track's steps */
    int8_t tshift;                      /* microtiming of the whole track, -8..8, added to each step's shift */
    uint8_t dep_mode;                   /* 0 WITH: only on its hits; 1 GAPS: only where it is silent; 2 AFTER: a step later */
    uint8_t follow;                     /* 0 none, else track + 1 whose notes transpose this track's (its harmony) */
    uint16_t slide;                     /* sub and stab: bit i, step i slides from the note before (no new attack) */
    uint8_t glide;                      /* stab: 0..127, how long its chords glide when they overlap (the sub's is p3) */
    uint8_t acc_src;                    /* 0 none, else track + 1: its accents accent this track's hits too (LINK) */
    uint8_t lfo_rst;                    /* 0 free, else track + 1: its hits restart this track's LFOs (MOD) */
    uint8_t env_src;                    /* 0 none, else track + 1: its loudness moves env_tgt by env_depth (MOD) */
    int8_t env_depth;                   /* -64..63 */
    uint8_t env_tgt;                    /* 0..11, as an LFO's target */
    uint8_t sl_mode;                    /* SLICE (hat, perc, stab, click): 0 off, 1 GATE, 2 STUTTER, 3 GRAIN */
    uint8_t sl_rate, sl_rand, sl_mix;   /* 0..127: the slices' size, how much is left to chance, dry to sliced */
    uint8_t engine;                     /* tracks 5 and 6: ROMI_ENG_STAB, _CLICK, _PIIP, _NOISE or _VOX (GROOVE 2) */
    romi_lfo_t slfo;                    /* SLICE's own LFO (FX four times): target 0 RATE, 1 RANDOM, 2 MIX */
    uint8_t fcut, fres, fmode;          /* FILTER (EDIT three times): cutoff 0..127 (30 Hz..19 kHz), resonance, 0 LP 1 BP 2 HP */
    int8_t fenv;                        /* -64..63: the track's own envelope moves the cutoff (opens it, or closes) */
    romi_lfo_t lfo[ROMI_LFOS];
} romi_track_t;

typedef struct {
    romi_track_t tr[ROMI_TRACKS];
} romi_pattern_t;

/* a pattern's own properties (the PATTERN page, SEQ four times; FILL on TIMING), kept with the settings: in LAZY
 * too, where B..D are made from A, each has its own */
typedef struct {
    uint8_t len;                        /* 1..16: the pattern's loop, all tracks start again after it (16: as before) */
    uint8_t swing;                      /* 49 GLOBAL (the project's), else 50..75 % */
    uint8_t transp;                     /* 0..24, 12 none: semitones the tones play away (not kick, not hat) */
    uint8_t dens;                       /* 0..127, 64 as written: below, quiet hits left out; above, ghosts added */
    uint8_t fill;                       /* the bar before the pattern is left: 0 OFF, 1 GENRE (its own), 2 ROLL,
                                         * 3 PAUSE, 4 SWEEP, 5 ECHO */
} romi_pprop_t;
#define ROMI_FILLS 6

typedef struct {
    uint8_t bpm;                        /* 90..150 */
    uint8_t swing;                      /* 50..75 % */
    uint8_t drift;                      /* 0..127: slow random movement of timbre, level and timing */
    uint8_t duck;                       /* 0..127: the sidechain's depth */
    uint8_t root;                       /* MIDI note of the sub's root, 24..47 */
    uint8_t scale;                      /* 0..3 */
    uint8_t dly_time;                   /* 0: 1/16, 1: 1/8, 2: 3/16 */
    uint8_t dly_fb, rev_size, rev_damp; /* 0..127 */
    uint8_t clock_out;                  /* MIDI clock and start / stop out */
    uint8_t cur_pat;
    uint8_t chain;                      /* 0: off; 1..3: patterns A-B, A-C, A-D in turn, four bars each;
                                         * 4: EVOLVE, A-D and new variations of B-D after each round */
    uint16_t var_seed[3];               /* the variations B, C, D of A: each one's dice */
    uint8_t order;                      /* 0 LOOP (CHAIN decides), 1 A-D and round again, 2 RANDOM; four bars each */
    uint8_t mode;                       /* 0 LAZY: B..D are made from A; 1 HARD: four patterns of their own */
    uint8_t style;                      /* 0 ro:MINImal, 1 suom1saundi, 2 FRE3tek, 3 schr4nz, 4 psydub, 5 neur0funk,
                                         * 6 fr3i, 7 dubt3ch, 8 el3ctro, 9 2st3p (ROMI_SUOMI) */
    uint8_t vg[4];                      /* fr3i: the genre (0..5) whose voice, names and rules tracks 1..4 have */
    uint8_t filter;                     /* the master filter (GROOVE 2): 64 off, below a low-pass, above a high-pass */
    uint8_t bass;                       /* the master's low shelf (GROOVE 2): 0 none .. 127 about +9 dB at 80 Hz */
    uint8_t air;                        /* GLOBAL 2: the master's high shelf (presence and air), 0 off .. 127 +6 dB
                                         * over about 2.5 kHz */
    uint8_t work;                       /* GLOBAL 2: 0 LIVE (an engine changes the track in all patterns),
                                         * 1 PROD (in HARD, only in the pattern edited: a track's engine per pattern) */
    uint8_t sc_src;                     /* the track whose hits duck the others (muted, it still does) */
    uint8_t sc_rel;                     /* 0..127: how fast the ducking lets go */
    romi_pprop_t pp[ROMI_PATTERNS];     /* each pattern's own properties (25 on) */
    romi_pattern_t pat[ROMI_PATTERNS];
} romi_project_t;

/* What is kept is not this struct but packed objects (romi.c, "store"): the settings, and each pattern on its own,
 * steps in two bytes and the locks as a list. Hence these limits, which every edit keeps to: */
#define ROMI_MAX_LOCKS 32               /* per pattern */
#define ROMI_SHIFT_MAX 7                /* a step's own shift (the track's: 8) */
#define ROMI_NOTE_MIN (-32)
#define ROMI_NOTE_MAX 31
#define ROMI_VERSION 25u
/* the style SUOMI (suom1saundi's voices and generator) is built in when ROMI_SUOMI is 1: the first thing to leave
 * (ROMI_SUOMI 0) or to become a firmware of its own, should the FM-1 run short of time. ROMI_START_STYLE: the style
 * a fresh start comes up in: 0 the firmware ro:MINImal (suom1saundi its bonus), 1 the firmware suom1saundi */
#ifndef ROMI_SUOMI
#define ROMI_SUOMI 1
#endif
#ifndef ROMI_START_STYLE
#define ROMI_START_STYLE 0
#endif
#define ROMI_SAVER_MS 120000u            /* the screensaver: after 2 minutes without a touch */
#define ROMI_NOBJ (1 + ROMI_PATTERNS)   /* object 0: the settings; 1..4: patterns A..D. In LAZY mode only 0 and
                                         * 1 are saved (B..D are made from A); in HARD all five. In LAZY, objects
                                         * 2..4 load aside: the HARD patterns, back when HARD is chosen again */
#define ROMI_OBJ_MAX 808u               /* the largest packed object, in bytes */

/* ---- life cycle ---- */
void romi_init(uint32_t seed);          /* tables, defaults and a first groove generated from seed */
void romi_panic(void);                  /* silence now */

/* ---- audio context ---- */
/* n stereo frames of signed 24-bit samples (Q23 in int32), at gain_q12 (0..4096) */
void romi_render(int32_t *lr, uint32_t n, uint32_t gain_q12);
/* a MIDI note: channels 1..6 play the tracks (note 60 = the step's base note), channel 10 a drum map */
void romi_midi_note(uint32_t channel, uint32_t note, uint32_t velocity);
void romi_midi_transport(int start);    /* MIDI start / stop in */
int romi_midi_rt_pop(void);             /* a real-time byte to send (0xF8, 0xFA, 0xFC), or -1 */
int romi_midi_out_pop(uint32_t *pkt);   /* a note on or off to send (a USB-MIDI packet; GLOBAL MIDI OUT +NOTES): 1 */

/* ---- main loop ---- */
/* the panel as it is now: held buttons (bit ROMI_B_*), held keys (bit k), detents since the last call */
void romi_input(uint32_t buttons, uint32_t keys, const int32_t enc[ROMI_NE], uint32_t now_ms);
uint32_t romi_dirty(void);              /* bit s: strip s must be drawn again (cleared by the call) */
void romi_draw(uint16_t *px, int strip);   /* strip's 240 x 48 pixels, RGB565 */
void romi_lights(uint32_t *buttons, uint32_t *keys, uint32_t *dim_buttons, uint32_t *dim_keys);
void romi_message(const char *a, const char *b);

/* ---- the project, for the platform's storage: ROMI_NOBJ objects, each saved and loaded on its own ---- */
uint32_t romi_store_get(int obj, void *dst, uint32_t max);   /* the object packed: its bytes (0: too small) */
int romi_store_set(int obj, const void *src, uint32_t len);  /* 0 = loaded; else this object is left as it was */
/* once after SAVE: bit k, object k changed since it was last loaded or saved (0: nothing to write). The platform
 * writes those, calling romi_store_saved(k) for each one written */
uint32_t romi_save_wanted(void);
void romi_store_saved(int obj);

/* ---- project slots: the whole project as one object, up to ROMI_SLOTS of them (SAVE held + a white key) ---- */
#define ROMI_SLOTS 8
#define ROMI_BLOB_MAX 3840u             /* a slot's bytes at most (a full HARD project: about 3.3 KB) */
uint32_t romi_blob_get(void *dst, uint32_t max, uint32_t gen);   /* the project as a slot's bytes (0: too small);
                                                                  * gen: the platform's count of saves (the newest
                                                                  * slot is the one loaded at power-on) */
int romi_blob_set(const void *src, uint32_t len);   /* 0 = loaded (playing goes on from the top) */
int romi_blob_head(const void *src, uint32_t len, uint32_t *gen, uint32_t *style, uint32_t *bpm);   /* 0 = a slot */
void romi_slots(uint32_t used, int cur);           /* bit n: slot n holds a project; cur: the one loaded (-1 none) */
uint32_t romi_slots_used(void);
void romi_slot_info(int n, uint32_t style, uint32_t bpm);   /* what the slots page shows of it */
int romi_slot_want(void);   /* once: -1 nothing, else the slot (0..7) to load, | 0x100: to save the project into
                             * (an empty slot: save as); the platform does it and calls romi_slot_done */
void romi_slot_done(int slot, int ok, int loaded);

/* ---- for tests and the simulator ---- */
int romi_state(int what);
enum { ROMI_Q_PLAYING, ROMI_Q_TRACK, ROMI_Q_PAGE, ROMI_Q_BPM, ROMI_Q_GSTEP, ROMI_Q_PATTERN, ROMI_Q_KEYS_MODE,
       ROMI_Q_LEN, ROMI_Q_STEPS_ON, ROMI_Q_MUTE, ROMI_Q_UNSAVED, ROMI_Q_POS, ROMI_Q_SOLO, ROMI_Q_CURSOR, ROMI_Q_DENSITY, ROMI_Q_LFO_PAGE, ROMI_Q_KEY_STEP, ROMI_Q_SAVER, ROMI_Q_FILL,
       ROMI_Q_HITS = 100,              /* + track: hits sounded since PLAY */
       ROMI_Q_NOTE = 110,              /* + track: the note of its last hit, as played (semitones from its base) */
       ROMI_Q_ACC = 120,               /* + track: its last hit accented (its own or its accent source's) */
       ROMI_Q_LFOPH = 130,
       ROMI_Q_UFO = 140,               /* (the boot's intro too) */
       ROMI_Q_MIXER = 142,
       ROMI_Q_MASCOT = 143, ROMI_Q_SLOT = 144, ROMI_Q_SLOTS = 145, ROMI_Q_SLOTSHOW = 146 };           /* the screensaver shows the style's mascot (30 %) instead of its name */   /* MIXER: ENV held, the mixer open */                        /* GLO held, the style changes: 1 the UFO (to suom1saundi), 2 the fly-in (to ro:MINImal) */           /* + track: its first LFO's phase, 0..999 */
romi_project_t *romi_project(void);

#endif
