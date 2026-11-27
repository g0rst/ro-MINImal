/* SPDX-License-Identifier: MIT
 * ro:MINImal core: six fixed voices, a polymetric probability sequencer, a groove generator, drift, delay,
 * reverb, and the whole user interface drawn into 240 x 48 strips. See romi.h. */
#include "romi.h"

#if defined ROMI_FM1_POOL && !defined PLAT_HOST   /* the FM-1: big buffers go in fm1-base's .pool region */
#define POOL __attribute__((section(".pool")))
#else
#define POOL
#endif

#define INV_SR (1.0f / (float)ROMI_SR)
#define DLY_LEN 16384u                  /* mono delay line, int16: 0.37 s */

/* ------------------------------------------------------------------ math --- */
static float sintab[1025];

static void sin_init(void)
{
    int i;
    for (i = 0; i <= 256; i++) {        /* a quarter by Taylor series, the rest by symmetry */
        float x = (float)i * (6.2831853f / 1024.0f), x2 = x * x;
        float s = x * (1.0f - x2 / 6.0f * (1.0f - x2 / 20.0f * (1.0f - x2 / 42.0f * (1.0f - x2 / 72.0f))));
        sintab[i] = s;
        sintab[512 - i] = s;
        sintab[512 + i] = -s;
        sintab[1024 - i] = -s;
    }
}

static inline float fsin(float turns)   /* sine of a phase in turns, any value */
{
    float x;
    int i;
    turns -= (float)(int)turns;
    if (turns < 0.0f)
        turns += 1.0f;
    x = turns * 1024.0f;
    i = (int)x & 1023;                  /* (a tiny negative phase rounds up to 1.0; a broken one stays in the table) */
    return sintab[i] + (sintab[i + 1] - sintab[i]) * (x - (float)i);
}

static float fexp2(float x)
{
    union { uint32_t u; float f; } b;
    int i;
    float f;
    if (x < -60.0f)
        return 0.0f;
    if (x > 60.0f)
        x = 60.0f;
    i = (int)x;
    if ((float)i > x)
        i--;
    f = x - (float)i;
    b.u = (uint32_t)(i + 127) << 23;
    return b.f * (1.0f + f * (0.6931472f + f * (0.2402265f + f * (0.0555041f + f * (0.0096181f + f * 0.0013333f)))));
}

static float note_hz(float note) { return 440.0f * fexp2((note - 69.0f) * (1.0f / 12.0f)); }
/* a frequency on the nearest note of the equal-tempered scale: the kicks' TUNE in semitone steps, so a kick put in
 * the key sits there to the cent (the bass and the acid are notes; a kick a quarter-tone beside them beats) */
static float in_tune(float hz)
{
    float n = 12.0f, f = note_hz(n);
    while (f * 1.0293022f < hz && n < 120.0f) {   /* (the half-semitone up: 2^(1/24)) */
        n += 1.0f;
        f = note_hz(n);
    }
    return f;
}
/* the per-sample factor of a decay with time constant tau seconds */
static float decay_coef(float tau) { return fexp2(-1.442695f * INV_SR / tau); }
/* 0..127 on an exponential scale from lo to lo * 2^octaves */
static float pmap(float p, float lo, float octaves) { return lo * fexp2(p * (1.0f / 127.0f) * octaves); }
static inline float clip1(float x)      /* soft: linear near 0, 1 at 1.5 and beyond */
{
    if (x > 1.5f)
        return 1.0f;
    if (x < -1.5f)
        return -1.0f;
    return x - x * x * x * (4.0f / 27.0f);
}

static inline uint32_t xs32(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}
static inline float frand(uint32_t *s) { return (float)(xs32(s) >> 8) * (1.0f / 16777216.0f); }   /* 0..1 */
static inline float brand(uint32_t *s) { return frand(s) * 2.0f - 1.0f; }                           /* -1..1 */

/* ----------------------------------------------------------------- state --- */
typedef struct { float gl, gr, sd, sr; } bus_t;
typedef struct { float att, attc, g, norm, held, levels; int32_t hold, cnt; } shape_t;   /* a track's SOUND 2 state */

/* the engines of tracks 5 and 6 (PIIP's in piip_voice.inc) */
typedef struct { float ph[3], f[3], ft[3], gc, amp, ac, ienv, ic, idx, lp, vel, cf, hp; } stab_v;
typedef struct { float amp, ac, lp, bp, fc, q, pan, vel; } click_v;

typedef struct { float g, k, a1, a2, a3, ic1, ic2; } tsvf_t;   /* a TPT state-variable filter's state (tsvf_set) */

#define SC_N 13                         /* a scene's values a track: p0..3, q1..3, level, dly, rev, cutoff, reso, pan */
static struct {
    romi_project_t prj;
    /* audio */
    uint32_t rng;                       /* audio context only */
    volatile uint8_t playing, want_play, want_stop;
    volatile uint8_t pending_pat;       /* 0xFF: none */
    float clk;                          /* samples to the next step */
    float cur_dur;                      /* the current step's length in samples */
    float songpos;                      /* steps since PLAY (with the fraction), for the LFOs: set each block */
    float mclk;                         /* samples to the next MIDI clock */
    uint32_t gstep;                     /* steps since start */
    volatile uint8_t pos[ROMI_TRACKS];  /* each track's step, for the screen */
    volatile uint32_t gstep_ui;
    float drift[ROMI_TRACKS][2];
    struct { int32_t delay, gap; int8_t note; uint8_t on, acc, rep, si; float vel; } pend[ROMI_TRACKS][2];
    uint8_t early[ROMI_TRACKS];         /* this step was already scheduled from the one before: it plays early */
    uint8_t hit[ROMI_TRACKS], hit_prev[ROMI_TRACKS], hit_early[ROMI_TRACKS];   /* did the track's step fire: now,
                                         * a step ago, and the early one's answer */
    volatile uint32_t hits[ROMI_TRACKS];
    volatile int8_t last_note[ROMI_TRACKS];
    volatile uint8_t tq[16][3];         /* triggers from the main loop: track, note + 64, velocity */
    volatile uint8_t tq_w, tq_r;
    volatile uint8_t rt[16];            /* MIDI real-time bytes out */
    volatile uint8_t rt_w, rt_r;
    volatile uint32_t mo[32];           /* MIDI notes out (USB-MIDI packets), from the render */
    volatile uint8_t mo_w, mo_r;
    uint8_t mo_on[ROMI_TRACKS];         /* the note each track holds out, + 1 (0 none) */
    int32_t mo_left[ROMI_TRACKS];       /* samples until its note-off */
    volatile uint8_t flash[ROMI_TRACKS];   /* a trigger happened: the screen shows it */
    bus_t bus[ROMI_TRACKS];
    struct { float ph, amp, ac, penv, pc, f0, pd, drive, norm, vel, clickamt; int32_t click; } kick;
    struct { float ph, mph, f, ft, gc, amp, ac, ienv, ic, idx, ratio, att, vel, ism, lp; } sub;
    struct { float ph, mph, ph2, mph2, f, amp, ac, metal, lp, vel; } hat;
    struct { float ph, mph, f, benv, bc, bend, amp, ac, ienv, ic, idx, ratio, vel; } perc;
    stab_v stab[2];                     /* tracks 5 and 6, each its engine's own */
    click_v click[2];
    float slot_pan[2];                  /* tracks 5 and 6: where a click scattered to (0.5: the middle) */
    float mf_low[2], mf_band[2], mb_lp[2], ma_lp[2];   /* the master filter (a state-variable a side), the bass shelf */
    volatile int8_t br_req;             /* BEAT REPEAT: -1 off, 0..3 a length asked for (SEL + white key 1..4) */
    int8_t br_on;                       /* the length repeating, -1 none */
    volatile uint8_t pfx;               /* PERFORM (SEL + white keys 5..8, held): bit 0 TAPE STOP, 1 SWEEP, 2 FREEZE,
                                         * 3 THROW */
    float ts_rate, ts_rd, ts_x;         /* TAPE STOP: the tape's speed, where it reads (behind the write), the mix */
    uint32_t ts_w;
    float sw_a, fz_in;                  /* SWEEP: how far closed (0..1); FREEZE: the mix still going in (s left) */
    uint8_t sc_ok, sc_mx;               /* SCENES: bit 0 A stored, bit 1 B; the morph between them, 0..127 */
    uint8_t scene[2][ROMI_PATTERNS][ROMI_TRACKS][SC_N];   /* each: per pattern and track the sound and its mix */
    uint8_t scene_m[2][4];              /* and the master: FILTER, D.FDBK, R.SIZE, AIR */
    uint32_t br_len, br_pos;            /* its length, its place (first recorded, then looped) */
    float br_x;                         /* the crossfade into and out of the repeat */
    shape_t shape[ROMI_TRACKS];
    float duck_env, duck_s;             /* the sidechain: its envelope, and that eased in over 2 ms (no step, no pop) */
    uint32_t dly_w;
    float dly_lp;
    uint32_t comb_i[4], ap_i[4];
    float comb_f[4];
    /* ui */
    uint32_t ui_rng;
    uint8_t track, page, keys_mode, unsaved, save_wanted;
    int8_t octave;
    volatile int8_t solo;               /* the one track heard, -1: all */
    uint32_t sel_t;                     /* SEL went down (0: not held) */
    uint8_t sel_used;                   /* track keys were pressed while SEL was held */
    uint32_t new_t;                     /* NEW went down (0: not held, or its hold already acted) */
    uint32_t clr_t;                     /* CLEAR went down (held 2 s: fr3i) */
    uint8_t pick, pick_cur;             /* HOME held: the genres to choose from, open; the one the cursor is on */
    uint32_t save_dn;                   /* SAVE went down (held: the slots page after 0.3 s) */
    int16_t slot_req;                   /* SAVE held + a white key: the slot asked for (| 0x100: save into it), -1 */
    int8_t slot_cur;                    /* the slot loaded, -1 none */
    uint8_t slot_used, slot_show, slot_style[ROMI_SLOTS], slot_bpm[ROMI_SLOTS];
    uint8_t cursor;                     /* the TIMING page: the step its first knob moves */
    uint32_t saved_sum[ROMI_NOBJ];      /* each object's sum as last loaded or saved (0: never) */
    volatile uint8_t evolve;            /* the chain came round in EVOLVE: new variations wanted */
    uint8_t base_changed;               /* A changed: B..D to be made again */
    romi_pattern_t aside[3];            /* HARD's B..D, kept while LAZY plays its own (and loaded there in LAZY) */
    uint8_t aside_ok;                   /* bit k: aside[k] holds a HARD pattern */
    volatile uint8_t kick_roll;         /* C paused its kick before the bar: the main loop throws for a new kick */
    uint8_t kick_rolled;                /* thrown once in this visit of C */
    uint16_t pv[ROMI_TRACKS];           /* the play variations of this phrase (pv_roll) */
    uint8_t pv_rot[ROMI_TRACKS], pv_pat;
    uint8_t brk;                        /* this bar's FILL (the bar before a pattern is left): FL_* */
    float brk_sw, brk_swa;              /* its SWEEP: where in the bar (0..1), and smoothed */
    int8_t pv_note[ROMI_TRACKS];        /* each track's last note: what a ghost or a fill plays */
    uint8_t slide_now;                  /* the note being triggered slides (sub, stab: its step's SLIDE) */
    uint8_t hacc[ROMI_TRACKS];          /* this step: the track's hit was accented (for the tracks it accents) */
    uint8_t last_acc[ROMI_TRACKS];      /* its last hit accented */
    uint8_t pre[ROMI_TRACKS];           /* the last trig condition of the track came out true (PRE) */
    volatile uint8_t fill;              /* FILL: ARP held */
    uint32_t arp_t;                     /* ARP pressed: when (a tap mutates, a hold fills) */
    uint32_t lfo_t;                     /* LFO pressed: when (a tap turns the pages, a hold resets the track) */
    uint8_t lfo_held;
    uint32_t env_t;                     /* ENV pressed: when (a tap: the page MIX; held 0.6 s: the mixer) */
    uint8_t env_held, mixer;            /* the mixer open: six faders, mutes at a touch, a group on one knob */
    uint8_t mx_grp;                     /* the group: the tracks on the master (white keys 1..6 in the mixer) */
    uint8_t mx_mom;                     /* black keys held past a tap: what they flipped, back at the release */
    uint32_t mx_t[7];                   /* black keys 1..7 pressed in the mixer: when */
    uint8_t mx_was[7];                  /* and the mutes of their tracks before the press */
    uint32_t mx_ms;                     /* the mixer's meters: 30 frames a second */
    float mx_g[ROMI_TRACKS];            /* each track's mute, smoothed (5 ms): a mute cuts at once, the tails too */
    tsvf_t flt[ROMI_TRACKS];            /* each track's FILTER, its cutoff and resonance after the LFOs this block */
    float flt_c[ROMI_TRACKS], flt_q[ROMI_TRACKS];
    uint8_t flt_on[ROMI_TRACKS];
    romi_track_t eng_keep[ROMI_PATTERNS];   /* HARD, an engine changed: the track as it was in each pattern (undo) */
    uint8_t eng_keep_ok, eng_keep_t;
    uint32_t fx_t;                      /* FX pressed: when (a tap turns the pages, a hold resets the effects) */
    uint8_t fx_held;
    float lfo_t0[ROMI_TRACKS];          /* where the track's LFOs were last restarted, in steps of the song */
    bus_t bus_t[ROMI_TRACKS];           /* a mix modulated by an ENV: the block's target, reached by a ramp */
    bus_t bus_d[ROMI_TRACKS];
    /* the screensaver: after ROMI_SAVER_MS without a touch, until the next one */
    uint32_t touch_ms, saver_ms;        /* the last touch; the last frame of the animation */
    uint8_t saver;
    /* GLO held: the other style, with a show. The picture collapses like an old tube's and beeps; to suom1saundi
     * an UFO lands in the forest, the screen zooms, it explodes into the name; to ro:MINImal the name flies in */
    uint32_t glo_t, ufo_t, ufo_ms;      /* GLO pressed: when; the animation's start; its last frame */
    uint32_t ufo_f;                     /* the show's clock, in frames of 33 ms: at most two a drawn frame, so a slow
                                         * screen slows the show down rather than skipping its pictures */
    uint32_t shown, shown_at;           /* pictures handed to the screen (romi_dirty); the count at the show's last
                                         * step: the show steps on only once its last picture went out */
    uint8_t glo_held, ufo;              /* (ufo: the show running: 1 the UFO, 2 the fly-in, 3 FRE3tek's sound system) */
    uint8_t home_held, show_to, prev_style;   /* HOME held 2 s: into FRE3tek, home to ro:MINImal; the style a show
                                               * ends in */
    uint32_t home_t;
    uint8_t fade;                       /* after the show: its last picture fades into the pages (which show;
                                         * 3: none, from black) */
    uint8_t intro, boot;                /* the show at power-on (the style's own, no collapse): it does not change
                                         * the style, and a touch ends it and still acts; boot: not begun yet */
    uint32_t fade_t, fade_ms;
    volatile uint8_t jg_want;           /* the jingle: asked for by the UI (1 UFO, 2 the beep alone, 3 stop) */
    uint8_t jg_mode;
    volatile uint8_t mus_on;            /* the music: 0 fades out with the picture (the show), 1 back with the fade */
    float mus_g;                        /* where it is, 0..1 */
    float cmp_env, crush_l, crush_r;    /* FRE3tek's master: the level its compressor follows, the crusher's hold */
    uint32_t crush_n;
    uint32_t jg_n, jg_rng;
    float jg_ph, jg_lp, jg_ph2;
    uint32_t sv_hits[ROMI_TRACKS];      /* hits seen: they light the dots, the kick's swell the name */
    uint8_t sv_glow[ROMI_TRACKS][16];   /* each dot's light, fading */
    uint8_t sv_env;                     /* the swell, 255 on a kick, settling */
    uint8_t sv_mascot;                  /* the screensaver shows the style's mascot instead of its name (30 %) */
    int16_t sv_x, sv_y, sv_dx, sv_dy;   /* the name's middle, drifting (in 1/16 px) */
    uint8_t density;                    /* the generator's: 0 sparse, 1 medium, 2 busy (set by a whole NEW) */
    uint8_t eu_armed;                   /* the next turn on the EUCLID page keeps an undo first */
    uint32_t btn, keys, now;
    uint8_t step_edited;                /* a held step was edited: its release does not toggle it */
    uint32_t dirty;
    uint32_t seen_gstep;
    char msg[2][20];
    uint32_t msg_until;
    romi_pattern_t undo;
    uint8_t undo_pat, undo_ok;
} R;

static int16_t dly_buf[DLY_LEN] POOL;
static const uint16_t COMB_LEN[4] = {1116, 1277, 1422, 1557};
static const uint16_t AP_LEN[4] = {556, 441, 579, 464};   /* left: 0, 1; right: 2, 3 */
static int16_t comb_buf[4][1557] POOL;   /* the reverb's lines, 16 bit: 1.0 is 8192 (four times headroom) */
static int16_t ap_buf[4][579] POOL;
#define RV_IN (1.0f / 8192.0f)
static inline int16_t rv_out(float x)
{
    x *= 8192.0f;
    return (int16_t)(x > 32767.0f ? 32767 : x < -32768.0f ? -32768 : (int32_t)x);
}

#define NSCALES 6
static const uint8_t SCALES[NSCALES][7] = {
    {0, 2, 3, 5, 7, 8, 10},             /* minor */
    {0, 2, 3, 5, 7, 9, 10},             /* dorian */
    {0, 1, 3, 5, 7, 8, 10},             /* phrygian */
    {0, 3, 5, 7, 10, 12, 15},           /* minor pentatonic */
    {0, 1, 4, 5, 7, 8, 10},             /* phrygian dominant: the psytrance scale */
    {0, 2, 3, 5, 7, 8, 11},             /* harmonic minor */
};
static const int8_t CHORDS[5][3] = {{0, 3, 7}, {0, 3, 10}, {3, 10, 14}, {0, 5, 10}, {0, 7, 12}};
/* the stab's chords in the key: scale degrees stacked on the note's own (triad, seventh, ninth, sus in fourths, the
 * fifth and octave), so a chord on III or VI is major, on ii diminished, as the key has it; CHORDS (fixed minor
 * shapes) only for a note outside the scale */
static const int8_t DCHORDS[5][3] = {{0, 2, 4}, {0, 2, 6}, {2, 6, 8}, {0, 3, 6}, {0, 4, 7}};
static int scale_note(int degree);
static int note_degree(int note, int *deg)   /* the scale degree of a note (semitones over the root), if it has one */
{
    int d;
    for (d = -14; d <= 28; d++)
        if (scale_note(d) == note) {
            *deg = d;
            return 1;
        }
    return 0;
}
static const float PERC_RATIO[8] = {1.0f, 1.41f, 1.73f, 2.0f, 2.76f, 3.5f, 4.07f, 5.33f};

#define PAT (&R.prj.pat[R.prj.cur_pat])   /* the pattern playing */
#define PP (&R.prj.pp[R.prj.cur_pat & 3u])   /* its own properties (PATTERN page) */
#if ROMI_SUOMI
#define STYLE (R.prj.style)                 /* 0 ro:MINImal, 1 suom1saundi, 2 FRE3tek, 3 schr4nz, 4 psydub, 5 neur0funk */
#else
#define STYLE 0
#endif
#define SUOMI (STYLE == 1)
#define TEK (STYLE == 2)
#define SCH (STYLE == 3)                /* schr4nz (GLO held 2 s in FRE3tek) */
#define TEKV (STYLE == 2 || STYLE == 3 || STYLE == 5)   /* memetek's voices and master: FRE3tek, schr4nz, neur0funk */
#define NEU (STYLE == 5)                /* neur0funk (HOME held 2 s in schr4nz) */
#define TPERC (TEKV && !NEU)            /* track 4 is ro:MINImal's percussion (FRE3tek, schr4nz; neur0funk: a snare) */
#define PSY (STYLE == 4)                /* psydub (HOME held 2 s in suom1saundi) */
#define SUOK (STYLE == 1 || STYLE == 4) /* suom1saundi's voices and variation rules: it and psydub */
#define FREI (STYLE == 6)               /* fr3i: an empty project beyond the genres, each of tracks 1..4 sounding as a
                                         * genre of its own choice (the FR3I page: HOME three times) */
#define DUBT (STYLE == 7)               /* dubt3ch: dub techno */
#define ELEC (STYLE == 8)               /* el3ctro: electro */
#define TWOS (STYLE == 9)               /* 2st3p: UK garage */
#define NGENRE 10                       /* the genres 0..9 (6, fr3i, none of its own: its tracks take theirs) */
#define MIXED (STYLE >= 6)              /* fr3i and the genres after it: each track's voice from wherever it is (the
                                         * render's mixed path), the sum through ro:MINImal's master */
#define GS(t) (FREI ? ((t) < ROMI_STAB ? (int)R.prj.vg[t] : 0) : (int)STYLE)   /* the genre track t plays as: its
                                         * names, its rules, its play variations (in fr3i tracks 5 and 6 as
                                         * ro:MINImal's) */
/* the voices the genres after fr3i borrow, a track each: dubt3ch all ro:MINImal's; el3ctro ro:MINImal's kick tuned
 * to an 808, suom1saundi's acid as the bass, memetek's six-square 808 hats, ro:MINImal's FM percussion as the
 * cowbell; 2st3p ro:MINImal's kick, sub and hat, neur0funk's snare made short and crisp */
static const uint8_t VMAP[3][4] = {{0, 0, 0, 0}, {0, 1, 2, 0}, {0, 0, 0, 5}};
#define VS_OF(g, t) ((g) >= 7 ? (int)VMAP[(g) - 7][(t) & 3] : (g))
#define VS(t) ((t) >= ROMI_STAB ? 0 : VS_OF(GS(t), (t)))   /* the voice track t sounds with (0..5: whose) */
#define G_TEKV(g) ((g) == 2 || (g) == 3 || (g) == 5)   /* memetek's voices */
#define G_TPERC(g) ((g) == 2 || (g) == 3)              /* track 4 there: ro:MINImal's percussion */
#define SUOK_T(t) (GS(t) == 1 || GS(t) == 4)
#define NOT6(g) ((g) == 6 ? 7 : (g))        /* (a genre to choose for a track: fr3i is none) */
/* fr3i: memetek's voices play without memetek's master (its drive, crusher and compressor are the genre's sum); this
 * brings each genre's to about the level it has there */
static const float FR_TKG[6][4] = {{0}, {0}, {0.69f, 0.52f, 0.81f, 0.0f}, {0.57f, 0.43f, 0.72f, 0.0f}, {0},
                                   {0.62f, 0.62f, 0.68f, 0.57f}};   /* (measured: each voice alone, rms at home and here) */
#ifndef NEU_IN
#define NEU_IN 0.2f                     /* neur0funk: the sum into the drive (milder), out of the compressor */
#endif
#ifndef NEU_DRIVE
#define NEU_DRIVE 2.4f
#endif
#ifndef NEU_MASTER
#define NEU_MASTER 1.45f
#endif
#ifndef SCH_IN
#define SCH_IN 0.15f                    /* schr4nz: the sum into the drive, the drive, out of the compressor */
#endif
#ifndef SCH_DRIVE
#define SCH_DRIVE 5.0f
#endif
#ifndef SCH_MASTER
#define SCH_MASTER 1.0f
#endif
#ifndef TEK_IN
#define TEK_IN 0.2f                     /* FRE3tek: the sum into memetek's drive, and out of its compressor */
#endif
#ifndef TEK_MASTER
#define TEK_MASTER 1.15f
#endif
#define BASE (&R.prj.pat[0])                /* pattern A: in LAZY the one edited, B..D are made from it */
#define EDT (R.prj.mode ? PAT : BASE)       /* the pattern the panel edits: A (LAZY), the one playing (HARD) */

/* ---------------------------------------------------------------- voices --- */
/* a parameter with its drift: d in -1..1, scaled by the project's drift amount, up to +-24 of 127 */
static float drifted(int t, int which, uint8_t p)
{
    float v = (float)p + R.drift[t][which] * (float)R.prj.drift * (24.0f / 127.0f);
    return v < 0.0f ? 0.0f : v > 127.0f ? 127.0f : v;
}

/* ---- the LFOs: two a track, in time with the groove, cheap (evaluated once a block or once a hit) ----
 * Their phase comes from the song position in steps (R.songpos, set each block), so they line up with the bars
 * and start from zero at PLAY. Stopped, they rest at that position. */
static const uint16_t LFO_STEPS[9] = {1, 2, 4, 8, 16, 32, 64, 128, 256};

static float lfo_wave(const romi_lfo_t *l, int t, int k)
{
    float pos = PAT->tr[t].lfo_rst ? R.songpos - R.lfo_t0[t] : R.songpos;   /* restarted by a track's hits */
    float len = (float)LFO_STEPS[l->rate > 8 ? 8 : l->rate], c = (pos < 0.0f ? 0.0f : pos) / len, ph;
    uint32_t cyc = (uint32_t)c, h;
    ph = c - (float)cyc;
    switch (l->shape) {
    case 1: return ph < 0.5f ? 4.0f * ph - 1.0f : 3.0f - 4.0f * ph;
    case 2: return 1.0f - 2.0f * ph;
    case 3: return ph < 0.5f ? 1.0f : -1.0f;
    case 4:                             /* random: a value a cycle, the same at the same place in the song */
        h = (cyc + 1u) * 2654435761u ^ (uint32_t)(t * 97 + k * 31 + 1) * 40503u;
        h ^= h >> 15;
        h *= 2246822519u;
        h ^= h >> 13;
        return (float)(h >> 8) * (2.0f / 16777216.0f) - 1.0f;
    default: return fsin(ph);
    }
}

/* a TPT state-variable filter (Zavalishin): low, band, high; stable at any cutoff, cheap to retune */

static void tsvf_set(tsvf_t *f, float hz, float q)
{
    float w;
    if (hz < 20.0f) hz = 20.0f;
    if (hz > 18000.0f) hz = 18000.0f;
    if (q < 0.3f) q = 0.3f;
    w = hz * (0.5f * INV_SR);
    f->g = fsin(w) / fsin(w + 0.25f);   /* tan(pi hz / sr) */
    f->k = 1.0f / q;
    f->a1 = 1.0f / (1.0f + f->g * (f->g + f->k));
    f->a2 = f->g * f->a1;
    f->a3 = f->g * f->a2;
}

static inline float tsvf_run(tsvf_t *f, float x, int mode)   /* 0 low, 1 band, 2 high */
{
    float v3 = x - f->ic2, v1 = f->a1 * f->ic1 + f->a2 * v3, v2 = f->ic2 + f->a2 * f->ic1 + f->a3 * v3;
    f->ic1 = 2.0f * v1 - f->ic1;
    f->ic2 = 2.0f * v2 - f->ic2;
    return mode == 0 ? v2 : mode == 1 ? v1 : x - f->k * v1 - v2;
}

static inline float ttanh(float x)      /* tanh, rational, exact enough to drive with */
{
    float x2;
    if (x > 3.0f) return 1.0f;
    if (x < -3.0f) return -1.0f;
    x2 = x * x;
    return x * (27.0f + x2) / (27.0f + 9.0f * x2);
}

#include "piip_voice.inc"
#include "noise_voice.inc"
#include "vox_voice.inc"

/* the sum of the track's LFOs aimed at target, in 0..127 units */
#if ROMI_SUOMI
static float su_env(int t);
#endif
static float voice_env(int t)           /* how loud a voice sounds now, 0..1: its envelope (the ENV follower) */
{
    float e;
#if ROMI_SUOMI
    if (VS(t) && t < ROMI_STAB && !(G_TPERC(VS(t)) && t == ROMI_PERC)) {
        e = su_env(t);
        return e > 1.0f ? 1.0f : e;
    }
#endif
    if (t >= ROMI_STAB) {               /* tracks 5 and 6: their engine */
        int s = t - ROMI_STAB, en = PAT->tr[t].engine;
        e = en == ROMI_ENG_PIIP ? PI[s].amp * PI[s].vel : en == ROMI_ENG_STAB ? R.stab[s].amp * R.stab[s].vel
          : en == ROMI_ENG_NOISE ? NZ[s].amp * NZ[s].vel : en == ROMI_ENG_VOX ? VX[s].amp * VX[s].vel
          : R.click[s].amp * R.click[s].vel;
        return e > 1.0f ? 1.0f : e;
    }
    switch (t) {
    case ROMI_KICK: e = R.kick.amp * R.kick.vel; break;
    case ROMI_SUB: e = R.sub.amp * R.sub.vel; break;
    case ROMI_HAT: e = R.hat.amp * R.hat.vel; break;
    default: e = R.perc.amp * R.perc.vel; break;
    }
    return e > 1.0f ? 1.0f : e;
}
static float lfo_offset(int t, int target)
{
    const romi_track_t *tr = &PAT->tr[t];
    float o = 0.0f;
    int k;
    for (k = 0; k < ROMI_LFOS; k++)
        if (tr->lfo[k].depth && tr->lfo[k].target == target)
            o += (float)tr->lfo[k].depth * lfo_wave(&tr->lfo[k], t, k);
    if (tr->env_src && tr->env_src - 1 != t && tr->env_depth && tr->env_tgt == target)
        o += (float)tr->env_depth * 2.0f * voice_env(tr->env_src - 1);   /* ENV: up to +-127 */
    return o;
}

static float lim127(float v) { return v < 0.0f ? 0.0f : v > 127.0f ? 127.0f : v; }

static int env_mix(int t)               /* the track's ENV moves its mix: ramped through the block */
{
    const romi_track_t *tr = &PAT->tr[t];
    return tr->env_src && tr->env_depth && tr->env_tgt >= 4 && tr->env_tgt < 8;
}
static void bus_update(int t)
{
    const romi_track_t *tr = &PAT->tr[t];
    bus_t *b = env_mix(t) ? &R.bus_t[t] : &R.bus[t];
    float lev = lim127((float)tr->level + lfo_offset(t, 4)) * (1.0f / 127.0f);
    float pan = lim127((float)tr->pan + lfo_offset(t, 5)) * (1.0f / 127.0f);
    float l = 2.0f * (1.0f - pan), r = 2.0f * pan;
    lev *= lev;
    b->gl = lev * (l > 1.0f ? 1.0f : l);
    b->gr = lev * (r > 1.0f ? 1.0f : r);
    b->sd = lev * lim127((float)tr->dly + lfo_offset(t, 6) + (R.brk & 8u && t != ROMI_KICK && t != ROMI_SUB ? 48.0f : 0.0f)) *
            (1.0f / 127.0f);            /* (FILL ECHO: everything but the low end into the echo) */
    b->sr = lev * lim127((float)tr->rev + lfo_offset(t, 7)) * (1.0f / 127.0f);
}

#if ROMI_SUOMI
#include "suomi_voices.inc"
#endif

static void slice_hit(int t);
static float step_samples(void);

/* lock: the step's own values for the four sound parameters (0: the track's), or NULL */
static void trig(int t, int note, float vel, int acc, const uint8_t *lock)
{
    const romi_track_t *tr = &PAT->tr[t];
    uint8_t p[4], q[4];
    int li, pt;
    float root = (float)R.prj.root, x;
    int stab_quiet = t < ROMI_STAB || R.stab[t - ROMI_STAB].amp < 0.05f;
    for (li = 0; li < 4; li++) {          /* the step's lock or the track's value, then the LFOs on it */
        p[li] = lock && lock[li] ? (uint8_t)(lock[li] - 1u) : tr->p[li];
        p[li] = (uint8_t)lim127((float)p[li] + lfo_offset(t, li));
        q[li] = lock && lock[4 + li] ? (uint8_t)(lock[4 + li] - 1u) : tr->q[li];
        x = (float)q[li] + lfo_offset(t, 8 + li) * (li ? 1.0f : 48.0f / 127.0f);   /* (pitch: 48 steps, not 127) */
        q[li] = (uint8_t)(li ? lim127(x) : x < 0.0f ? 0.0f : x > 48.0f ? 48.0f : x);
    }
    pt = (int)q[0] - 24;                  /* SOUND 2 PITCH: the whole track, in semitones */
    if (t != ROMI_HAT)
        note += pt;
    /* SOUND 2: attack (hat, stab, click), drive (all but the kick: its own is on SOUND), crush (all) */
    {
        shape_t *sh = &R.shape[t];
        int has_att = t >= ROMI_STAB ? PAT->tr[t].engine == ROMI_ENG_STAB || PAT->tr[t].engine == ROMI_ENG_CLICK ||
                                       PAT->tr[t].engine == ROMI_ENG_VOX
                                     : !STYLE && t == ROMI_HAT;   /* (PIIP, HATTU:
                                                                                         * their own there) */
        float g = t == ROMI_KICK ? 1.0f : 1.0f + (float)q[2] * (6.0f / 127.0f);
        if (has_att && q[1]) {
            if (t < ROMI_STAB || tr->engine != ROMI_ENG_STAB || stab_quiet)
                sh->att = 0.0f;
            sh->attc = 1.0f - decay_coef(0.0005f * fexp2((float)q[1] * (7.3f / 127.0f)));
        } else {
            sh->att = 1.0f;
            sh->attc = 1.0f;
        }
        sh->g = g;
        sh->norm = g > 1.001f ? 1.0f / clip1(g) : 1.0f;
        sh->hold = q[3] ? 1 + (int32_t)q[3] * 15 / 127 : 1;
        sh->levels = q[3] ? fexp2(12.0f - (float)q[3] * (10.0f / 127.0f)) : 0.0f;
    }
    bus_update(t);
    slice_hit(t);
    R.flash[t] = 1;
    R.last_note[t] = (int8_t)note;
    if (t == (int)R.prj.sc_src)
        R.duck_env = 1.0f;
    if (t >= ROMI_STAB) {               /* tracks 5 and 6: their engine, STAB, CLICK or PIIP, in either style */
        int s = t - ROMI_STAB;
        if (tr->engine == ROMI_ENG_PIIP) {
            piip_trig(s, t, note, vel, acc, R.slide_now, p, q, root);
            R.slot_pan[s] = 0.5f;
        } else if (tr->engine == ROMI_ENG_NOISE) {
            noise_trig(s, note, vel, p, q, step_samples());
            R.slot_pan[s] = 0.5f;
        } else if (tr->engine == ROMI_ENG_VOX) {
            vox_trig(s, t, note, vel, acc, R.slide_now, p, q, root);
            R.slot_pan[s] = 0.5f;
        } else if (tr->engine == ROMI_ENG_STAB) {
            stab_v *ST = &R.stab[s];
            int ct = p[2] * 5 / 128, deg, ch[3];
            float det = (float)p[3] * (0.008f / 127.0f);
            int i, slide = R.slide_now && ST->amp > 0.01f, glide = tr->glide && ST->amp > 0.05f;
            if (note_degree(note, &deg))    /* in the key: the chord the key builds on this degree */
                for (i = 0; i < 3; i++)
                    ch[i] = scale_note(deg + DCHORDS[ct][i]) - note;
            else
                for (i = 0; i < 3; i++)
                    ch[i] = CHORDS[ct][i];
            for (i = 0; i < 3; i++) {       /* GLIDE: an overlapping chord glides there; SLIDE: always, no new attack */
                ST->ft[i] = note_hz(root + 24.0f + (float)note + (float)ch[i]) * (1.0f + det * (float)(i - 1));
                if (!glide && !slide)
                    ST->f[i] = ST->ft[i];
            }
            ST->gc = tr->glide ? 1.0f - decay_coef(pmap((float)tr->glide, 0.002f, 6.0f)) : 1.0f - decay_coef(0.05f);
            ST->ac = decay_coef(pmap(drifted(t, 0, p[0]), 0.03f, 4.5f));
            ST->idx = drifted(t, 1, p[1]) * (0.5f / 127.0f);
            ST->cf = 0.05f + 0.2f * (float)p[1] * (1.0f / 127.0f);   /* BRIGHT: where the filter rests, 0.4 to 2.2 kHz */
            ST->ic = decay_coef(pmap((float)p[0], 0.02f, 4.0f));
            if (slide) {
                ST->amp = ST->amp > 0.85f ? ST->amp : 0.85f;
                ST->vel = ST->vel > vel ? ST->vel : vel;
            } else {
                ST->ienv = 1.0f;
                ST->amp = 1.0f;
                ST->vel = vel;
            }
            R.slot_pan[s] = 0.5f;
        } else {
            click_v *CL = &R.click[s];
            float sc = (float)p[3] * (1.0f / 127.0f);
            float f = pmap((float)p[1], 400.0f, 3.8f) * fexp2((float)note * (1.0f / 12.0f) + brand(&R.rng) * sc * 1.5f);
            float fc = 6.2831853f * f * INV_SR;
            CL->fc = fc > 0.9f ? 0.9f : fc;
            CL->q = 1.0f - (float)p[2] * (0.94f / 127.0f);
            CL->ac = decay_coef(pmap(drifted(t, 0, p[0]), 0.0008f, 6.0f));
            CL->pan = 0.5f + brand(&R.rng) * sc * 0.5f;
            CL->amp = 1.0f;
            CL->vel = vel;
            R.slot_pan[s] = CL->pan;
        }
        return;
    }
#if ROMI_SUOMI
    if (VS(t) && !(G_TPERC(VS(t)) && t == ROMI_PERC)) {   /* suom1saundi's voices on tracks 1..4 (FRE3tek, schr4nz: track 4
                                                 * is ro:MINImal's percussion, FM toms or metal) */
        su_trig(t, note, vel, acc, R.slide_now, p, q, root);
        return;
    }
#endif
    switch (t) {
    case ROMI_KICK: {
        float g = 1.0f + (float)p[3] * (5.0f / 127.0f);
        R.kick.f0 = in_tune(pmap((float)p[0], 36.0f, 1.0f)) * fexp2((float)note * (1.0f / 12.0f));
        R.kick.ac = decay_coef(pmap(drifted(t, 0, p[1]), 0.05f, 3.0f));
        R.kick.pd = drifted(t, 1, p[2]) * (7.0f / 127.0f);
        R.kick.pc = decay_coef(pmap((float)q[2], 0.006f, 3.0f));   /* SOUND 2: P.TIME */
        R.kick.clickamt = (float)q[1] * (0.6f / 127.0f);          /* SOUND 2: CLICK */
        R.kick.penv = 1.0f;
        R.kick.drive = g;
        R.kick.norm = 1.0f / clip1(g);
        R.kick.amp = 1.0f;
        R.kick.ph = 0.0f;
        R.kick.click = 90;
        R.kick.vel = vel;
        break;
    }
    case ROMI_SUB: {
        int slide = R.slide_now && R.sub.amp > 0.01f;   /* SLIDE: bound to the note before, no new attack */
        int legato = R.sub.amp > 0.05f || slide;
        R.sub.ft = note_hz(root + 12.0f + (float)note);   /* an octave over the root (F2, 87 Hz): heard on small
                                                            * speakers and apart from the kick; PITCH -12 for the deep one */
        R.sub.gc = p[3] ? 1.0f - decay_coef(pmap((float)p[3], 0.002f, 6.0f))
                 : slide ? 1.0f - decay_coef(0.05f) : 1.0f;   /* (a slide without GLIDE: 50 ms) */
        if (!legato) {
            R.sub.f = R.sub.ft;
            R.sub.ph = R.sub.mph = 0.0f;
            R.sub.att = 0.0f;
        }
        R.sub.ac = decay_coef(pmap(drifted(t, 0, p[0]), 0.04f, 4.0f));
        R.sub.idx = drifted(t, 1, p[1]) * (0.45f / 127.0f) * (acc ? 1.4f : 1.0f);
        R.sub.ic = decay_coef(pmap((float)q[1], 0.01f, 4.0f));   /* SOUND 2: FM.TIME */
        R.sub.ratio = (float)(1 + p[2] * 3 / 128);
        if (slide) {                    /* the tone goes on: no FM burst, the level lifted back (smoothly) */
            R.sub.att *= R.sub.amp > 0.85f ? 1.0f : R.sub.amp * (1.0f / 0.85f);
            R.sub.amp = R.sub.amp > 0.85f ? R.sub.amp : 0.85f;
            R.sub.vel = R.sub.vel > vel ? R.sub.vel : vel;
        } else {
            if (legato) {               /* a note into a sounding one: from where its level is, not a jump (a pop) */
                R.sub.att *= R.sub.amp * R.sub.vel / (vel > 0.01f ? vel : 0.01f);
                if (R.sub.att > 1.0f)
                    R.sub.att = 1.0f;
            }
            R.sub.ienv = 1.0f;
            R.sub.amp = 1.0f;
            R.sub.vel = vel;
        }
        break;
    }
    case ROMI_HAT: {
        float open = acc ? 1.0f + (float)p[3] * (7.0f / 127.0f) : 1.0f;
        R.hat.f = pmap((float)p[1], 3000.0f, 1.6f) * fexp2((float)note * (1.0f / 24.0f) + (float)pt * (1.0f / 12.0f));
        R.hat.ac = decay_coef(pmap(drifted(t, 0, p[0]), 0.006f, 4.0f) * open);
        R.hat.metal = drifted(t, 1, p[2]) * (1.0f / 127.0f);
        R.hat.amp = 1.0f;
        R.hat.vel = vel;
        break;
    }
    case ROMI_PERC:
        R.perc.f = note_hz(root + 36.0f + (float)note);
        R.perc.ac = decay_coef(pmap(drifted(t, 0, p[0]), 0.012f, 4.5f));
        R.perc.idx = drifted(t, 1, p[1]) * (0.6f / 127.0f);
        R.perc.ic = decay_coef(0.03f);
        R.perc.ienv = 1.0f;
        R.perc.ratio = PERC_RATIO[p[2] >> 4];
        R.perc.bend = (float)p[3] * (2.0f / 127.0f);
        R.perc.bc = decay_coef(pmap((float)q[1], 0.003f, 4.0f));   /* SOUND 2: B.TIME */
        R.perc.benv = 1.0f;
        R.perc.amp = 1.0f;
        R.perc.ph = R.perc.mph = 0.0f;
        R.perc.vel = vel;
        break;
    }
}

void romi_panic(void)
{
    uint32_t i, k;
    R.kick.amp = R.sub.amp = R.hat.amp = R.perc.amp = 0.0f;
    for (i = 0; i < 2; i++) {
        R.stab[i].amp = R.click[i].amp = PI[i].amp = NZ[i].amp = 0.0f;
        R.slot_pan[i] = 0.5f;
    }
#if ROMI_SUOMI
    su_panic();
#endif
    for (k = 0; k < ROMI_TRACKS; k++)
        R.mx_g[k] = 1.0f;
    R.duck_env = 0.0f;
    for (i = 0; i < ROMI_TRACKS; i++)
        R.pend[i][0].on = R.pend[i][1].on = R.early[i] = 0;
    for (i = 0; i < DLY_LEN; i++)
        dly_buf[i] = 0;
    for (k = 0; k < 4; k++) {
        for (i = 0; i < COMB_LEN[k]; i++)
            comb_buf[k][i] = 0;
        for (i = 0; i < AP_LEN[k]; i++)
            ap_buf[k][i] = 0;
        R.comb_f[k] = 0.0f;
    }
    R.dly_lp = 0.0f;
}

/* ------------------------------------------------------------- sequencer --- */
static void rt_push(uint8_t b)
{
    uint8_t w = R.rt_w;
    if (!R.prj.clock_out || (uint8_t)((w + 1u) & 15u) == R.rt_r)
        return;
    R.rt[w] = b;
    R.rt_w = (uint8_t)((w + 1u) & 15u);
}

/* MIDI notes out (GLOBAL: MIDI OUT +NOTES): each track on its own channel, 1 to 6, as the sequencer plays it */
static void mo_push(uint32_t pkt)
{
    uint8_t w = R.mo_w;
    if ((uint8_t)((w + 1u) & 31u) == R.mo_r)
        return;
    R.mo[w] = pkt;
    R.mo_w = (uint8_t)((w + 1u) & 31u);
}
static void mo_off(int t)
{
    if (R.mo_on[t]) {
        mo_push(0x08u | (0x80u | (uint32_t)t) << 8 | (uint32_t)(R.mo_on[t] - 1u) << 16);
        R.mo_on[t] = 0;
    }
    R.mo_left[t] = 0;
}
static void mo_note(int t, int note, float vel, int acc, float gate)
{
    int n;
    uint32_t v;
    if (R.prj.clock_out < 2u || PAT->tr[t].mute || (R.solo >= 0 && R.solo != t))
        return;
    mo_off(t);
    n = t == ROMI_KICK ? 36 + note : t == ROMI_HAT ? 42 + note : t == ROMI_SUB ? (int)R.prj.root + 12 + note
      : (int)R.prj.root + 24 + note;    /* (the drums as GM's kick and closed hat, the rest in the key) */
    n = n < 0 ? 0 : n > 127 ? 127 : n;
    v = acc ? 127u : (uint32_t)(vel * 110.0f);
    v = v < 1u ? 1u : v > 127u ? 127u : v;
    mo_push(0x09u | (0x90u | (uint32_t)t) << 8 | (uint32_t)n << 16 | v << 24);
    R.mo_on[t] = (uint8_t)(n + 1);
    R.mo_left[t] = (int32_t)gate;
}

int romi_midi_out_pop(uint32_t *pkt)
{
    uint8_t r = R.mo_r;
    if (r == R.mo_w)
        return 0;
    *pkt = R.mo[r];
    R.mo_r = (uint8_t)((r + 1u) & 31u);
    return 1;
}

int romi_midi_rt_pop(void)
{
    uint8_t r = R.rt_r, b;
    if (r == R.rt_w)
        return -1;
    b = R.rt[r];
    R.rt_r = (uint8_t)((r + 1u) & 15u);
    return b;
}

static float step_samples(void) { return (float)ROMI_SR * 15.0f / (float)R.prj.bpm; }

/* a step's microtiming: its own shift and its track's, together at most half a sixteenth either way (an early
 * step is scheduled one step ahead, and at full swing the short sixteenth is only that long) */
static int eff_shift(const romi_track_t *tr, uint32_t pos)
{
    int v = tr->step[pos].shift + tr->tshift;
    return v < -8 ? -8 : v > 8 ? 8 : v;
}

/* FOLLOW: the transposition the source track's harmony gives at global step g. The harmony is the note of the
 * source's latest set step at or before g in its own loop (wrapping), whether it sounded or not (its chance, a
 * mute): so the harmony is the written one and stays put. Folded to a fifth either way of the base. */
static int harmony(int src, uint32_t g)
{
    const romi_track_t *st = &PAT->tr[src];
    uint32_t len = st->len ? st->len : 1u, pos = g % len, k;
    for (k = 0; k < len; k++) {
        const romi_step_t *sp = &st->step[(pos + len - k) % len];
        if (sp->flags & ROMI_ST_ON) {
            int n = ((sp->note % 12) + 12) % 12;
            return n > 6 ? n - 12 : n;
        }
    }
    return 0;
}

/* one step of a track, to play base samples from now (plus its own shift); dur: that step's length.
 * Returns 1 if the step fired: a muted track's counts too (the sidechain and the LINK page follow it unheard) */
/* a trig condition, for track t's step in global step g: bar A of every B, FILL, PRE, 1ST (and their "not") */
static const uint8_t COND_A[17] = {1, 2, 1, 2, 3, 1, 2, 3, 4, 1, 2, 3, 4, 5, 6, 7, 8};
static const uint8_t COND_B[17] = {2, 2, 3, 3, 3, 4, 4, 4, 4, 8, 8, 8, 8, 8, 8, 8, 8};
static int cond_ok(int t, uint32_t c, uint32_t g)
{
    uint32_t bar = g >> 4;
    int ok;
    if (c == ROMI_COND_PRE || c == ROMI_COND_NPRE)
        return (c == ROMI_COND_PRE) == (R.pre[t] != 0);   /* (does not change PRE) */
    if (c >= 1 && c <= 17)
        ok = bar % COND_B[c - 1] == (uint32_t)(COND_A[c - 1] - 1);
    else if (c == ROMI_COND_FILL || c == ROMI_COND_NFILL)
        ok = (c == ROMI_COND_FILL) == (R.fill != 0);
    else if (c == ROMI_COND_FIRST || c == ROMI_COND_NFIRST)
        ok = (c == ROMI_COND_FIRST) == (bar == 0u);
    else
        return 1;
    R.pre[t] = (uint8_t)ok;
    return ok;
}

/* Play variations: so a groove does not sound the same each time round. At each change of pattern and every four
 * bars (a phrase) each track throws, for each kind of change its genre knows, whether it plays it this phrase: at
 * 30 to 50 %. Nothing is written: the patterns stay as they are, only what is played changes. The first phrase after
 * PLAY plays as written; WORK PROD plays everything as written (for preparing a set).
 *   ROT    the hits shifted by one to three sixteenths (a loop against the four: percussion, clicks, metal)
 *   THIN   off the beat, unaccented hits left out at 35 % (air: hats, stabs, dub)
 *   GHOST  quiet extra hits on empty off-beat sixteenths at 30 % (hats, clicks)
 *   FILL   in the phrase's last bar, extra hits on 13..16 at 50 % (into the next phrase: kicks, toms, claps)
 *   DROP   in the phrase's last bar, the last beat left out (a break before the one)
 *   OCT    a note an octave up (a bass: down from above) at 35 % (bass, acid, stab, 8-bit)
 *   ACC    accents thrown anew at 30 % (the push moves: acid, hats, rumble)
 *   RATCH  a hit doubled within its step at 25 % (hats, snares, claps, clicks: the roll in passing)
 *   STEP   a tone a step of the scale up or down at 25 % (bass lines, chords, melodies: the line answers itself)
 * Each throw at the table's chance and a quarter more (25 % of 40 is 50). */
enum { PV_ROT = 1, PV_THIN = 2, PV_GHOST = 4, PV_FILL = 8, PV_DROP = 16, PV_OCT = 32, PV_ACC = 64, PV_RATCH = 128,
       PV_STEP = 256 };
static const uint8_t PV_P[NGENRE][ROMI_TRACKS][9] = {
    /*      ROT THIN GHOST FILL DROP OCT ACC RATCH STEP */
    {   /* ro:MINImal: minimal and microhouse: things move against the grid, the bass hops, the kick rests */
        { 0,  0,  0,  0, 30,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 35,  0,  0, 30}, { 0, 30, 40,  0,  0,  0,  0, 25,  0},
        {45,  0,  0,  0,  0,  0, 35, 20, 20}, {40, 35,  0,  0,  0, 30,  0,  0, 30}, {45,  0, 30,  0,  0,  0,  0, 30,  0},
    }, {/* suom1saundi: the rolling bass jumps octaves, fills into the phrase, the melody hops */
        { 0,  0,  0, 30, 30,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 40,  0,  0, 35}, { 0,  0, 35,  0,  0,  0, 40, 25,  0},
        {40,  0,  0, 35,  0,  0,  0,  0, 30}, {30,  0,  0,  0,  0, 40,  0,  0, 35}, {40,  0,  0,  0,  0,  0,  0, 20,  0},
    }, {/* FRE3tek: acid with octaves and moving accents, tom fills, the kick breaks */
        { 0,  0,  0, 30, 30,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 45, 40,  0, 30}, { 0, 30, 35,  0,  0,  0,  0, 30,  0},
        {40,  0,  0, 40,  0,  0,  0, 30,  0}, { 0, 40,  0,  0,  0, 35,  0,  0, 30}, {30,  0,  0,  0,  0,  0,  0, 25,  0},
    }, {/* schr4nz: the loop turns against the four, the rumble gallops, the clap rolls in */
        { 0,  0,  0, 30, 35,  0,  0,  0,  0}, { 0, 40,  0,  0,  0,  0, 35,  0, 25}, { 0, 35,  0,  0,  0,  0, 40, 35,  0},
        {50,  0,  0, 40,  0,  0,  0, 30,  0}, { 0,  0, 30, 35,  0,  0,  0, 30,  0}, { 0,  0,  0,  0,  0, 40,  0,  0, 30},
    }, {/* psydub: space: the kick drops out, stabs thin, the percussion drifts, the bass hops */
        { 0,  0,  0,  0, 40,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 35,  0,  0, 30}, { 0, 40,  0,  0,  0,  0, 30, 20,  0},
        {40, 30,  0,  0,  0,  0,  0, 25,  0}, { 0, 45,  0,  0,  0, 30,  0,  0, 35}, {35, 40,  0,  0,  0,  0,  0, 30,  0},
    }, {/* neur0funk: the snare rolls in and ghosts, the reese jumps and pushes, the kick drops before the one */
        { 0,  0,  0, 30, 35,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 40, 35,  0, 35}, { 0, 30, 40,  0,  0,  0,  0, 35,  0},
        { 0,  0, 45, 40,  0,  0,  0, 40,  0}, {30, 40,  0,  0,  0,  0,  0,  0, 30}, {30,  0,  0,  0,  0,  0,  0,  0,  0},
    }, {/* (fr3i: none of its own) */
        {0}, {0}, {0}, {0}, {0}, {0},
    }, {/* dubt3ch: the chord's echo moves, the hats thin and thicken, the rim wanders, the kick stays */
        { 0,  0,  0,  0, 20,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 30,  0,  0, 25}, { 0, 40, 35,  0,  0,  0,  0, 25,  0},
        {45,  0, 30,  0,  0,  0,  0, 30,  0}, {40, 30,  0,  0,  0,  0,  0,  0, 25}, { 0, 40,  0,  0,  0,  0,  0,  0,  0},
    }, {/* el3ctro: the 808 breaks, the bass jumps octaves, the bell turns, the robot speaks now and then */
        { 0,  0,  0, 35, 30,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 45, 35,  0, 35}, { 0, 30,  0,  0,  0,  0, 40, 30,  0},
        {45,  0,  0,  0,  0,  0, 30,  0, 25}, { 0,  0, 30, 35,  0,  0,  0, 30,  0}, {40, 40,  0,  0,  0,  0,  0,  0, 30},
    }, {/* 2st3p: the kick skips, the bass hops, the snare ghosts, the organ moves, the vocal chops */
        { 0,  0,  0,  0, 35,  0,  0,  0,  0}, { 0,  0,  0,  0,  0, 40, 30,  0, 35}, { 0, 30, 40,  0,  0,  0,  0, 35,  0},
        { 0,  0, 40, 30,  0,  0,  0, 30,  0}, {40, 30,  0,  0,  0,  0,  0,  0, 30}, {45,  0,  0,  0,  0,  0,  0, 30, 30},
    },
};

static void pv_roll(void)
{
    int t, k;
    for (t = 0; t < ROMI_TRACKS; t++) {
        R.pv[t] = 0;
        if (R.prj.work)
            continue;                   /* PROD: as written */
        for (k = 0; k < ROMI_STEPS && !(PAT->tr[t].step[k].flags & ROMI_ST_ON); k++)
            ;
        if (k == ROMI_STEPS)
            continue;                   /* an empty track stays empty: no ghosts, no fills out of nothing */
        for (k = 0; k < 9; k++)
            if (xs32(&R.rng) % 100u < PV_P[GS(t)][t][k] * 5u / 4u)
                R.pv[t] |= (uint16_t)(1u << k);
        R.pv_rot[t] = (uint8_t)(1u + xs32(&R.rng) % 3u);
    }
}

/* FILL: what the bar before a pattern is left plays (TIMING's FILL, the pattern's: GENRE, or one of them) */
enum { FL_ROLL = 1, FL_PAUSE = 2, FL_SWEEP = 4, FL_ECHO = 8 };
/* each genre's: ro:MINImal the kick rests and the room opens; suom1saundi rolls and sweeps; FRE3tek and schr4nz roll
 * into a silent kick; psydub and dubt3ch throw everything into the echo; neur0funk the snare roll; el3ctro the clap
 * rolls under a rising sweep; 2st3p the snare rolls, the kick stops */
static const uint8_t FL_GENRE[NGENRE] = {FL_PAUSE | FL_SWEEP, FL_ROLL | FL_SWEEP, FL_ROLL | FL_PAUSE | FL_SWEEP,
                                         FL_ROLL | FL_PAUSE, FL_ECHO | FL_PAUSE, FL_ROLL | FL_PAUSE, FL_ROLL | FL_SWEEP,
                                         FL_ECHO | FL_SWEEP, FL_ROLL | FL_SWEEP, FL_ROLL | FL_PAUSE};
static const uint8_t FL_ONE[ROMI_FILLS] = {0, 0, FL_ROLL, FL_PAUSE, FL_SWEEP, FL_ECHO};
/* the track that rolls: the snare, the clap, else the percussion */
static const uint8_t FL_TRACK[NGENRE] = {ROMI_PERC, ROMI_PERC, ROMI_PERC, ROMI_STAB, ROMI_PERC, ROMI_PERC, ROMI_PERC,
                                         ROMI_PERC, ROMI_STAB, ROMI_PERC};
static int fill_genre(void) { return GS(ROMI_KICK); }
static int track_used(const romi_track_t *tr)
{
    uint32_t i;
    for (i = 0; i < ROMI_STEPS; i++)
        if (tr->step[i].flags & ROMI_ST_ON)
            return 1;
    return 0;
}
static int scale_step(int note, int dir);

static int schedule(int t, uint32_t pos, float base, float dur, uint32_t g, int acc_add)
{
    const romi_track_t *tr = &PAT->tr[t];
    uint32_t len = tr->len ? tr->len : 1u, m = R.pv[t], last = (g & 63u) >= 48u, b = pos & 15u, ghost = 0;
    uint32_t sp = m & PV_ROT ? (pos + len - R.pv_rot[t] % len) % len : pos;   /* the step read (ROT: earlier) */
    uint32_t gb = g & 15u, dens = PP->dens;   /* (the bar's step, for FILL) */
    romi_step_t st = tr->step[sp];
    float drift = (float)R.prj.drift * (1.0f / 127.0f), d, vs = 1.0f;
    int k;
    if ((R.brk & FL_PAUSE) && t == ROMI_KICK && gb >= 12u)
        return 0;                       /* FILL PAUSE: the kick out for the last beat */
    if ((R.brk & FL_ROLL) && t == (int)FL_TRACK[fill_genre()] && gb >= 8u && (gb >= 12u || !(gb & 1u)) &&
        track_used(tr)) {               /* FILL ROLL: eighths, then sixteenths, rising, the last one doubled */
        if (!(st.flags & ROMI_ST_ON))
            st.note = R.pv_note[t];
        st.flags = (uint8_t)(ROMI_ST_ON | (gb >= 14u ? ROMI_ST_ACC : 0u) | (gb == 15u ? 1u : 0u));
        st.cond = 0;
        st.chance = 0;
        vs = 0.55f + 0.45f * (float)(gb - 8u) * (1.0f / 7.0f);
        ghost = 3;
    }
    if (!ghost && !(st.flags & ROMI_ST_ON) && dens > 64u && (pos & 1u) &&
        (t == ROMI_HAT || t == ROMI_PERC || t == ROMI_CLICK) && xs32(&R.rng) % 100u < (dens - 64u) * 40u / 63u &&
        track_used(tr)) {               /* DENSITY up: ghosts on empty off-beat sixteenths */
        ghost = 1;
        st.flags = ROMI_ST_ON;
        st.note = R.pv_note[t];
        st.cond = 0;
        st.chance = 0;
    }
    if (m && !ghost && !(st.flags & ROMI_ST_ON)) {   /* an empty step: a ghost or a fill? */
        if ((m & PV_GHOST) && (pos & 1u) && xs32(&R.rng) % 100u < 30u)
            ghost = 1;                  /* (quiet) */
        else if ((m & PV_FILL) && last && b >= 12u && xs32(&R.rng) % 100u < 50u)
            ghost = 2;
        if (ghost) {
            st.flags = ROMI_ST_ON;
            st.note = R.pv_note[t];
            st.cond = 0;
            st.chance = 0;
        }
    }
    if (!(st.flags & ROMI_ST_ON))
        return 0;
    if (dens < 64u && !ghost && !(st.flags & ROMI_ST_ACC) && !(t == ROMI_KICK && !(pos & 3u)) &&
        xs32(&R.rng) % 64u < 64u - dens)
        return 0;                       /* DENSITY down: quiet hits left out (the kick's quarters stay) */
    if (m && !ghost) {
        if ((m & PV_DROP) && last && b >= 12u)
            return 0;                   /* the break before the one */
        if ((m & PV_THIN) && !(st.flags & ROMI_ST_ACC) && (pos & 3u) && xs32(&R.rng) % 100u < 35u)
            return 0;
        if ((m & PV_OCT) && xs32(&R.rng) % 100u < 35u)
            st.note = (int8_t)(st.note >= 12 ? st.note - 12 : st.note + 12);
        if ((m & PV_ACC) && xs32(&R.rng) % 100u < 30u)
            st.flags ^= ROMI_ST_ACC;
        if ((m & PV_RATCH) && !(st.flags & 3u) && xs32(&R.rng) % 100u < 25u)
            st.flags |= 1u;
        if ((m & PV_STEP) && xs32(&R.rng) % 100u < 25u)
            st.note = (int8_t)scale_step(st.note, xs32(&R.rng) & 1u ? 1 : -1);
    }
    if (!ghost)
        R.pv_note[t] = st.note;
    if (st.cond && !cond_ok(t, st.cond, g))
        return 0;
    if (xs32(&R.rng) % 100u >= ROMI_CHANCE(&st))
        return 0;
    if (tr->mute || (R.solo >= 0 && R.solo != t)) {
        if (t == (int)R.prj.sc_src)     /* the sidechain's source, muted: it still ducks (a ghost kick) */
            R.duck_env = 1.0f;
        return 1;
    }
    k = !R.pend[t][0].on ? 0 : !R.pend[t][1].on ? 1 : 0;
    R.pend[t][k].note = st.note;
    if (tr->follow && tr->follow - 1 != t) {
        int n = st.note + harmony(tr->follow - 1, g);
        R.pend[t][k].note = (int8_t)(n < -48 ? -48 : n > 48 ? 48 : n);
    }
    if (PP->transp != 12u && t != ROMI_KICK && t != ROMI_HAT) {   /* TRANSP: the tones, not the kick, not the hat */
        int n = R.pend[t][k].note + (int)PP->transp - 12;
        R.pend[t][k].note = (int8_t)(n < -48 ? -48 : n > 48 ? 48 : n);
    }
    R.pend[t][k].si = (uint8_t)sp;
    R.pend[t][k].acc = (st.flags & ROMI_ST_ACC) != 0 || acc_add;   /* (an accent source's accent too) */
    R.last_acc[t] = R.pend[t][k].acc;
    R.pend[t][k].vel = (R.pend[t][k].acc ? 1.0f : ghost == 1u ? 0.4f : 0.62f) * (1.0f + brand(&R.rng) * drift * 0.2f) * vs;
    d = base + (float)eff_shift(tr, pos) * step_samples() * (1.0f / 16.0f);
    if (t != ROMI_KICK)                 /* the kick is the grid; the rest may come up to 4 ms late with the drift */
        d += frand(&R.rng) * drift * 0.004f * (float)ROMI_SR;
    R.pend[t][k].delay = d > 0.0f ? (int32_t)d : 0;
    R.pend[t][k].rep = (uint8_t)(ROMI_ST_RATCH(st.flags) - 1u);   /* a ratchet: more hits, evenly within the step */
    R.pend[t][k].gap = (int32_t)(dur / (float)ROMI_ST_RATCH(st.flags));
    R.pend[t][k].on = 1;
    R.hits[t]++;
    return 1;
}

/* where a track of len steps is at global step g: the pattern's LENGTH under 16 starts every track again after it */
static uint32_t tpos(uint32_t g, uint32_t len)
{
    uint32_t pl = PP->len;
    if (!len)
        len = 1u;
    return (pl && pl < 16u ? g % pl : g) % len;
}

static void seq_step(void)
{
    float sw = (float)(PP->swing >= 50u ? PP->swing : R.prj.swing) * 0.01f, s = step_samples();   /* (the pattern's
                                         * own SWING, or the project's) */
    float d_long = s * 2.0f * sw, d_short = s * 2.0f * (1.0f - sw);   /* swing: each pair of 16ths long, short */
    float dur = (R.gstep & 1u) ? d_short : d_long, next = (R.gstep & 1u) ? d_long : d_short;
    uint32_t done = 0;
    int t, pass;
    if ((R.prj.chain || R.prj.order) && R.gstep && (R.gstep & 63u) == 0u && R.pending_pat == 0xFFu) {
        uint32_t np = R.prj.chain >= 3u ? 4u : R.prj.chain + 1u, next = (R.prj.cur_pat + 1u) % np;
        if (R.prj.order == 1u)          /* PLAY A-D: A, B, C, D and round again */
            next = (R.prj.cur_pat + 1u) % ROMI_PATTERNS;
        else if (R.prj.order == 2u)     /* PLAY RANDOM: any other pattern */
            next = (R.prj.cur_pat + 1u + xs32(&R.rng) % (ROMI_PATTERNS - 1u)) % ROMI_PATTERNS;
        if (R.prj.chain == 4u && !R.prj.mode && (R.prj.order ? (R.gstep & 255u) == 0u : next == 0u))
            R.evolve = 1;               /* (the main loop makes B..D anew; with PLAY: every sixteen bars) */
        R.prj.cur_pat = (uint8_t)next;
    }
    if (R.pending_pat != 0xFFu && (R.gstep & 15u) == 0u) {
        R.prj.cur_pat = R.pending_pat;
        R.pending_pat = 0xFFu;
    }
    if (R.gstep == 0u) {                /* PLAY: the first phrase as written */
        for (t = 0; t < ROMI_TRACKS; t++)
            R.pv[t] = 0;
        R.pv_pat = R.prj.cur_pat;
    } else if ((R.gstep & 63u) == 0u || R.pv_pat != R.prj.cur_pat) {   /* a new phrase, another pattern: throw */
        pv_roll();
        R.pv_pat = R.prj.cur_pat;
    }
    {   /* FILL: in the bar before the pattern is left (a chain's or PLAY's turn, or one chosen to come) */
        uint32_t f = PP->fill % ROMI_FILLS, leave = R.pending_pat != 0xFFu ? R.pending_pat != R.prj.cur_pat
                                                   : (R.prj.chain || R.prj.order) && (R.gstep & 63u) >= 48u;
        R.brk = (uint8_t)(leave && R.gstep >= 16u && !R.prj.work ? (f == 1u ? FL_GENRE[fill_genre()] : FL_ONE[f]) : 0u);
        if ((R.gstep & 15u) < 8u)
            R.brk &= (uint8_t)~FL_ECHO;  /* (the echo thrown in the bar's second half only) */
        R.brk_sw = R.brk & FL_SWEEP ? (float)((R.gstep & 15u) + 1u) * (1.0f / 16.0f) : 0.0f;
    }
    if (R.prj.cur_pat != 2u) {
        R.kick_rolled = 0;
    } else if ((R.gstep & 15u) == 12u && !R.kick_rolled) {   /* C: the kick pauses on 13..16? */
        const romi_track_t *kc = &PAT->tr[ROMI_KICK];
        uint32_t i, any = 0;
        for (i = 12; i < 16; i++)
            any |= kc->step[i].flags & ROMI_ST_ON;
        if (kc->len == 16 && !any) {
            R.kick_roll = 1;
            R.kick_rolled = 1;
        }
    }
    for (t = 0; t < ROMI_TRACKS; t++) {
        int k;
        R.hit_prev[t] = R.hit[t];
        R.hit[t] = 0;
        R.pos[t] = (uint8_t)tpos(R.gstep, PAT->tr[t].len);
        for (k = 0; k < 2; k++) {       /* the drift: a slow random walk, pulled back to the middle */
            float d = R.drift[t][k] * 0.985f + brand(&R.rng) * 0.11f;
            R.drift[t][k] = d < -1.0f ? -1.0f : d > 1.0f ? 1.0f : d;
        }
    }
    /* the free tracks first, then those linked to a track already decided; a ring of links never fires */
    for (pass = 0; pass < ROMI_TRACKS; pass++)
        for (t = 0; t < ROMI_TRACKS; t++) {
            const romi_track_t *tr = &PAT->tr[t];
            uint32_t pos = tpos(R.gstep, tr->len), npos = tpos(R.gstep + 1u, tr->len);
            int src = tr->dep_src && tr->dep_src - 1 != t ? tr->dep_src - 1 : -1, open = 1;
            int asrc = tr->acc_src && tr->acc_src - 1 != t ? tr->acc_src - 1 : -1, aadd = 0;
            if (done >> t & 1u)
                continue;
            if (src >= 0) {
                if (tr->dep_mode == 2)
                    open = R.hit_prev[src];
                else if (!(done >> src & 1u))
                    continue;           /* its source is not decided yet: a later pass */
                else
                    open = tr->dep_mode == 1 ? !R.hit[src] : R.hit[src];
            }
            if (asrc >= 0) {                /* its accent source decided first (a ring of them: the last pass) */
                if (done >> asrc & 1u)
                    aadd = R.hacc[asrc];
                else if (pass < ROMI_TRACKS - 1)
                    continue;
            }
            done |= 1u << t;
            /* a step shifted early was scheduled a step ago; the very first step cannot be early, and neither can
             * a linked track's: its source is not known a step ahead */
            if (R.early[t]) {
                R.early[t] = 0;
                R.hit[t] = R.hit_early[t];
            } else if (eff_shift(tr, pos) >= 0 || R.gstep == 0u || src >= 0 || asrc >= 0) {
                R.hit[t] = (uint8_t)(open && schedule(t, pos, 0.0f, dur, R.gstep, aadd));
            }
            R.hacc[t] = (uint8_t)(R.hit[t] && ((tr->step[pos].flags & ROMI_ST_ACC) || aadd));
            if (src < 0 && asrc < 0 && eff_shift(tr, npos) < 0) {
                R.hit_early[t] = (uint8_t)schedule(t, npos, dur, next, R.gstep + 1u, 0);
                R.early[t] = 1;
            }
        }
    for (t = 0; t < ROMI_TRACKS; t++) {  /* MOD RESTART: a hit of the chosen track starts the LFOs again */
        const romi_track_t *tr = &PAT->tr[t];
        if (tr->lfo_rst && R.hit[tr->lfo_rst - 1])
            R.lfo_t0[t] = (float)R.gstep;
    }
    R.clk += dur;
    R.cur_dur = dur;
    R.gstep++;
    R.gstep_ui = R.gstep;
}

static void transport(int start)
{
    if (start) {
        int t;
        for (t = 0; t < ROMI_TRACKS; t++) {
            R.early[t] = R.hit[t] = R.hit_prev[t] = 0;
            R.hits[t] = 0;
            R.lfo_t0[t] = 0.0f;
            R.pre[t] = 0;
        }
        R.gstep = 0;
        R.clk = 0.0f;
        R.songpos = 0.0f;
        R.cur_dur = 0.0f;
        R.mclk = 0.0f;
        R.playing = 1;
        rt_push(0xFA);
    } else if (R.playing) {
        int t;
        R.playing = 0;
        rt_push(0xFC);
        for (t = 0; t < ROMI_TRACKS; t++)
            mo_off(t);                  /* (no note left hanging in the computer) */
    }
}

void romi_midi_transport(int start) { transport(start); }

void romi_midi_note(uint32_t channel, uint32_t note, uint32_t velocity)
{
    int t = -1, n = 0;
    if (channel < ROMI_TRACKS) {
        t = (int)channel;
        n = (int)note - 60;
    } else if (channel == 9u) {
        static const uint8_t MAP[12] = {ROMI_KICK, ROMI_PERC, ROMI_PERC, ROMI_CLICK, 255, 255,
                                        ROMI_HAT, 255, ROMI_HAT, 255, ROMI_HAT, 255};   /* 36 .. 47 */
        if (note >= 36u && note < 48u && MAP[note - 36u] != 255u)
            t = MAP[note - 36u];
        if (note == 46u)
            velocity = 127;             /* the open hat is the accent */
    }
    if (t >= 0)
        trig(t, n < -48 ? -48 : n > 48 ? 48 : n, (float)velocity * (1.0f / 127.0f), velocity > 100u, 0);
}

static void tq_push(int t, int note, int vel)   /* main loop */
{
    uint8_t w = R.tq_w;
    if ((uint8_t)((w + 1u) & 15u) == R.tq_r)
        return;
    R.tq[w][0] = (uint8_t)t;
    R.tq[w][1] = (uint8_t)(note + 64);
    R.tq[w][2] = (uint8_t)vel;
    R.tq_w = (uint8_t)((w + 1u) & 15u);
}

/* ---------------------------------------------------------------- render --- */
static inline float stab_run(int s)
{
    stab_v *V = &R.stab[s];
    float x;
    int k;
    /* stab: a three-note chord of FM pairs through a low-pass that closes with the envelope */
    x = 0.0f;
    if (V->amp > 1e-4f) {
        float ix = V->idx * (0.45f + V->ienv), c;   /* FM stays a little after the attack: overtones, presence */
        for (k = 0; k < 3; k++) {
            V->f[k] += (V->ft[k] - V->f[k]) * V->gc;
            V->ph[k] += V->f[k] * INV_SR;
            if (V->ph[k] >= 1.0f) V->ph[k] -= 1.0f;
            x += fsin(V->ph[k] + fsin(V->ph[k]) * ix);
        }
        c = V->cf + 0.5f * V->ienv;     /* the filter falls with the envelope to where BRIGHT keeps it (the presence) */
        V->lp += (x * (1.0f / 3.0f) - V->lp) * c;
        V->hp += (V->lp - V->hp) * 0.02f;   /* and below 140 Hz out: that is the sub's and the kick's room */
        x = (V->lp - V->hp) * V->amp * V->vel;
        V->ienv *= V->ic;
        V->amp *= V->ac;
    }
    return x;
}

static inline float click_run(int s)
{
    click_v *V = &R.click[s];
    float x;
    /* click (both styles: suom1saundi plays ro:MINImal's): a grain of noise through a resonant band-pass,
     * somewhere in the stereo field */
    x = 0.0f;
    if (V->amp > 1e-4f) {
        float nz = brand(&R.rng) * V->amp, hp;
        V->lp += V->fc * V->bp;
        hp = nz - V->lp - V->q * V->bp;
        V->bp += V->fc * hp;
        x = V->bp * V->vel * (0.4f + 0.6f * V->q);
        V->amp *= V->ac;
    } else {
        V->lp = V->bp = 0.0f;
    }
    return x;
}

/* ---- SLICE: hat, percussion, stab and click cut up after their sound (FX three times) ----
 * GATE     the track's sound opened and shut on a grid from its hit: 1/32 to 1/128; RANDOM 0 alternates, more
 *          shuts slices at random. No memory.
 * STUTTER  the hit's first slice (1/16 to 1/128) recorded, then played again and again until the next hit, each
 *          time fainter; RANDOM turns some round, an octave up, or silent.
 * GRAIN    granular light: the track's last 186 ms always recorded; two grains, half a grain apart, play pieces of
 *          it (10 to 90 ms, a soft window), each from somewhere else; RANDOM spreads where, an octave up or down,
 *          backwards.
 * MIX dry to sliced. Kick and sub are never sliced (the grid and the pump). GRAIN is the first to go should the
 * FM-1 run short of time (about 40 instructions a sample a track). */
#define SL_FIRST ROMI_HAT
#define SL_N (ROMI_TRACKS - SL_FIRST)
#define SL_LEN 8192u                    /* 186 ms a track, int16 */
#define SL_GRAINS_MAX 2                 /* GRAIN on two tracks at most (each about 170 instructions a sample) */
static int16_t sl_buf[SL_N][SL_LEN] POOL;
static struct {
    uint32_t w, cnt, start, gc, sc, sn, sp;   /* gc: the grains' clock (grain 1 half a grain after grain 0);
                                         * sc: samples to GATE's next slice, sn: its number; sp: STUTTER's place */
    uint32_t L;                         /* this block's slice or grain length */
    float invL;
    uint8_t rate, rnd, mix;             /* this block's RATE, RANDOM and MIX: the knobs and SLICE's LFO */
    float g, gt, gain;
    int dir, oct, mute;
    struct { uint32_t pos; int32_t inc; } gr[2];   /* (16.16 fixed point: the buffer's place, the step) */
    uint32_t quiet;                     /* samples the track has been silent: a silent buffer is not read */
} SL[SL_N];
static const uint8_t SL_GATE_DIV[5] = {2, 3, 4, 6, 8};      /* slices a step: 1/32, 1/48, 1/64, 1/96, 1/128 */
static const uint8_t SL_STUT_DIV[6] = {1, 2, 3, 4, 6, 8};   /* 1/16 .. 1/128 */
static uint32_t sl_len(const romi_track_t *tr, uint32_t rate, float slen)   /* a slice's or grain's length */
{
    float l;
    if (tr->sl_mode == 1)
        l = slen / (float)SL_GATE_DIV[rate * 5 / 128];
    else if (tr->sl_mode == 2)
        l = slen / (float)SL_STUT_DIV[rate * 6 / 128];
    else
        l = 4000.0f * fexp2(-(float)rate * (3.32f / 127.0f));   /* 90 ms .. 9 ms */
    return l < 64.0f ? 64u : l > (float)(SL_LEN / 2u - 8u) ? SL_LEN / 2u - 8u : (uint32_t)l;
}
static void slice_hit(int t)            /* the track hit: its slices start over */
{
    if (t >= SL_FIRST) {
        int k = t - SL_FIRST;
        SL[k].cnt = 0;
        SL[k].start = SL[k].w;
        SL[k].gt = 1.0f;
        SL[k].gain = 1.0f;
        SL[k].sc = SL[k].L;
        SL[k].sn = 0;
        SL[k].sp = 0;
    }
}
static inline float sl_read(int k, uint32_t pos)   /* the buffer at a place in 16.16 fixed point */
{
    uint32_t i = pos >> 16 & (SL_LEN - 1u), j = (i + 1u) & (SL_LEN - 1u);
    int32_t a = sl_buf[k][i], d = (int32_t)sl_buf[k][j] - a;
    return ((float)a + (float)d * (float)(pos & 65535u) * (1.0f / 65536.0f)) * (1.0f / 16384.0f);
}
static void slice_block(float slen)    /* a block's lengths: no divisions sample by sample */
{
    int k;
    for (k = 0; k < SL_N; k++) {
        const romi_track_t *tr = &PAT->tr[SL_FIRST + k];
        if (tr->sl_mode) {
            float o = tr->slfo.depth ? (float)tr->slfo.depth * 2.0f * lfo_wave(&tr->slfo, SL_FIRST + k, 2) : 0.0f;
            SL[k].rate = (uint8_t)lim127((float)tr->sl_rate + (tr->slfo.target == 0 ? o : 0.0f));
            SL[k].rnd = (uint8_t)lim127((float)tr->sl_rand + (tr->slfo.target == 1 ? o : 0.0f));
            SL[k].mix = (uint8_t)lim127((float)tr->sl_mix + (tr->slfo.target == 2 ? o : 0.0f));
            SL[k].L = sl_len(tr, SL[k].rate, slen);
            SL[k].invL = 1.0f / (float)SL[k].L;
            if (SL[k].gc >= SL[k].L)
                SL[k].gc = 0;
            if (SL[k].sp >= SL[k].L)
                SL[k].sp = 0;
            if (SL[k].sc > SL[k].L)
                SL[k].sc = SL[k].L;
        }
    }
}
static float slice_run(int t, float x)
{
    const romi_track_t *tr = &PAT->tr[t];
    int k = t - SL_FIRST;
    float r = (float)SL[k].rnd * (1.0f / 127.0f), mix = (float)SL[k].mix * (1.0f / 127.0f), y = 0.0f;
    uint32_t L = SL[k].L;
    SL[k].quiet = x > 1e-5f || x < -1e-5f ? 0u : SL[k].quiet + (SL[k].quiet < SL_LEN);
    if (tr->sl_mode >= 2 && (tr->sl_mode == 3 || SL[k].cnt < L)) {   /* (STUTTER: only its first slice) */
        float c = x * 16384.0f;
        sl_buf[k][SL[k].w] = (int16_t)(c > 32767.0f ? 32767.0f : c < -32768.0f ? -32768.0f : c);
        SL[k].w = (SL[k].w + 1u) & (SL_LEN - 1u);
    }
    if (tr->sl_mode == 1) {             /* GATE */
        if (SL[k].sc-- <= 1u) {         /* the next slice: open or shut */
            SL[k].sc = L;
            SL[k].sn++;
            if (r <= 0.0f)
                SL[k].gt = SL[k].sn & 1u ? 0.0f : 1.0f;
            else
                SL[k].gt = frand(&R.rng) < r * 0.8f ? 0.0f : 1.0f;
        }
        SL[k].g += (SL[k].gt - SL[k].g) * 0.05f;   /* (half a millisecond: no click) */
        y = x * SL[k].g;
    } else if (tr->sl_mode == 2) {      /* STUTTER */
        if (SL[k].cnt < L) {
            y = x;
        } else {
            uint32_t p = SL[k].sp, q, e;
            if (++SL[k].sp >= L)
                SL[k].sp = 0;
            if (p == 0u) {              /* a repeat begins */
                SL[k].dir = frand(&R.rng) < r * 0.5f ? -1 : 1;
                SL[k].oct = frand(&R.rng) < r * 0.3f ? 2 : 1;
                SL[k].mute = frand(&R.rng) < r * 0.2f;
                SL[k].gain *= 0.88f;
            }
            q = p * (uint32_t)SL[k].oct;
            if (q >= L)
                q -= L;
            if (SL[k].dir < 0)
                q = L - 1u - q;
            e = p < 32u ? p : L - p < 32u ? L - p : 32u;   /* soft edges */
            y = SL[k].mute ? 0.0f : sl_read(k, ((SL[k].start + q) & (SL_LEN - 1u)) << 16) * SL[k].gain * (float)e * (1.0f / 32.0f);
        }
    } else if (SL[k].quiet < SL_LEN) {  /* GRAIN (not while the whole buffer is silence) */
        int gi;
        for (gi = 0; gi < 2; gi++) {
            uint32_t age = SL[k].gc + (gi ? L / 2u : 0u);
            if (age >= L)
                age -= L;
            float tt;
            if (age == 0u) {            /* a new grain: where, how fast, which way */
                int32_t inc = 1 << 16;          /* (fixed point: shifts, not hex, for the address check) */
                uint32_t off;
                if (frand(&R.rng) < r * 0.5f)
                    inc = frand(&R.rng) < 0.5f ? 2 << 16 : 1 << 15;
                if (frand(&R.rng) < r * 0.3f)
                    inc = -inc;
                off = 2u * L + 4u + (uint32_t)(frand(&R.rng) * r * (float)(SL_LEN - 4u * L - 8u));
                SL[k].gr[gi].pos = ((SL[k].w - off) & (SL_LEN - 1u)) << 16;
                SL[k].gr[gi].inc = inc;
            }
            tt = (float)age * SL[k].invL;
            y += sl_read(k, SL[k].gr[gi].pos) * 4.0f * tt * (1.0f - tt);
            SL[k].gr[gi].pos = (SL[k].gr[gi].pos + (uint32_t)SL[k].gr[gi].inc) & ((SL_LEN << 16) - 1u);
        }
        if (++SL[k].gc >= L)
            SL[k].gc = 0;
        y *= 0.75f;
    }
    SL[k].cnt++;
    return x * (1.0f - mix) + y * mix;
}

/* ---- the master: BEAT REPEAT, BASS, FILTER ----
 * BEAT REPEAT (SEL held + white key 1..4): from the press the master is recorded for a beat, an eighth, a sixteenth
 * or a thirty-second, then that piece loops until the key is let go; 4 ms crossfades in and out.
 * BASS: a low shelf, the sum below about 100 Hz added again (up to about +9 dB). FILTER: a resonant state-variable
 * filter a side, low-pass below the knob's middle, high-pass above, off around it. A few dozen instructions a
 * sample together; the repeat's buffer (a beat at 90 BPM, stereo) in the pool. */
#define BR_MAX 29440u
static int16_t br_buf[2][BR_MAX] POOL;
static const float BR_DIV[4] = {4.0f, 2.0f, 1.0f, 0.5f};   /* steps: a beat, an eighth, a sixteenth, a 32nd */
static inline int16_t br_s(float x)
{
    x *= 16384.0f;
    return (int16_t)(x > 32767.0f ? 32767.0f : x < -32768.0f ? -32768.0f : x);
}
static void master_block(float slen, uint32_t nfr, float *mf, float *mq, int *mode)
{
    int8_t rq = R.br_req;
    if (rq != R.br_on) {                /* a new repeat (or none): start recording it */
        if (rq >= 0) {
            float l = slen * BR_DIV[rq & 3];
            R.br_len = l > (float)BR_MAX ? BR_MAX : l < 64.0f ? 64u : (uint32_t)l;
            R.br_pos = 0;
        }
        R.br_on = rq;
    }
    *mode = 0;
    if (R.pfx & 2u || R.sw_a > 0.001f) {   /* SWEEP: a low-pass closing to 150 Hz over two bars while held, resonant;
                                         * let go, it opens in a moment */
        float fc, step = (float)nfr / (slen * 32.0f);
        R.sw_a = R.pfx & 2u ? (R.sw_a + step > 1.0f ? 1.0f : R.sw_a + step) : R.sw_a * 0.8f;
        fc = 18000.0f * fexp2(-R.sw_a * 6.9f);
        *mf = 2.0f * fsin(fc * 0.5f * INV_SR);
        if (*mf > 0.95f)
            *mf = 0.95f;
        *mq = 1.2f - R.sw_a * 0.9f;
        *mode = 1;
        return;
    }
    R.brk_swa += (R.brk_sw - R.brk_swa) * (R.brk_sw > R.brk_swa ? 0.05f : 0.3f);
    if (R.brk_swa > 0.01f) {            /* FILL SWEEP: a high-pass rising over the bar to about 2.5 kHz, resonant */
        float fc = 20.0f * fexp2(R.brk_swa * 7.0f);
        *mf = 2.0f * fsin(fc * 0.5f * INV_SR);
        *mq = 0.7f;
        *mode = 2;
        return;
    }
    if (R.prj.filter < 62 || R.prj.filter > 66) {
        float fc, a;
        if (R.prj.filter < 64) {        /* low-pass: 18 kHz at the middle down to about 50 Hz */
            a = (float)(64 - R.prj.filter) * (1.0f / 64.0f);
            fc = 18000.0f * fexp2(-a * 8.5f);
            *mode = 1;
        } else {                        /* high-pass: 20 Hz up to about 8 kHz */
            a = (float)(R.prj.filter - 64) * (1.0f / 63.0f);
            fc = 20.0f * fexp2(a * 8.6f);
            *mode = 2;
        }
        *mf = 2.0f * fsin(fc * 0.5f * INV_SR);
        if (*mf > 0.95f)
            *mf = 0.95f;
        *mq = 1.2f - a * 0.6f;          /* a little more resonance as it closes */
    }
}
static inline void master_run(float *l, float *r, float mf, float mq, int mode)
{
    float in[2] = {*l, *r};
    int c;
    if (R.prj.bass) {                   /* BASS: the lows once more */
        float g = (float)R.prj.bass * (1.8f / 127.0f);
        for (c = 0; c < 2; c++) {
            R.mb_lp[c] += (in[c] - R.mb_lp[c]) * 0.0142f;   /* about 100 Hz */
            in[c] += R.mb_lp[c] * g;
        }
    }
    if (R.prj.air) {                    /* AIR: what is over about 2.5 kHz once more, up to +6 dB */
        float g = (float)R.prj.air * (1.0f / 127.0f);
        for (c = 0; c < 2; c++) {
            R.ma_lp[c] += (in[c] - R.ma_lp[c]) * 0.30f;
            in[c] += (in[c] - R.ma_lp[c]) * g;
        }
    }
    if (mode)                           /* FILTER */
        for (c = 0; c < 2; c++) {
            float hp;
            R.mf_low[c] += mf * R.mf_band[c];
            hp = in[c] - R.mf_low[c] - mq * R.mf_band[c];
            R.mf_band[c] += mf * hp;
            in[c] = mode == 1 ? R.mf_low[c] : hp;
        }
    if (R.br_on >= 0 || R.br_x > 0.0f) {   /* BEAT REPEAT */
        float rl = 0.0f, rr = 0.0f;
        if (R.br_on >= 0) {
            uint32_t p = R.br_pos;
            if (p < R.br_len) {         /* the first time through: recorded, heard as it is */
                br_buf[0][p] = br_s(in[0]);
                br_buf[1][p] = br_s(in[1]);
                rl = in[0];
                rr = in[1];
            } else {                    /* then looped, softly at the seam */
                uint32_t q = (p - R.br_len) % R.br_len, e = q < 64u ? q : R.br_len - q < 64u ? R.br_len - q : 64u;
                float w = (float)(e + 1u) * (1.0f / 65.0f);
                rl = (float)br_buf[0][q] * (1.0f / 16384.0f) * w;
                rr = (float)br_buf[1][q] * (1.0f / 16384.0f) * w;
            }
            R.br_pos = p + 1u < 0x7FFFFFFFu ? p + 1u : R.br_len;
            R.br_x += (1.0f - R.br_x) * 0.02f;
        } else {
            R.br_x -= R.br_x * 0.02f + 1e-4f;
            if (R.br_x < 0.0f)
                R.br_x = 0.0f;
        }
        in[0] += (rl - in[0]) * R.br_x;
        in[1] += (rr - in[1]) * R.br_x;
    }
    *l = in[0];
    *r = in[1];
}

/* GLO held: the sound of the change. The tube's beep as the picture collapses (both ways); to suom1saundi then, in
 * step with the UFO: a falling, trilling square as it comes down, four notes as it lands, a rising sweep as the
 * screen zooms, the bang: noise and a low square, dying away. A square at a quarter duty, as a sound chip */
#define JG_S(t) ((uint32_t)((t) * (float)ROMI_SR))
#define JG_UFO 0.462f                   /* the UFO starts after the collapse: 14 frames */
#define JG_LONG(m) ((m) == 1u || ((m) >= 5u && ((m) & 1u)))   /* the shows with a sound of their own */
/* psydub's bowl: a struck bowl, partials at 1, 2.76, 5.4, 8.9 times 196 Hz, each dying at its own rate; t seconds since the strike */
static float psy_bowl(float t)
{
    static const float R_[4] = {1.0f, 2.76f, 5.4f, 8.93f}, A_[4] = {1.0f, 0.5f, 0.28f, 0.14f}, D_[4] = {1.6f, 2.6f, 4.0f, 6.0f};
    float o = 0.0f, ph;
    int k;
    if (t < 0.0f)
        return 0.0f;
    for (k = 0; k < 4; k++) {
        ph = 196.0f * R_[k] * t;
        ph -= (float)(int)ph;
        o += fsin(ph) * A_[k] * fexp2(-t * D_[k] * 1.4427f);
    }
    return o * (t < 0.004f ? t * 250.0f : 1.0f);
}
static float jingle(void)
{
    static const float ARP[4] = {659.3f, 784.0f, 1046.5f, 1318.5f};
    float t, f, a, o;
    uint32_t n;
    if (R.jg_want) {                    /* (4: the UFO at power-on, without the tube) */
        int pw = R.jg_want == 4u || (R.jg_want >= 6u && !(R.jg_want & 1u));   /* at power-on: no collapse first */
        R.jg_n = R.jg_want == 3u ? 0u : pw ? JG_S(JG_UFO) + 1u : 1u;
        R.jg_mode = R.jg_want == 4u ? 1u : pw ? R.jg_want - 1u : R.jg_want;   /* (13: fr3i; 15 dubt3ch, 17 el3ctro,
                                         * 19 2st3p; one more each at power-on) */   /* (11: neur0funk's reese and break, 12 at power-on) */
                                        /* (5: FRE3tek's kicks, 6 at power-on; 7: schr4nz's breath and press, 8) */
        R.jg_want = 0;
        R.jg_ph = 0.0f;
    }
    if (!R.jg_n)
        return 0.0f;
    n = R.jg_n++;
    if (n < JG_S(0.09f)) {              /* the beep */
        f = 1500.0f;
        a = 0.12f * (1.0f - (float)n * (1.0f / (0.09f * (float)ROMI_SR)));
    } else if (n >= JG_S(0.30f) && n < JG_S(0.38f)) {   /* the music gone: a smack, the tube's last breath */
        float u = (float)(n - JG_S(0.30f)) * (1.0f / (0.08f * (float)ROMI_SR)), d = 1.0f - u;
        R.jg_ph += (40.0f + 260.0f * d * d * d) * (1.0f / (float)ROMI_SR);   /* a thump falling fast */
        o = fsin(R.jg_ph) * 0.55f * d * d;
        if (u < 0.1f)                   /* and the wet click at its front */
            o += (float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f) * 0.35f * (1.0f - u * 10.0f);
        return o;
    } else if (!JG_LONG(R.jg_mode) || n < JG_S(JG_UFO)) {
        if (!JG_LONG(R.jg_mode) && n >= JG_S(0.38f))
            R.jg_n = 0;
        if (n == JG_S(0.30f) - 1u)
            R.jg_ph = 0.0f;
        return 0.0f;
    } else if (R.jg_mode == 15u) {     /* dubt3ch: the drop, then one minor-seventh chord, and its echo: a dotted
                                         * eighth at 120, six times, each quieter and darker */
        static const float CH[4] = {220.0f, 261.6f, 329.6f, 392.0f};
        uint32_t k, i;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        o = 0.0f;
        if (t < 0.26f) {                /* the drop: a falling blip */
            float u = t - 0.20f;
            if (u > 0.0f) {
                R.jg_ph += (1800.0f - u * 14000.0f) * (1.0f / (float)ROMI_SR);
                R.jg_ph -= (float)(int)R.jg_ph;
                o = fsin(R.jg_ph) * fexp2(-u * 60.0f) * 0.12f;
            }
            return o;
        }
        for (k = 0; k < 7u; k++) {
            float u = t - 0.26f - (float)k * 0.375f, g = 1.0f, e;
            if (u < 0.0f || u > 0.6f)
                continue;
            for (i = 0; i < k; i++)
                g *= 0.58f;
            e = (u < 0.006f ? u * 166.0f : 1.0f) * fexp2(-u * 7.0f) * g;
            for (i = 0; i < 4u; i++) {  /* (the higher notes fade first: darker each echo) */
                float ph = CH[i] * u, w = i ? 1.0f / (1.0f + (float)(k * i) * 0.6f) : 1.0f;
                ph -= (float)(int)ph;
                o += fsin(ph) * w * e;
            }
        }
        if (t > 3.0f)
            R.jg_n = 0;
        return o * 0.06f;
    } else if (R.jg_mode == 17u) {     /* el3ctro: an 808 cowbell in the electro rhythm, a zap down, the robot's beeps */
        static const float BT[3] = {0.0f, 0.19f, 0.57f}, RB[3] = {880.0f, 660.0f, 990.0f};
        uint32_t k;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        o = 0.0f;
        for (k = 0; k < 3u; k++) {
            float u = t - BT[k];
            if (u >= 0.0f && u < 0.35f) {
                float a = 540.0f * u, b = 800.0f * u;
                a -= (float)(int)a;
                b -= (float)(int)b;
                o += ((a < 0.5f ? 1.0f : -1.0f) + (b < 0.5f ? 1.0f : -1.0f)) * fexp2(-u * 16.0f) * 0.35f;
            }
        }
        if (t >= 0.75f && t < 0.97f) {  /* the zap */
            float u = (t - 0.75f) * (1.0f / 0.22f);
            R.jg_ph += 2500.0f * fexp2(-u * 5.0f) * (1.0f / (float)ROMI_SR);
            R.jg_ph -= (float)(int)R.jg_ph;
            o += fsin(R.jg_ph) * (1.0f - u) * 0.6f;
        }
        for (k = 0; k < 3u; k++) {      /* the robot */
            float u = t - 1.0f - (float)k * 0.12f, ph;
            if (u >= 0.0f && u < (k == 2u ? 0.14f : 0.08f)) {
                ph = RB[k] * u;
                ph -= (float)(int)ph;
                o += (ph < 0.5f ? 0.4f : -0.4f);
            }
        }
        if (t > 1.5f)
            R.jg_n = 0;
        return o * 0.14f;
    } else if (R.jg_mode == 19u) {     /* 2st3p: a pirate radio tuned through its static and a whistle, a rewind (the
                                         * wheel up), then the two-step: a kick, a clap, the kick on the "and" */
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        o = 0.0f;
        if (t < 1.0f) {
            float nz = (float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f), ph;
            R.jg_lp += (nz - R.jg_lp) * 0.35f;
            ph = (2000.0f - t * 800.0f + fsin(t * 7.0f) * 90.0f) * t;
            ph -= (float)(int)ph;
            o = (R.jg_lp * (1.0f - t * 0.7f) * 0.5f + fsin(ph) * 0.12f) * (t < 0.1f ? t * 10.0f : 1.0f);
        } else if (t < 1.35f) {         /* the wheel up */
            float u = (t - 1.0f) * (1.0f / 0.35f);
            R.jg_ph += 700.0f * fexp2(-u * 3.5f) * (1.0f / (float)ROMI_SR);
            R.jg_ph -= (float)(int)R.jg_ph;
            o = (2.0f * R.jg_ph - 1.0f) * (1.0f - u) * 0.5f;
        } else if (t < 2.0f) {
            static const float KT[2] = {1.40f, 1.74f};
            uint32_t k;
            for (k = 0; k < 2u; k++) {
                float u = t - KT[k];
                if (u >= 0.0f && u < 0.25f) {
                    float ph = (52.0f * u + 1.4f * (1.0f - fexp2(-u * 40.0f)));
                    ph -= (float)(int)ph;
                    o += fsin(ph) * fexp2(-u * 12.0f) * 0.9f;
                }
            }
            if (t >= 1.57f && t < 1.75f) {
                float u = t - 1.57f;
                o += (float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f) * fexp2(-u * 30.0f) *
                     (u < 0.01f || (u > 0.012f && u < 0.02f) || u > 0.022f ? 0.6f : 0.1f);
            }
        } else {
            R.jg_n = 0;
        }
        return o * 0.16f;
    } else if (R.jg_mode == 13u) {     /* fr3i: six blips as the six lanes come in, each its genre's colour of sound
                                         * (square, pulse, saw, a buzz, a sine, a detuned saw), rising through a minor
                                         * ninth chord; at the name all six at once, dying away */
        static const float FN[6] = {261.6f, 311.1f, 392.0f, 466.2f, 587.3f, 698.5f};
        uint32_t k;
        float u, e;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        if (t < 0.80f) {                /* the lanes: a blip each 0.13 s */
            k = (uint32_t)(t * (1.0f / 0.133f));
            if (k > 5u)
                return 0.0f;
            u = t - (float)k * 0.133f;
            e = u < 0.004f ? u * 250.0f : fexp2(-u * 30.0f);
            R.jg_ph += FN[k] * (1.0f / (float)ROMI_SR);
            R.jg_ph -= (float)(int)R.jg_ph;
            switch (k) {
            case 0: o = R.jg_ph < 0.5f ? 1.0f : -1.0f; break;
            case 1: o = R.jg_ph < 0.2f ? 1.0f : -1.0f; break;
            case 2: o = 2.0f * R.jg_ph - 1.0f; break;
            case 3: o = clip1(fsin(R.jg_ph) * 6.0f); break;
            case 4: o = fsin(R.jg_ph); break;
            default: o = 2.0f * R.jg_ph - 1.0f + (2.0f * (R.jg_ph * 1.01f - (float)(int)(R.jg_ph * 1.01f)) - 1.0f); o *= 0.5f; break;
            }
            return o * e * 0.14f;
        }
        if (t < 1.19f)
            return 0.0f;
        if (t < 2.4f) {                 /* the name: the chord, all six, dying */
            u = t - 1.19f;
            e = (u < 0.003f ? u * 333.0f : 1.0f) * fexp2(-u * 3.2f);
            o = 0.0f;
            for (k = 0; k < 6u; k++) {
                float ph = FN[k] * 0.5f * u;
                ph -= (float)(int)ph;
                o += k & 1u ? 2.0f * ph - 1.0f : (ph < 0.5f ? 0.7f : -0.7f);
            }
            if (u < 0.05f)
                o += (float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f) * 2.0f * (1.0f - u * 20.0f);
            return o * e * 0.05f;
        }
        R.jg_n = 0;
        return 0.0f;
    } else if (R.jg_mode == 11u) {     /* neur0funk: a reese rises out of nothing (two saws a few cents apart, the
                                         * filter opening, stuttering at 1/32 as the picture glitches), then at the
                                         * name a kick and a snare at 174, and the reese torn off */
        float u, s1, s2;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        if (t >= 2.4f) {
            R.jg_n = 0;
            return 0.0f;
        }
        o = 0.0f;
        if (t < 1.45f) {
            R.jg_ph += 87.3f * (1.0f / (float)ROMI_SR);
            R.jg_ph2 += 87.3f * 1.012f * (1.0f / (float)ROMI_SR);
            R.jg_ph -= (float)(int)R.jg_ph;
            R.jg_ph2 -= (float)(int)R.jg_ph2;
            s1 = 2.0f * R.jg_ph - 1.0f;
            s2 = 2.0f * R.jg_ph2 - 1.0f;
            R.jg_lp += ((s1 + s2) * 0.5f - R.jg_lp) * (0.01f + 0.25f * t * t);   /* the filter opens */
            u = clip1(R.jg_lp * (1.0f + 3.0f * t)) * 0.34f * (t < 0.3f ? t * 3.33f : 1.0f);
            if (t > 0.8f && ((n >> 9) & 1u))   /* the stutter (512 samples: about a 1/32 at 174) */
                u *= 0.15f;
            o += u;
        }
        if (t >= 1.45f && t < 2.3f) {   /* the drop: kick at 1.45, snare at 1.795 (a beat at 174) */
            u = t - 1.45f;
            R.jg_ph += (48.0f + 180.0f * fexp2(-u * 70.0f)) * (1.0f / (float)ROMI_SR);
            R.jg_ph -= (float)(int)R.jg_ph;
            o += clip1(fsin(R.jg_ph) * 2.5f) * 0.45f * fexp2(-u * 9.0f);
            if (t >= 1.795f) {
                float v = t - 1.795f;
                R.jg_ph2 += (210.0f + 120.0f * fexp2(-v * 60.0f)) * (1.0f / (float)ROMI_SR);
                R.jg_ph2 -= (float)(int)R.jg_ph2;
                o += (fsin(R.jg_ph2) * 0.3f + (float)((int32_t)xs32(&R.jg_rng) >> 16) * (1.0f / 32768.0f) * 0.35f)
                     * fexp2(-v * 16.0f);
            }
        }
        return o;
    } else if (R.jg_mode == 9u) {      /* psydub: a bowl struck, its dub echo (a dotted eighth at 100: 0.45 s, each
                                         * repeat fainter), under it a round kick that falls to a thud */
        float u;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        if (t >= 3.0f) {
            R.jg_n = 0;
            return 0.0f;
        }
        o = (psy_bowl(t - 0.12f) + 0.55f * psy_bowl(t - 0.57f) + 0.30f * psy_bowl(t - 1.02f) + 0.16f * psy_bowl(t - 1.47f)) * 0.26f;
        if (t < 0.5f) {
            u = t;
            R.jg_ph += (46.0f + 110.0f * fexp2(-u * 38.0f)) * (1.0f / (float)ROMI_SR);
            if (R.jg_ph >= 1.0f)
                R.jg_ph -= 1.0f;
            o += fsin(R.jg_ph) * 0.42f * fexp2(-u * 9.0f);
        }
        return o;
    } else if (R.jg_mode == 7u) {      /* schr4nz: the gas mask breathes in and out (noise, low-passed, swelling), four
                                         * ground kicks at 150, the last one the press as the name comes down */
        float u, e, br;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        if (t >= 2.0f) {
            R.jg_n = 0;
            return 0.0f;
        }
        o = 0.0f;
        if (t < 1.45f) {                /* the breath: in (0..0.7 s), out (0.7..1.4 s), through the filter */
            br = fsin(t * (1.0f / 1.4f));   /* (a half sine each way) */
            br = br * br;
            R.jg_lp += ((float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f) - R.jg_lp) * (t < 0.7f ? 0.08f : 0.18f);
            o += R.jg_lp * 0.5f * br;
        }
        if (t >= 0.2f && t < 1.8f) {
            u = t - 0.2f - (float)(int)((t - 0.2f) * 2.5f) * 0.4f;   /* the time in the beat */
            e = fexp2(-u * 14.0f);
            R.jg_ph += (50.0f + 260.0f * fexp2(-u * 60.0f)) * (1.0f / (float)ROMI_SR);
            if (R.jg_ph >= 1.0f)
                R.jg_ph -= 1.0f;
            if (t < 1.75f)
                o += clip1(fsin(R.jg_ph) * 5.0f) * 0.42f * e;
        }
        if (t >= 1.4f && t < 1.9f) {    /* the press: a crushed bang */
            u = 1.0f - (t - 1.4f) * 2.0f;
            o += (float)((int32_t)xs32(&R.jg_rng) >> 26) * (1.0f / 32.0f) * 0.4f * u * u;
        }
        return o;
    } else if (R.jg_mode == 5u) {      /* FRE3tek: four tekno kicks at 180, the last one with the name's slam */
        float u, e;
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        if (t >= 1.6f) {
            R.jg_n = 0;
            return 0.0f;
        }
        o = 0.0f;
        if (t < 1.3333f) {
            u = t - (float)(int)(t * 3.0f) * (1.0f / 3.0f);   /* the time in the beat */
            e = fexp2(-u * 10.0f);
            R.jg_ph += (45.0f + 300.0f * fexp2(-u * 50.0f)) * (1.0f / (float)ROMI_SR);
            if (R.jg_ph >= 1.0f)
                R.jg_ph -= 1.0f;
            o = clip1(fsin(R.jg_ph) * 2.5f) * 0.45f * e;
        }
        if (t >= 1.0f && t < 1.4f) {    /* the slam */
            u = 1.0f - (t - 1.0f) * 2.5f;
            o += (float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f) * 0.35f * u * u;
        }
        return o;
    } else {
        n -= JG_S(JG_UFO);
        t = (float)n * (1.0f / (float)ROMI_SR);
        if (n < JG_S(1.2f)) {           /* coming down: 1 kHz to 500 Hz, a 21 Hz trill */
            f = (1000.0f - 420.0f * t) * ((n >> 11 & 1u) ? 1.06f : 1.0f);
            a = 0.10f;
        } else if (n < JG_S(1.64f)) {   /* landed: E G C E */
            uint32_t k = (n - JG_S(1.2f)) / JG_S(0.11f);
            f = ARP[k > 3u ? 3u : k];
            a = 0.16f;
        } else if (n < JG_S(2.2f)) {    /* the zoom: up and up */
            float u = (t - 1.64f) * (1.0f / 0.56f);
            f = 200.0f + 2200.0f * u * u;
            a = 0.08f;
        } else if (n < JG_S(2.8f)) {    /* the bang */
            float u = 1.0f - (t - 2.2f) * (1.0f / 0.6f);
            R.jg_ph += 55.0f * (1.0f / (float)ROMI_SR);
            if (R.jg_ph >= 1.0f)
                R.jg_ph -= 1.0f;
            o = (float)(int32_t)xs32(&R.jg_rng) * (1.0f / 2147483648.0f);
            return (o * 0.5f + (R.jg_ph < 0.5f ? 0.3f : -0.3f)) * u * u;
        } else {
            R.jg_n = 0;
            return 0.0f;
        }
    }
    R.jg_ph += f * (1.0f / (float)ROMI_SR);
    if (R.jg_ph >= 1.0f)
        R.jg_ph -= 1.0f;
    return R.jg_ph < 0.25f ? a : -a;
}

static inline float perc_run(void)      /* ro:MINImal's percussion (and FRE3tek's TRIBE) */
{
    float x = 0.0f;
    if (R.perc.amp > 1e-4f) {
        float f = R.perc.f * (1.0f + R.perc.bend * R.perc.benv) * INV_SR;
        R.perc.ph += f;
        R.perc.mph += f * R.perc.ratio;
        if (R.perc.ph >= 1.0f) R.perc.ph -= 1.0f;
        if (R.perc.mph >= 1.0f) R.perc.mph -= (float)(int)R.perc.mph;
        x = fsin(R.perc.ph + fsin(R.perc.mph) * R.perc.idx * R.perc.ienv) * R.perc.amp * R.perc.vel;
        R.perc.benv *= R.perc.bc;
        R.perc.ienv *= R.perc.ic;
        R.perc.amp *= R.perc.ac;
    }
    return x;
}

void romi_render(int32_t *lr, uint32_t n, uint32_t gain_q12)
{
    uint32_t i, k, ramp, sl_any = 0;
    float sl_step = step_samples(), mf = 0.0f, mq = 1.0f;
    int mmode;
    float s16 = step_samples(), gain = (float)gain_q12 * (8388607.0f / 4096.0f);
    float duck_amt = (float)R.prj.duck * (0.9f / 127.0f), duck_c = decay_coef(pmap((float)R.prj.sc_rel, 0.03f, 3.7f));
    float sc[ROMI_TRACKS], mx_to[ROMI_TRACKS];
    float fb = R.pfx & 8u ? 0.9f : (float)R.prj.dly_fb * (0.85f / 127.0f);   /* (THROW: the echoes run on) */
    float rfb = R.pfx & 4u ? 0.997f : 0.70f + (float)R.prj.rev_size * (0.27f / 127.0f);   /* (FREEZE: held) */
    float damp = R.pfx & 4u ? 0.02f : 0.05f + (float)R.prj.rev_damp * (0.7f / 127.0f);
    static const float DMUL[3] = {1.0f, 2.0f, 3.0f};
    uint32_t dl = (uint32_t)(s16 * DMUL[R.prj.dly_time > 2 ? 2 : R.prj.dly_time]), dr;
    while (dl > DLY_LEN - 8u)           /* a slow tempo: the next shorter note value that fits */
        dl = dl * 2u / 3u;
    if (dl < 16u)
        dl = 16u;
    dr = dl * 2u / 3u;

    if (R.want_play) {
        R.want_play = 0;
        transport(1);
    }
    if (R.want_stop) {
        R.want_stop = 0;
        transport(0);
    }
    while (R.tq_r != R.tq_w) {          /* keys played in the main loop */
        uint8_t r = R.tq_r;
        trig(R.tq[r][0], (int)R.tq[r][1] - 64, (float)R.tq[r][2] * (1.0f / 127.0f), R.tq[r][2] > 100u, 0);
        R.tq_r = (uint8_t)((r + 1u) & 15u);
    }
    if (R.playing && R.gstep && R.cur_dur > 0.0f) {
        float f = 1.0f - R.clk / R.cur_dur;
        R.songpos = (float)(R.gstep - 1u) + (f < 0.0f ? 0.0f : f > 1.0f ? 1.0f : f);
    } else if (R.playing) {
        R.songpos = 0.0f;
    }
    ramp = 0;
    for (k = SL_FIRST; k < ROMI_TRACKS; k++)
        sl_any |= PAT->tr[k].sl_mode;
    if (sl_any)
        slice_block(sl_step);
    master_block(sl_step, n, &mf, &mq, &mmode);
    for (i = 0; i < 2u; i++)            /* NOISE: its knobs heard while it sweeps */
        if (PAT->tr[ROMI_STAB + i].engine == ROMI_ENG_NOISE && NZ[i].amp > 0.0f)
            noise_live((int)i, PAT->tr[ROMI_STAB + i].p, PAT->tr[ROMI_STAB + i].q);
    for (k = 0; k < ROMI_TRACKS; k++) {
        bus_update((int)k);
        if (env_mix((int)k)) {          /* an ENV on the mix: from where it is to the target, across the block */
            float in = 1.0f / (float)(n ? n : 1u);
            R.bus_d[k].gl = (R.bus_t[k].gl - R.bus[k].gl) * in;
            R.bus_d[k].gr = (R.bus_t[k].gr - R.bus[k].gr) * in;
            R.bus_d[k].sd = (R.bus_t[k].sd - R.bus[k].sd) * in;
            R.bus_d[k].sr = (R.bus_t[k].sr - R.bus[k].sr) * in;
            ramp |= 1u << k;
        }
        sc[k] = k == R.prj.sc_src ? 0.0f : (float)PAT->tr[k].sc * (1.0f / 127.0f);
        mx_to[k] = PAT->tr[k].mute || (R.solo >= 0 && R.solo != (int)k) ? 0.0f : 1.0f;
        {                               /* the track's FILTER: off while an open low-pass with nothing moving it */
            const romi_track_t *tr = &PAT->tr[k];
            float lc = lfo_offset((int)k, 12), lq = lfo_offset((int)k, 13);
            int on = tr->fmode || tr->fcut < 127 || tr->fenv || lc != 0.0f || lq != 0.0f;
            if (on && !R.flt_on[k])
                R.flt[k].ic1 = R.flt[k].ic2 = 0.0f;
            R.flt_on[k] = (uint8_t)on;
            R.flt_c[k] = (float)tr->fcut + lc;
            R.flt_q[k] = 0.6f + lim127((float)tr->fres + lq) * (11.0f / 127.0f);
        }
    }

    for (i = 0; i < n; i++) {
        float v[ROMI_TRACKS], l, r, sd, sr, duck, x, dly_l, dly_r, rv, rl, rr;
        if (R.playing) {
            if (R.clk <= 0.0f)
                seq_step();
            R.clk -= 1.0f;
            if (R.mclk <= 0.0f) {
                rt_push(0xF8);
                R.mclk += s16 * (1.0f / 6.0f);
            }
            R.mclk -= 1.0f;
        }
        if (R.prj.clock_out == 2u)
            for (k = 0; k < ROMI_TRACKS; k++)
                if (R.mo_left[k] > 0 && --R.mo_left[k] == 0)
                    mo_off((int)k);
        for (k = 0; k < 2u * ROMI_TRACKS; k++) {
            uint32_t t = k >> 1, j = k & 1u;
            if (R.pend[t][j].on && --R.pend[t][j].delay < 0) {
                R.slide_now = (uint8_t)(PAT->tr[t].slide >> (R.pend[t][j].si & 15u) & 1u &&
                                        R.pend[t][j].rep + 1u == ROMI_ST_RATCH(PAT->tr[t].step[R.pend[t][j].si & 15u].flags));
                trig((int)t, R.pend[t][j].note, R.pend[t][j].vel, R.pend[t][j].acc,
                     PAT->tr[t].step[R.pend[t][j].si & 15u].lock);
                if (R.prj.clock_out == 2u)
                    mo_note((int)t, R.pend[t][j].note, R.pend[t][j].vel, R.pend[t][j].acc,
                            (R.pend[t][j].rep ? (float)R.pend[t][j].gap : s16) * 0.75f);
                R.slide_now = 0;
                if (R.pend[t][j].rep) {
                    R.pend[t][j].rep--;
                    R.pend[t][j].delay = R.pend[t][j].gap;
                    R.pend[t][j].vel *= 0.82f;
                } else {
                    R.pend[t][j].on = 0;
                }
            }
        }

#if ROMI_SUOMI
        if (STYLE && !MIXED) {
            su_voices(v);
            if (TPERC)
                v[ROMI_PERC] = perc_run();
        } else
#endif
        {
        /* kick: a sine falling in pitch, a click, a soft clipper */
        x = 0.0f;
        if (R.kick.amp > 1e-4f) {
            R.kick.ph += R.kick.f0 * (1.0f + R.kick.pd * R.kick.penv) * INV_SR;
            if (R.kick.ph >= 1.0f)
                R.kick.ph -= 1.0f;
            x = fsin(R.kick.ph);
            if (R.kick.click > 0) {
                x += brand(&R.rng) * R.kick.clickamt * (float)R.kick.click * (1.0f / 90.0f);
                R.kick.click--;
            }
            x = clip1(x * R.kick.amp * R.kick.drive) * R.kick.norm * R.kick.vel;
            R.kick.penv *= R.kick.pc;
            R.kick.amp *= R.kick.ac;
        }
        v[ROMI_KICK] = x;

        /* sub: a sine with a short burst of FM at its start, legato glide */
        x = 0.0f;
        if (R.sub.amp > 1e-4f) {
            R.sub.f += (R.sub.ft - R.sub.f) * R.sub.gc;
            R.sub.ph += R.sub.f * INV_SR;
            R.sub.mph += R.sub.f * R.sub.ratio * INV_SR;
            if (R.sub.ph >= 1.0f)
                R.sub.ph -= 1.0f;
            if (R.sub.mph >= 1.0f)
                R.sub.mph -= 1.0f;
            R.sub.ism += (R.sub.idx * R.sub.ienv - R.sub.ism) * 0.02f;   /* the FM burst eased in: no edge */
            x = fsin(R.sub.ph + fsin(R.sub.mph) * R.sub.ism) * R.sub.amp * R.sub.att * R.sub.vel;
            R.sub.att += (1.0f - R.sub.att) * 0.006f;
            R.sub.ienv *= R.sub.ic;
            R.sub.amp *= R.sub.ac;
        }
        R.sub.lp += (x - R.sub.lp) * 0.157f;   /* a gentle low-pass, 1.2 kHz, 6 dB: the clicks off, the body kept */
        v[ROMI_SUB] = R.sub.lp;

        /* hat: two inharmonic FM pairs against noise, high-passed */
        x = 0.0f;
        if (R.hat.amp > 1e-4f) {
            float f = R.hat.f * INV_SR, m;
            R.hat.ph += f;
            R.hat.mph += f * 1.4471f;
            R.hat.ph2 += f * 1.6170f;
            R.hat.mph2 += f * 2.3890f;
            if (R.hat.ph >= 1.0f) R.hat.ph -= 1.0f;
            if (R.hat.mph >= 1.0f) R.hat.mph -= 1.0f;
            if (R.hat.ph2 >= 1.0f) R.hat.ph2 -= 1.0f;
            if (R.hat.mph2 >= 1.0f) R.hat.mph2 -= 1.0f;
            m = (fsin(R.hat.ph + fsin(R.hat.mph) * 0.9f) + fsin(R.hat.ph2 + fsin(R.hat.mph2) * 0.7f)) * 0.5f;
            m = m * R.hat.metal + brand(&R.rng) * (1.0f - R.hat.metal);
            R.hat.lp += (m - R.hat.lp) * 0.45f;
            x = (m - R.hat.lp) * R.hat.amp * R.hat.vel;
            R.hat.amp *= R.hat.ac;
        }
        v[ROMI_HAT] = x;

        /* perc: one FM pair with a pitch bend: rims, woods, toms, blips */
        v[ROMI_PERC] = perc_run();


        }
#if ROMI_SUOMI
        if (MIXED) {                    /* fr3i (and the genres after it): each of tracks 1..4 from its voice, beside ro:MINImal's
                                         * (those of the other genres stay silent and cost little: they wait for a hit) */
            float ws[ROMI_TRACKS] = {0}, wt[ROMI_TRACKS] = {0};
            int g;
            su_own(ws);
            tk_voices(wt);
            for (k = 0; k < ROMI_STAB; k++) {
                g = VS(k);
                if (G_TEKV(g) && !(G_TPERC(g) && k == ROMI_PERC))
                    v[k] = wt[k] * FR_TKG[g][k];   /* (memetek's voices, without memetek's master: brought to its level) */
                else if (g == 1 || g == 4)
                    v[k] = ws[k];
            }
        }
#endif
        for (k = 0; k < 2; k++) {       /* tracks 5 and 6: their engines */
            uint8_t en = PAT->tr[ROMI_STAB + k].engine;
            v[ROMI_STAB + k] = en == ROMI_ENG_PIIP ? piip_run((int)k) : en == ROMI_ENG_STAB ? stab_run((int)k)
                             : en == ROMI_ENG_NOISE ? noise_run((int)k) : en == ROMI_ENG_VOX ? vox_run((int)k)
                             : click_run((int)k);
        }

        /* SOUND 2 on each voice: attack, drive, crush (each skipped when off) */
        for (k = 0; k < ROMI_TRACKS; k++) {
            float y = v[k];
            if (R.shape[k].att < 1.0f) {
                y *= R.shape[k].att;
                R.shape[k].att += (1.0f - R.shape[k].att) * R.shape[k].attc;
                if (R.shape[k].att > 0.9999f)
                    R.shape[k].att = 1.0f;
            }
            if (R.shape[k].g > 1.001f)
                y = clip1(y * R.shape[k].g) * R.shape[k].norm;
            if (R.shape[k].levels > 0.0f) {
                if (--R.shape[k].cnt <= 0) {
                    R.shape[k].cnt = R.shape[k].hold;
                    R.shape[k].held = (float)(int32_t)(y * R.shape[k].levels) / R.shape[k].levels;
                }
                y = R.shape[k].held;
            }
            v[k] = y;
        }
        for (k = 0; k < ROMI_TRACKS; k++)   /* each track's FILTER (its cutoff anew every 16 samples) */
            if (R.flt_on[k]) {
                tsvf_t *f = &R.flt[k];
                int md = PAT->tr[k].fmode;
                if ((i & 15u) == 0u) {
                    float c = lim127(R.flt_c[k] + (float)PAT->tr[k].fenv * 2.0f * voice_env((int)k));
                    tsvf_set(f, 30.0f * fexp2(c * (9.3f / 127.0f)), R.flt_q[k]);
                }
                v[k] = md == 1 ? tsvf_run(f, v[k], 1) * f->k : tsvf_run(f, v[k], md == 2 ? 2 : 0);
            }
        if (sl_any) {                   /* SLICE (GRAIN on the first two tracks that have it, no more) */
            int ng = 0;
            for (k = SL_FIRST; k < ROMI_TRACKS; k++)
                if (PAT->tr[k].sl_mode && (PAT->tr[k].sl_mode != 3 || ng++ < SL_GRAINS_MAX))
                    v[k] = slice_run((int)k, v[k]);
        }

        /* the mix: the sidechain's source ducks each track by that track's amount, and the effects */
        R.duck_s += (R.duck_env - R.duck_s) * 0.011f;
        x = duck_amt * R.duck_s;
        duck = 1.0f - x;
        R.duck_env *= duck_c;
        l = r = sd = sr = 0.0f;
        if (ramp)
            for (k = 0; k < ROMI_TRACKS; k++)
                if (ramp >> k & 1u) {
                    R.bus[k].gl += R.bus_d[k].gl;
                    R.bus[k].gr += R.bus_d[k].gr;
                    R.bus[k].sd += R.bus_d[k].sd;
                    R.bus[k].sr += R.bus_d[k].sr;
                }
        for (k = 0; k < ROMI_TRACKS; k++) {
            float y;
            R.mx_g[k] += (mx_to[k] - R.mx_g[k]) * 0.005f;   /* (a mute: 5 ms, no click) */
            y = v[k] * (1.0f - x * sc[k]) * R.mx_g[k];
            if (k >= ROMI_STAB) {       /* tracks 5 and 6: a click scatters in the stereo field */
                l += y * R.bus[k].gl * 2.0f * (1.0f - R.slot_pan[k - ROMI_STAB]);
                r += y * R.bus[k].gr * 2.0f * R.slot_pan[k - ROMI_STAB];
            } else {
                l += y * R.bus[k].gl;
                r += y * R.bus[k].gr;
            }
            sd += y * R.bus[k].sd;
            sr += y * R.bus[k].sr;
        }

        if (R.pfx & 8u)                 /* THROW: all of it into the echo while held */
            sd += (l + r) * 0.5f;
        if (R.pfx & 4u) {               /* FREEZE: a fifth of a second of the mix into the reverb, then nothing new */
            if (R.fz_in > 0.0f) {
                sr += (l + r) * 0.6f;
                R.fz_in -= INV_SR;
            } else {
                sr = 0.0f;
            }
        } else {
            R.fz_in = 0.2f;
        }

        /* delay: one line, two taps (left the full time, right two thirds of it), filtered feedback */
        dly_l = (float)dly_buf[(R.dly_w - dl) & (DLY_LEN - 1u)] * (1.0f / 16384.0f);
        dly_r = (float)dly_buf[(R.dly_w - dr) & (DLY_LEN - 1u)] * (1.0f / 16384.0f);
        R.dly_lp += (dly_l - R.dly_lp) * 0.35f;
        x = clip1(sd + R.dly_lp * fb) * 16384.0f;
        dly_buf[R.dly_w] = (int16_t)x;
        R.dly_w = (R.dly_w + 1u) & (DLY_LEN - 1u);
        sr += (dly_l + dly_r) * 0.15f;

        /* reverb: four damped combs, then two all-passes a side */
        rv = 0.0f;
        sr = sr * 0.25f + 1e-20f;
        for (k = 0; k < 4; k++) {
            float y = (float)comb_buf[k][R.comb_i[k]] * RV_IN;
            R.comb_f[k] = y + (R.comb_f[k] - y) * damp;
            comb_buf[k][R.comb_i[k]] = rv_out(sr + R.comb_f[k] * rfb);
            if (++R.comb_i[k] >= COMB_LEN[k])
                R.comb_i[k] = 0;
            rv += y;
        }
        rl = rr = rv;
        for (k = 0; k < 4; k++) {
            float *io = k < 2 ? &rl : &rr, b = (float)ap_buf[k][R.ap_i[k]] * RV_IN;
            ap_buf[k][R.ap_i[k]] = rv_out(*io + b * 0.5f);
            *io = b - *io;
            if (++R.ap_i[k] >= AP_LEN[k])
                R.ap_i[k] = 0;
        }
        l += dly_l + rl * duck;
        r += dly_r + rr * duck;
        if (mmode || R.prj.bass || R.prj.air || R.br_on >= 0 || R.br_x > 0.0f)
            master_run(&l, &r, mf, mq, mmode);
        if (R.pfx & 1u || R.ts_x > 0.0f) {   /* TAPE STOP: the tape slows to a halt in about a beat (the beat repeat's
                                         * buffer as its tape: not both at once); let go, the music is back */
            uint32_t w;
            float rp, fr, a, b, ol, orr;
            if (R.pfx & 1u && R.br_on < 0) {
                if (R.ts_x <= 0.0f) {
                    R.ts_rate = 1.0f;
                    R.ts_w = 0;
                    R.ts_rd = 0.0f;
                }
                R.ts_x += (1.0f - R.ts_x) * 0.02f;
                R.ts_rate -= 1.0f / (s16 * 4.0f);
                if (R.ts_rate < 0.0f)
                    R.ts_rate = 0.0f;
            } else {
                R.ts_x -= 0.002f;
                if (R.ts_x < 0.0f)
                    R.ts_x = 0.0f;
            }
            w = R.ts_w % BR_MAX;
            br_buf[0][w] = br_s(l);
            br_buf[1][w] = br_s(r);
            R.ts_w++;
            R.ts_rd += R.ts_rate;
            if (R.ts_rd > (float)R.ts_w - 1.0f)
                R.ts_rd = (float)R.ts_w - 1.0f;
            if ((float)R.ts_w - R.ts_rd > (float)(BR_MAX - 4u))
                R.ts_rd = (float)R.ts_w - (float)(BR_MAX - 4u);
            rp = R.ts_rd;
            w = (uint32_t)rp;
            fr = rp - (float)w;
            a = (float)br_buf[0][w % BR_MAX];
            b = (float)br_buf[0][(w + 1u) % BR_MAX];
            ol = (a + (b - a) * fr) * (1.0f / 16384.0f);
            a = (float)br_buf[1][w % BR_MAX];
            b = (float)br_buf[1][(w + 1u) % BR_MAX];
            orr = (a + (b - a) * fr) * (1.0f / 16384.0f);
            ol *= R.ts_rate < 0.15f ? R.ts_rate * (1.0f / 0.15f) : 1.0f;   /* (it fades as it stops) */
            orr *= R.ts_rate < 0.15f ? R.ts_rate * (1.0f / 0.15f) : 1.0f;
            l += (ol - l) * R.ts_x;
            r += (orr - r) * R.ts_x;
        }
#if ROMI_SUOMI
        if (TEKV) {                     /* FRE3tek: memetek's master: a tanh drive, a crusher (10 bits, a third of the
                                         * rate), a compressor at -10 dB, 6:1, 3 ms attack, 250 ms release. schr4nz:
                                         * the drive harder, the crusher finer (12 bits, half the rate): it grinds, it
                                         * does not fizz */
            float pk, pr, g, dk = NEU ? NEU_DRIVE : SCH ? SCH_DRIVE : 3.65f, q = SCH ? 2048.0f : 512.0f;
            l *= NEU ? NEU_IN : SCH ? SCH_IN : TEK_IN;
            r *= NEU ? NEU_IN : SCH ? SCH_IN : TEK_IN;
            l = ttanh(dk * (l > 1.5f ? 1.5f : l < -1.5f ? -1.5f : l));
            r = ttanh(dk * (r > 1.5f ? 1.5f : r < -1.5f ? -1.5f : r));
            if (NEU) {                  /* neur0funk: no crusher (clean, loud: the dirt is in the reese) */
                R.crush_l = l;
                R.crush_r = r;
            } else if (R.crush_n++ % (SCH ? 2u : 3u) == 0u) {
                R.crush_l = (float)(int)(l * q + (l < 0.0f ? -0.5f : 0.5f)) / q;
                R.crush_r = (float)(int)(r * q + (r < 0.0f ? -0.5f : 0.5f)) / q;
            }
            l = R.crush_l;
            r = R.crush_r;
            pk = l > 0.0f ? l : -l;
            pr = r > 0.0f ? r : -r;
            pk = pk > pr ? pk : pr;
            if (NEU) {                  /* neur0funk: a glue, not a squash: 10 ms attack (the kick's and the snare's
                                         * fronts go through), 110 ms release, 3:1 over -8 dB */
                R.cmp_env = pk + (R.cmp_env - pk) * (pk > R.cmp_env ? 0.99773f : 0.99979f);
                g = R.cmp_env > 0.4f ? (0.4f + (R.cmp_env - 0.4f) * (1.0f / 3.0f)) / R.cmp_env : 1.0f;
            } else {
                R.cmp_env = pk + (R.cmp_env - pk) * (pk > R.cmp_env ? 0.99247f : 0.99991f);
                g = R.cmp_env > 0.316f ? (0.316f + (R.cmp_env - 0.316f) * (1.0f / 6.0f)) / R.cmp_env : 1.0f;
            }
            l *= g * (NEU ? NEU_MASTER : SCH ? SCH_MASTER : TEK_MASTER);
            r *= g * (NEU ? NEU_MASTER : SCH ? SCH_MASTER : TEK_MASTER);
        }
#endif
        if (R.mus_on ? R.mus_g < 1.0f : R.mus_g > 0.0f) {   /* the show: the music out with the picture (0.3 s),
                                                                 * back with the fade (0.3 s) */
            R.mus_g += R.mus_on ? 1.0f / (0.3f * (float)ROMI_SR) : -1.0f / (0.3f * (float)ROMI_SR);
            R.mus_g = R.mus_g < 0.0f ? 0.0f : R.mus_g > 1.0f ? 1.0f : R.mus_g;
        }
        if (R.mus_g < 1.0f) {
            l *= R.mus_g * R.mus_g;
            r *= R.mus_g * R.mus_g;
        }
        if (R.jg_n | R.jg_want) {       /* the change's sound, over all of it */
            float j = jingle();
            l += j;
            r += j;
        }

        lr[2u * i] = (int32_t)(clip1(l * 0.62f) * gain);
        lr[2u * i + 1u] = (int32_t)(clip1(r * 0.62f) * gain);
    }
}

/* ------------------------------------------------------------- generator --- */
/* What makes a pattern rominimal here: the kick on every beat and nothing else certain. Hats lean on the
 * off-beat, the sub rolls between the kicks, percussion and clicks run on odd lengths with low probabilities,
 * so the bar never repeats exactly. */
static uint32_t urand(uint32_t n) { return xs32(&R.ui_rng) % n; }
static int scale_note(int degree)
{
    const uint8_t *sc = SCALES[R.prj.scale < NSCALES ? R.prj.scale : 0u];
    int oct = 0;
    while (degree < 0) {
        degree += 7;
        oct--;
    }
    while (degree >= 7) {
        degree -= 7;
        oct++;
    }
    return sc[degree] + 12 * oct;
}
static void set_step(romi_track_t *tr, uint32_t i, int acc, int prob, int note);

/* the degree's note, folded into the stab's register: a fifth below the root to an octave above it */
static int stab_note(int degree)
{
    int n = scale_note(degree);
    while (n > 12)
        n -= 12;
    while (n < -7)
        n += 12;
    return n;
}
/* the note dir (+1 or -1) scale steps away from note: the scale's next tone up or down */
static int scale_step(int note, int dir)
{
    int d, best = note + dir * 2;
    for (d = -14; d <= 21; d++) {
        int n = scale_note(d);
        if (dir > 0 && n > note && n < best + (best <= note))
            best = n;
        if (dir < 0 && n < note && n > best - (best >= note))
            best = n;
    }
    return best;
}

/* STAB: a short phrase in the scale. Either chord changes (a progression a minor key knows: i - VI - VII, i - iv -
 * v, ...) or a motif (a line that moves by steps and small leaps, starts on the root or the fifth and comes home at
 * the end). The rhythm is one of a few stab figures off the kick; the first hit carries the accent. */
static void gen_stab(romi_track_t *tr)
{
    static const uint8_t RHYTHM[8][6] = {     /* positions, 255: end */
        {3, 6, 11, 14, 255},       {2, 7, 10, 15, 255},     {3, 10, 255},            {6, 14, 255},
        {3, 6, 9, 14, 255},        {2, 5, 8, 11, 14, 255},  {1, 6, 11, 255},         {3, 7, 11, 13, 255},
    };
    static const int8_t PROG[8][4] = {        /* scale degrees from 0: i, iii, iv, v, VI, VII */
        {0, 5, 6, 0}, {0, 6, 5, 6}, {0, 3, 4, 0}, {0, 2, 3, 6},
        {0, 0, 5, 6}, {0, 3, 0, 4}, {0, 5, 3, 4}, {0, 6, 3, 0},
    };
    uint32_t i, n = 0, pos[6];
    const uint8_t *rh;
    static const uint8_t BY_DENSITY[3][4] = {{2, 3, 6, 2}, {0, 1, 6, 7}, {4, 5, 7, 0}};   /* 2-3, 3-4, 4-5 hits */
    tr->len = urand(4) ? 16 : 12;
    rh = RHYTHM[BY_DENSITY[R.density > 2 ? 2 : R.density][urand(4)]];
    for (i = 0; i < 6 && rh[i] != 255u; i++)
        if (rh[i] < tr->len)
            pos[n++] = rh[i];
    if (n < 2) {                              /* the figure did not fit twelve steps: sixteen it is */
        tr->len = 16;
        for (n = 0, i = 0; i < 6 && rh[i] != 255u; i++)
            pos[n++] = rh[i];
    }
    if (urand(2)) {                           /* chord changes: the progression spread over the hits */
        const int8_t *pg = PROG[urand(8)];
        for (i = 0; i < n; i++) {
            int k = n == 2 ? (int)i * (pg[1] != pg[0] ? 1 : 2) : (int)(i * 4 / n);   /* two hits: two chords */
            set_step(tr, pos[i], i == 0, i == 0 ? 0 : (int)urand(2), stab_note(pg[k]));
        }
    } else {                                  /* a motif: steps and small leaps, home at the end */
        static const int8_t MOVE[8] = {-2, -1, -1, 1, 1, 2, 3, -3};
        int d = urand(3) ? 0 : 4, d0 = d, last;
        for (i = 0; i < n; i++) {
            if (i + 1 == n && n > 1) {        /* the last hit resolves: to the root, or the fifth if it came from there */
                last = d;
                d = (last == 3 || last == 5) && urand(2) ? 4 : 0;
                if (last == 0 || (n == 2 && d == d0))
                    d = d0 == 4 ? 0 : urand(2) ? 4 : -3;   /* (not the same tone again: the fifth, or VI below) */
            }
            set_step(tr, pos[i], i == 0, i == 0 || i + 1 == n ? 0 : (int)urand(2), stab_note(d));
            d += MOVE[urand(8)];
            if (d < -3) d = -3 + (int)urand(2);
            if (d > 7) d = 7 - (int)urand(2);
        }
    }
}

static const uint8_t PCT[4] = {0, 75, 50, 25};   /* the generator's four chances (0: sure) */
static void step_plain(romi_step_t *st)   /* no shift, no locks, sure */
{
    int k;
    st->shift = 0;
    st->chance = 0;
    st->cond = 0;
    for (k = 0; k < 8; k++)
        st->lock[k] = 0;
}
static void set_step(romi_track_t *tr, uint32_t i, int acc, int prob, int note)
{
    tr->step[i % ROMI_STEPS].flags = (uint8_t)(ROMI_ST_ON | (acc ? ROMI_ST_ACC : 0u));
    tr->step[i % ROMI_STEPS].chance = PCT[prob & 3];
    tr->step[i % ROMI_STEPS].note = (int8_t)note;
}
static void euclid(romi_track_t *tr, uint32_t hits, uint32_t rot)
{
    uint32_t i, acc = 0;
    for (i = 0; i < tr->len; i++) {
        acc += hits;
        if (acc >= tr->len) {
            acc -= tr->len;
            set_step(tr, (i + rot) % tr->len, 0, 0, 0);
        }
    }
}

/* ---- the generator: every track new, but in one groove ----
 * A whole NEW first picks the groove's density (sparse, medium, busy; faster tempos lean sparse), then makes the
 * tracks in an order where each can lean on the ones before: the kick is the grid and is tuned to the key; the
 * stab's phrase is the harmony; the sub rolls between the kicks on chord tones; the hats sit on the off-beat; the
 * percussion runs on its own length, rotated off the kick, on tones of the key; the clicks fill in, rarely. Each
 * track's colour (a few sound parameters, never level, pan or sends, never the kick's or the sub's weight) moves
 * within ranges that suit it. UNDO takes all of it back. */

/* a value near v, at most spread away, within 0..127 */
static uint8_t near(int v, int spread)
{
    v += (int)urand((uint32_t)(2 * spread + 1)) - spread;
    return (uint8_t)(v < 0 ? 0 : v > 127 ? 127 : v);
}

/* the kick's note that puts its fundamental on the key's root (a pitch class), a fifth up or down at most */
static int kick_in_key(const romi_track_t *tr, int shift)
{
    float f0 = in_tune(pmap((float)tr->p[0], 36.0f, 1.0f)) * fexp2(((float)tr->q[0] - 24.0f) * (1.0f / 12.0f));
    float fr = note_hz((float)(R.prj.root + shift)), best = 9.0f;
    int n, pick = 0;
    for (n = -6; n <= 5; n++) {
        float r = f0 * fexp2((float)n * (1.0f / 12.0f)) / fr, d;
        while (r >= 2.0f) r *= 0.5f;
        while (r < 1.0f) r *= 2.0f;
        d = r - 1.0f < 2.0f - r ? r - 1.0f : (2.0f - r) * 0.5f;   /* (distance in the octave: ratios, near enough) */
        if (d < best) {
            best = d;
            pick = n;
        }
    }
    return pick;
}

/* n of the steps from cand (weights w), none twice; at least one in every half when n > 1 */
static uint32_t pick_steps(uint32_t *out, uint32_t n, const uint8_t *cand, const uint8_t *w, uint32_t nc, uint32_t len)
{
    uint32_t got = 0, tries = 0, used = 0, i;
    while (got < n && tries++ < 200u) {
        uint32_t total = 0, r, c = 0;
        for (i = 0; i < nc; i++)
            if (cand[i] < len && !(used >> cand[i] & 1u))
                total += w[i];
        if (!total)
            break;
        r = urand(total);
        for (i = 0; i < nc; i++)
            if (cand[i] < len && !(used >> cand[i] & 1u)) {
                if (r < w[i]) {
                    c = cand[i];
                    break;
                }
                r -= w[i];
            }
        used |= 1u << c;
        out[got++] = c;
    }
    return got;
}

#if ROMI_SUOMI
#include "suomi_gen.inc"
#include "tek_gen.inc"
#include "sch_gen.inc"
#include "psy_gen.inc"
#include "neu_gen.inc"
#include "new_gen.inc"
#endif
#include "piip_gen.inc"

/* NOISE's rules: a riser into the next four bars (bar four of four, a bar long, rising and swelling), a downlifter
 * out of them (bar one of four, falling and fading), or hiss on the off-beats */
/* the clap where it belongs: 2 and 4 (steps 5 and 13), the 4 accented, now and then a flam before it */
static void clap_steps(romi_track_t *tr, int flam)
{
    uint32_t i;
    for (i = 0; i < ROMI_STEPS; i++) {
        tr->step[i].flags = 0;
        step_plain(&tr->step[i]);
    }
    tr->len = 16;
    tr->slide = 0;
    set_step(tr, 4, 0, 0, 0);
    set_step(tr, 12, 1, 0, 0);
    if (flam)
        set_step(tr, 11, 0, 2, 0);      /* (at 50 %) */
}
/* NOISE's rules keep to what it is set to. A CLAP (LENGTH left, and so it comes when chosen) stays a clap: always on
 * 2 and 4, the 4 accented, never on the one, with one of a few figures around it (a flam before the 4, a ghost at
 * the bar's end, a fill in bar four, a shuffled ghost on the off-beat), its sound near a clap's. A sweep stays a
 * sweep: a riser through bar four into the next one, a downlifter out of bar one, or hiss on the off-beats. */
static void noise_gen(romi_track_t *tr)
{
    uint32_t k, i;
    if (tr->p[0] * 9 / 128 == 0) {      /* the clap */
        k = urand(6);
        clap_steps(tr, k == 2);         /* 2: a flam before the 4 (at 50 %) */
        if (k == 3)
            set_step(tr, 15, 0, 3, 0);  /* a ghost at the bar's end (25 %): into the next */
        else if (k == 4) {
            set_step(tr, 14, 0, 0, 0);  /* bar four: a fill of two */
            set_step(tr, 15, 1, 0, 0);
            tr->step[14].cond = tr->step[15].cond = 9;
        } else if (k == 5)
            set_step(tr, 10, 0, 3, 0);  /* a shuffled ghost before the 4 (25 %) */
        tr->p[1] = near(56, 12);        /* the tail, 150 ms or so */
        tr->p[2] = near(77, 6);         /* about 1.3 kHz */
        tr->p[3] = near(40, 14);
        tr->q[1] = 0;
        return;
    }
    k = urand(3);
    if (k == 0) {                       /* a riser in bar four, into the one */
        set_step(tr, 0, 1, 0, 0);
        tr->step[0].cond = 9;           /* 4:4 */
        tr->p[0] = NLEN_V(5);           /* a bar */
        tr->p[1] = (uint8_t)(100 + urand(28));
        tr->q[1] = 127;
    } else if (k == 1) {                /* a downlifter out of bar one */
        set_step(tr, 0, 1, 0, 0);
        tr->step[0].cond = 6;           /* 1:4 */
        tr->p[0] = NLEN_V(5);
        tr->p[1] = (uint8_t)(urand(28));
        tr->q[1] = 0;
    } else {                            /* hiss on the off-beats */
        for (i = 2; i < 16; i += 4)
            set_step(tr, i, 0, (int)urand(2), 0);
        tr->p[0] = NLEN_V(1);           /* a sixteenth */
        tr->p[1] = 64;
        tr->q[1] = 30;
    }
    tr->p[2] = near(70, 20);            /* tone */
}

static void gen_track(int t)
{
    romi_track_t *tr = &EDT->tr[t];
    uint32_t i, d = R.density > 2 ? 2 : R.density;
    for (i = 0; i < ROMI_STEPS; i++) {
        tr->step[i].flags = 0;
        tr->step[i].note = 0;
        step_plain(&tr->step[i]);
    }
    tr->len = 16;
    tr->slide = 0;
    {
    int g = t;                          /* whose rules: tracks 5 and 6 by their engine (STAB, CLICK, PIIP) */
    if (t >= ROMI_STAB)
        g = tr->engine == ROMI_ENG_STAB ? ROMI_STAB : tr->engine == ROMI_ENG_CLICK ? ROMI_CLICK
          : tr->engine == ROMI_ENG_NOISE ? -2 : tr->engine == ROMI_ENG_VOX ? -3 : -1;
#if ROMI_SUOMI
    if (t >= ROMI_STAB && new_engine_gen(tr, t))
        ;                               /* (dubt3ch's chord and hiss, 2st3p's organ) */
    else
#endif
    if (g == -3)
        vox_gen(tr);
    else if (g == -2)
        noise_gen(tr);
    else if (g < 0)
        piip_gen(tr, t);
    else
#if ROMI_SUOMI
    if (GS(g) == 7 && g < ROMI_STAB)
        dubt_gen(tr, g, d);             /* dubt3ch's rules */
    else if (GS(g) == 8 && g < ROMI_STAB)
        elec_gen(tr, g, d);             /* el3ctro's */
    else if (GS(g) == 9 && g < ROMI_STAB)
        twos_gen(tr, g, d);             /* 2st3p's */
    else if (GS(g) == 4 && g < ROMI_STAB)
        psy_gen(tr, g, d);              /* psydub's rules for its own four (fr3i: a track of that genre) */
    else if (GS(g) == 5 && g < ROMI_STAB)
        neu_gen(tr, g, d);              /* neur0funk's rules for its own four */
    else if (GS(g) == 3 && g < ROMI_STAB)
        sch_gen(tr, g, d);              /* schr4nz's rules for its own four */
    else if (GS(g) == 2 && g < ROMI_STAB)
        tek_gen(tr, g, d);              /* FRE3tek's rules for its own four */
    else if (GS(g) && g < ROMI_STAB)
        su_gen(tr, g, d);               /* suom1saundi's rules for its own four */
    else
#endif
    switch (g) {
    case ROMI_KICK: {
        static const uint8_t GHOST[3] = {15, 30, 45};   /* % of grooves with a ghost kick */
        int key = kick_in_key(tr, 0);
        for (i = 0; i < 16; i += 4)
            set_step(tr, i, 1, 0, key);
        if (urand(100) < GHOST[d])
            set_step(tr, urand(3) == 0 ? 7 : urand(2) ? 15 : 10, 0, 2, key);
        break;
    }
    case ROMI_SUB: {
        /* between the kicks: never on a quarter (a 12- or 16-step loop keeps it so), the "and" first */
        static const uint8_t CAND[12] = {2, 6, 10, 14, 3, 7, 11, 15, 1, 5, 9, 13};
        static const uint8_t W[12] = {6, 6, 6, 6, 3, 3, 3, 3, 1, 1, 1, 1};
        static const uint8_t COUNT[3][2] = {{3, 4}, {4, 6}, {6, 8}};
        static const int8_t DEG[8] = {0, 0, 0, 0, -1, 2, 4, -3};          /* free: mostly the root */
        static const int8_t CHORD_TONE[8] = {0, 0, 0, 0, 7, 12, 3, -5};   /* following: the chord's own tones */
        uint32_t pos[16], n, k;
        tr->len = urand(4) ? 16 : 12;
        n = pick_steps(pos, COUNT[d][0] + urand(COUNT[d][1] - COUNT[d][0] + 1u), CAND, W, 12, tr->len);
        for (k = 1; k < n; k++) {                       /* in time order: the first hit is the root */
            uint32_t j = k, v = pos[k];
            while (j && pos[j - 1] > v) {
                pos[j] = pos[j - 1];
                j--;
            }
            pos[j] = v;
        }
        for (k = 0; k < n; k++) {
            int note = k == 0 ? 0 : tr->follow ? CHORD_TONE[urand(8)] : scale_note(DEG[urand(8)]);
            set_step(tr, pos[k], (pos[k] & 3u) == 2u && urand(3) == 0, urand(6) == 0 ? 1 : 0, note);
        }
        if (n > 1 && urand(3) == 0)                     /* one note in three grooves slides from the one before */
            tr->slide = (uint16_t)(1u << pos[1 + urand(n - 1)]);
        break;
    }
    case ROMI_HAT: {
        static const uint8_t FILL[3] = {22, 38, 55};    /* % of the other steps with a quiet hat */
        for (i = 2; i < 16; i += 4)
            set_step(tr, i, urand(3) != 0, 0, 0);       /* the off-beat, mostly open */
        for (i = 0; i < 16; i++)
            if (!(tr->step[i].flags & ROMI_ST_ON) && urand(100) < FILL[d]) {
                set_step(tr, i, 0, 1 + (int)urand(3), 0);
                if (urand(20) == 0)
                    tr->step[i].flags |= 1u;            /* seldom a double */
                {                                       /* or one that comes only every second or fourth bar */
                    static const uint8_t CND[4] = {1, 2, 6, 8};   /* 1:2 2:2 1:4 3:4 */
                    uint32_t h = (R.ui_rng ^ (i + 1u) * 2654435761u) * 2246822519u;   /* (the dice not moved on:
                                                                                     * the rest of the groove as before) */
                    h ^= h >> 15;
                    if (h % 6u == 0u)
                        tr->step[i].cond = CND[(h >> 8) & 3u];
                }
            }
        tr->p[0] = near(42, 14);                        /* decay */
        tr->p[1] = near(70, 18);                        /* tone */
        tr->p[2] = near(80, 25);                        /* metal */
        break;
    }
    case ROMI_PERC: {
        static const uint8_t LEN[6] = {16, 12, 10, 7, 14, 6};
        static const uint8_t HITS[3] = {2, 3, 4};
        static const int8_t TONE[6] = {0, 0, 2, 4, 6, 7};   /* degrees: root, third, fifth, seventh, octave */
        uint32_t rot, best = 0, fewest = 99, h;
        tr->len = LEN[urand(6)];
        h = HITS[d] + urand(2);
        for (rot = 0; rot < tr->len; rot++) {           /* the rotation that meets the kick least, over 4 bars */
            uint32_t acc = 0, hit = 0, g;
            for (i = 0; i < tr->len; i++) {
                acc += h;
                if (acc >= tr->len) {
                    acc -= tr->len;
                    for (g = (i + rot) % tr->len; g < 64u; g += tr->len)
                        hit += (g & 3u) == 0u;
                }
            }
            hit = hit * 8u + urand(8);                  /* (ties broken at random) */
            if (hit < fewest) {
                fewest = hit;
                best = rot;
            }
        }
        euclid(tr, h, best);
        for (i = 0; i < tr->len; i++)
            if (tr->step[i].flags & ROMI_ST_ON) {
                static const int8_t CHORD_TONE[5] = {0, 0, 3, 7, 10};   /* following: the chord's own tones */
                int note = tr->follow ? CHORD_TONE[urand(5)] : scale_note(TONE[urand(6)]);
                set_step(tr, i, urand(4) == 0, (int)urand(3), note);
            }
        tr->p[0] = near(0, 10);                         /* decay: short, in the back (0 half the time) */
        tr->p[1] = near(12, 10);                        /* fm: little */
        tr->p[2] = (uint8_t)(urand(8) * 16u + 4u);      /* ratio: rim, wood, tom, blip */
        tr->p[3] = near(16, 14);                        /* bend */
        break;
    }
    case ROMI_STAB:
        gen_stab(tr);
        if (urand(4) == 0) {                            /* now and then a chord slides from the one before */
            uint32_t on[16], non = 0;
            for (i = 1; i < tr->len; i++)
                if (tr->step[i].flags & ROMI_ST_ON)
                    on[non++] = i;
            if (non)
                tr->slide = (uint16_t)(1u << on[urand(non)]);
        }
        tr->p[0] = near(66, 16);                        /* decay */
        tr->p[1] = near(78, 16);                        /* bright: the presence */
        tr->p[2] = (uint8_t)(urand(5) * 26u + 4u);      /* chord: min, min7, min9, sus, fifth */
        break;
    default: {
        static const uint8_t LEN[5] = {16, 9, 11, 13, 5};
        static const uint8_t EXTRA[3] = {0, 1, 3};
        tr->len = LEN[urand(5)];
        euclid(tr, 2 + urand(tr->len > 8 ? 2u + EXTRA[d] : 2u), urand(tr->len));
        for (i = 0; i < tr->len; i++)
            if (tr->step[i].flags & ROMI_ST_ON) {
                set_step(tr, i, 0, 1 + (int)urand(3), (int)urand(13) - 6);
                if (urand(5) == 0)
                    tr->step[i].flags |= (uint8_t)(1u + urand(2));   /* a stutter of two or three */
            }
        tr->p[1] = near(78, 22);                        /* freq */
        tr->p[2] = near(84, 22);                        /* reso */
        break;
    }
    }
    }
    tr->eu_rot = 0;
    tr->eu_hits = 0;
    for (i = 0; i < ROMI_STEPS; i++)
        tr->eu_hits += (tr->step[i].flags & ROMI_ST_ON) != 0;
}

/* a whole new groove: its density first (faster tempos lean sparse), then the tracks in the order they lean on */
static void gen_all(void)
{
    static const uint8_t ORDER[2][ROMI_TRACKS] = {{ROMI_KICK, ROMI_STAB, ROMI_SUB, ROMI_HAT, ROMI_PERC, ROMI_CLICK},
                                                   {ROMI_KICK, ROMI_SUB, ROMI_PERC, ROMI_STAB, ROMI_HAT, ROMI_CLICK}};
    uint32_t r = urand(10), k;
    R.density = (uint8_t)(r < 3 ? 0 : r < 8 ? 1 : 2);
    if (R.prj.bpm >= 130 && R.density)
        R.density--;
    else if (R.prj.bpm <= 116 && R.density < 2 && urand(2))
        R.density++;
    for (k = 0; k < ROMI_TRACKS; k++)
        gen_track(ORDER[SUOK ? 1 : 0][k]);   /* (SUOMI, psydub: the melody after the acid line, to answer it) */
}

/* ---- the variations: B, C and D are made from A, always ----
 * A is the groove; B, C and D are ways of playing it, never other songs. Each is A with one decided change, from
 * dice of its own (var_seed: the same A and seed, the same variation), and is made again whenever A changes:
 *   B  the beat varied: a few hats turned over and one doubled, percussion and clicks turned on their own loops,
 *      a sub hit moved beside itself (never onto the kick), the stab's chords in another order, now and then a
 *      kick beat left out, a ghost kick that comes or goes, a nudge to the colour of hats, percussion and clicks.
 *      The same harmony.
 *   C  rolls into the next bar: hats rolling up to a fourfold ratchet in the last four steps, percussion and
 *      clicks rolling with them, the kick pausing for those four steps (or a kick pickup), a sub pickup.
 *   D  A in a related key: the subdominant, the dominant, the seventh or the third (by its dice); stab, percussion
 *      and a free sub move with it, a following sub follows the stab. The kick stays A's. */
static uint32_t vr_state;
static uint32_t vrand(uint32_t n) { return xs32(&vr_state) % n; }
static int fold(int n, int lo, int hi)
{
    while (n > hi)
        n -= 12;
    while (n < lo)
        n += 12;
    return n;
}
static uint8_t nudge(uint8_t v, int spread)
{
    int x = (int)v + (int)vrand((uint32_t)(2 * spread + 1)) - spread;
    return (uint8_t)(x < 0 ? 0 : x > 127 ? 127 : x);
}
static void turn_loop(romi_track_t *tr, uint32_t by)   /* the track's loop turned later by `by` steps */
{
    romi_step_t tmp[ROMI_STEPS];
    uint32_t i, n = tr->len ? tr->len : 1u;
    for (i = 0; i < n; i++)
        tmp[(i + by) % n] = tr->step[i];
    for (i = 0; i < n; i++)
        tr->step[i] = tmp[i];
}

/* D's interval in semitones: subdominant, dominant, seventh (below) or third */
static int key_step(void)
{
    static const int8_t STEP[4] = {5, 7, -2, 3};
    uint32_t x = (uint32_t)R.prj.var_seed[2] * 2654435761u | 1u;
    xs32(&x);
    return STEP[x % 4u];
}

/* tracks 5 and 6 in B (1) and C (2), each by the rules of the engine it plays:
 *   STAB   B: its chords in another order          C: as A (the build-up is the drums')
 *   CLICK  B: turned on its own loop, another freq  C: a double, then a triple at the bar's end (suom1saundi: one
 *                                                     double); every click sure
 *   8-BIT  B, C: as A (a melody is recognised by staying)
 *   NOISE  a clap stays on 2 and 4: B a ghost at the bar's end comes or goes; C a fill of two into the next bar.
 *          A sweep stays as it is. */
static void slot_rules(romi_pattern_t *d, int which)
{
    int k;
    uint32_t i, on[ROMI_STEPS], non;
    for (k = ROMI_STAB; k < ROMI_TRACKS; k++) {
        romi_track_t *tr = &d->tr[k];
        switch (tr->engine) {
        case ROMI_ENG_STAB:
            if (which != 1)
                break;
            for (non = 0, i = 0; i < tr->len; i++)
                if (tr->step[i].flags & ROMI_ST_ON)
                    on[non++] = i;
            if (non >= 2) {
                int8_t first = tr->step[on[0]].note;
                for (i = 0; i + 1 < non; i++)
                    tr->step[on[i]].note = tr->step[on[i + 1]].note;
                tr->step[on[non - 1]].note = first;
            }
            break;
        case ROMI_ENG_CLICK:
            if (which == 1) {
                turn_loop(tr, 1 + vrand(3));
                tr->p[1] = nudge(tr->p[1], 10);
            } else if (SUOK) {
                if (tr->len == 16)
                    tr->step[15].flags = (uint8_t)(ROMI_ST_ON | 1u);
            } else if (tr->len == 16) {
                for (i = 14; i < 16; i++) {     /* (a double at half a chance, not a triple each time) */
                    tr->step[i].flags = (uint8_t)(ROMI_ST_ON | (i == 15u ? 1u : 0u));
                    tr->step[i].chance = i == 15u ? 50u : 0u;
                }
            } else {
                for (i = 0; i < tr->len; i++)
                    if (tr->step[i].flags & ROMI_ST_ON)
                        tr->step[i].chance = 0;
            }
            break;
        case ROMI_ENG_VOX:              /* B: one chop a sixteenth on and the vowels turned on; C: a stutter into the
                                         * next bar (the last chop again, twice, quieter) */
            for (non = 0, i = 0; i < tr->len; i++)
                if (tr->step[i].flags & ROMI_ST_ON)
                    on[non++] = i;
            if (!non)
                break;
            if (which == 1) {
                uint32_t a = on[vrand(non)], b = (a + 1u) % tr->len;
                if (!(tr->step[b].flags & ROMI_ST_ON)) {
                    tr->step[b] = tr->step[a];
                    step_plain(&tr->step[a]);
                    tr->step[a].flags = 0;
                }
                for (i = 0; i < tr->len; i++)
                    if (tr->step[i].lock[0])
                        tr->step[i].lock[0] = (uint8_t)(1 + (tr->step[i].lock[0] - 1 + 31) % 155);
            } else if (tr->len == 16) {
                romi_step_t l = tr->step[on[non - 1]];
                for (i = 14; i < 16; i++)
                    if (!(tr->step[i].flags & ROMI_ST_ON)) {
                        tr->step[i] = l;
                        tr->step[i].flags = ROMI_ST_ON;
                        tr->step[i].lock[0] = (uint8_t)(1 + (i == 14 ? 0 : 124));   /* "u-i" */
                    }
            }
            break;
        case ROMI_ENG_NOISE:
            if (tr->p[0] * 9 / 128 != 0 || tr->len != 16)
                break;                  /* a sweep: as A */
            if (which == 1) {
                if (tr->step[15].flags & ROMI_ST_ON)
                    tr->step[15].flags = 0;
                else
                    set_step(tr, 15, 0, 3, 0);
            } else {
                set_step(tr, 14, 0, 0, 0);
                set_step(tr, 15, 1, 0, 0);
            }
            break;
        default:
            break;
        }
    }
}

static void vary(romi_pattern_t *d)
{
    romi_track_t *h = &d->tr[ROMI_HAT], *sb = &d->tr[ROMI_SUB], *kk = &d->tr[ROMI_KICK];
    uint32_t i, j, n = 2 + vrand(2), on[ROMI_STEPS], non = 0;
    for (j = 0; j < n; j++) {                       /* hats: a few between the off-beats turn over */
        i = vrand(16);
        if ((i & 3u) == 2u)
            continue;
        if (h->step[i].flags & ROMI_ST_ON) {
            h->step[i].flags = 0;
        } else {
            h->step[i].flags = ROMI_ST_ON;
            h->step[i].chance = PCT[1u + vrand(3)];
            h->step[i].note = 0;
        }
    }
    if (vrand(3) == 0) {                            /* and now and then an off-beat doubles, at half a chance */
        i = 2u + 4u * vrand(4);
        h->step[i].flags = (uint8_t)((h->step[i].flags & ~3u) | 1u);
        h->step[i].chance = 50;
    }
    turn_loop(&d->tr[ROMI_PERC], 1 + vrand(2));     /* percussion: turned on its own loop */
    for (i = 0; i < sb->len; i++)                   /* the sub: one hit beside itself, never on a quarter */
        if (sb->step[i].flags & ROMI_ST_ON)
            on[non++] = i;
    if (SUOK_T(ROMI_SUB) && non) {                 /* SUOMI: the pump stays; a bass note of the last beat answers
                                                     * an octave up, sliding there */
        for (i = 12; i < 16 && i < sb->len; i++)
            if ((sb->step[i].flags & ROMI_ST_ON) && vrand(2)) {
                sb->step[i].note = (int8_t)(sb->step[i].note + 12 > ROMI_NOTE_MAX ? sb->step[i].note : sb->step[i].note + 12);
                sb->slide |= (uint16_t)(1u << i);
                break;
            }
    } else if (non) {
        uint32_t from = on[vrand(non)], to = vrand(2) ? from + 1u : from + sb->len - 1u;
        to %= sb->len;
        if ((to & 3u) && !(sb->step[to].flags & ROMI_ST_ON)) {
            romi_step_t tmp = sb->step[to];
            sb->step[to] = sb->step[from];
            sb->step[from] = tmp;
        }
    }
    slot_rules(d, 1);                               /* tracks 5 and 6, each by its engine's rules */
    if (kk->len == 16 && vrand(3) == 0)             /* now and then the kick sits out a beat */
        kk->step[vrand(2) ? 8 : 12].flags = 0;
    if (kk->step[15].flags & ROMI_ST_ON) {          /* a ghost kick comes or goes */
        kk->step[15].flags = 0;
    } else if (kk->len == 16) {
        kk->step[15].flags = ROMI_ST_ON;
        kk->step[15].chance = 75;
        kk->step[15].note = kk->step[0].note;
    }
    h->p[0] = nudge(h->p[0], 8);                    /* a nudge to the colour */
    d->tr[ROMI_PERC].p[0] = nudge(d->tr[ROMI_PERC].p[0], 8);
}

static void rolls(romi_pattern_t *d)
{
    static const uint8_t RATCH[2][4] = {{1, 1, 2, 3},    /* x2 x2 x3 x4 */
                                        {0, 0, 1, 1}};   /* suom1saundi: lighter, x2 on the last two */
    romi_track_t *h = &d->tr[ROMI_HAT], *pc = &d->tr[ROMI_PERC];
    romi_track_t *kk = &d->tr[ROMI_KICK], *sb = &d->tr[ROMI_SUB];
    uint32_t i, last;
    if (h->len == 16 && vrand(4) == 0) {            /* the hats roll up to the bar, one C in four, the rolls at a
                                                     * chance (not every time: the "dring dring" wears) */
        for (i = 12; i < 16; i++) {
            h->step[i].flags = (uint8_t)(ROMI_ST_ON | RATCH[SUOK_T(ROMI_HAT) ? 1 : 0][i - 12] | (i == 15 ? ROMI_ST_ACC : 0u));
            h->step[i].chance = RATCH[SUOK_T(ROMI_HAT) ? 1 : 0][i - 12] ? 50u : 0u;
            h->step[i].note = (int8_t)(i - 12);
        }
    } else if (h->len == 16) {                      /* else a last sixteenth before the bar, doubled at a chance */
        h->step[14].flags = ROMI_ST_ON;
        h->step[15].flags = (uint8_t)(ROMI_ST_ON | ROMI_ST_ACC | 1u);
        h->step[15].chance = 40;
    }
    if (SUOK_T(ROMI_PERC)) {
        /* suom1saundi, psydub: fewer rolls; the acid line keeps its own phrase */
    } else if (pc->len == 16) {                            /* the percussion with them, rising */
        for (i = 13; i < 16; i++) {
            pc->step[i].flags = (uint8_t)(ROMI_ST_ON | (i == 15 ? 2u | ROMI_ST_ACC : 1u));
            pc->step[i].note = (int8_t)scale_note((int)(i - 13) * 2);
        }
    } else {
        for (last = pc->len; last-- > 0;)
            if (pc->step[last].flags & ROMI_ST_ON) {
                pc->step[last].flags = (uint8_t)((pc->step[last].flags & ~0x33u) | 2u);
                break;
            }
    }
    slot_rules(d, 2);                               /* tracks 5 and 6, each by its engine's rules */
    if (kk->len == 16 && vrand(2)) {                /* the kick pauses for the bar's last four steps */
        for (i = 12; i < 16; i++)
            kk->step[i].flags = 0;
    } else if (kk->len == 16 && !(kk->step[15].flags & ROMI_ST_ON)) {   /* or plays a pickup */
        kk->step[15].flags = ROMI_ST_ON;
        kk->step[15].note = kk->step[0].note;
    }
    last = sb->len - 1u;                            /* and a sub pickup, an octave up */
    if ((last & 3u) && !(sb->step[last].flags & ROMI_ST_ON)) {
        sb->step[last].flags = ROMI_ST_ON;
        sb->step[last].note = 12;
    }
}

static void to_key(romi_pattern_t *d)
{
    int iv = key_step(), k;
    uint32_t i;
    romi_track_t *sb = &d->tr[ROMI_SUB];
    for (i = 0; i < ROMI_STEPS; i++) {
        for (k = ROMI_STAB; k < ROMI_TRACKS; k++)  /* chords and melodies with it; a click or a noise keeps its tone */
            if (d->tr[k].engine == ROMI_ENG_STAB || d->tr[k].engine == ROMI_ENG_PIIP || d->tr[k].engine == ROMI_ENG_VOX)
                d->tr[k].step[i].note = (int8_t)fold(d->tr[k].step[i].note + iv, -7, 12);
        d->tr[ROMI_PERC].step[i].note = (int8_t)fold(d->tr[ROMI_PERC].step[i].note + iv, -5, 14);
        if (!sb->follow)
            sb->step[i].note = (int8_t)fold(sb->step[i].note + iv, -7, 12);
    }
}                                       /* (the kick stays A's: it changes only after C's pause, kick_change) */

/* B, C and D by each genre's own rules too, after the common ones (vary, rolls, to_key), track by track by the
 * genre each plays (fr3i: its own per track):
 *   HALF    the kick on 1 and 3 only (half time); neur0funk: the snare to the 3
 *   HAT16   the hats on every sixteenth, the new ones quiet and at a chance
 *   OPEN    the hats' off-beats accented (open)
 *   GHOST   ghost notes before two and four (the snare, the percussion)
 *   SHIFT   the chords, stabs and melodies moved two sixteenths on
 *   DUB     the echo sends up (stabs, percussion, clicks)
 *   DARK    the stab, the bass and the clicks darker; BRIGHT the hats and the stabs brighter
 *   SPARSE  every second hit of the percussion and the clicks out
 *   KSYNC   a syncopated kick on the "and" of 3 (at 75 %)
 *   TOMS    the percussion rising on the last beat
 *   BASSUP  the bass's last hit an octave up, sliding */
enum { G_HALF = 1, G_HAT16 = 2, G_OPEN = 4, G_GHOST = 8, G_SHIFT = 16, G_DUB = 32, G_DARK = 64, G_BRIGHT = 128,
       G_SPARSE = 256, G_KSYNC = 512, G_TOMS = 1024, G_BASSUP = 2048 };
static const uint16_t GVAR[NGENRE][3] = {
    /*  B                     C                      D */
    {G_SHIFT,              G_SPARSE | G_DUB,      G_OPEN | G_BRIGHT},     /* ro:MINImal: moved, spaced, opened */
    {G_BASSUP | G_HAT16,   G_TOMS,                G_OPEN | G_BRIGHT},     /* suom1saundi: rolling, the toms, lifted */
    {G_HAT16,              G_TOMS | G_DUB,        G_BRIGHT | G_BASSUP},   /* FRE3tek: driving, tribal, the acid up */
    {G_HAT16 | G_GHOST,    G_TOMS,                G_OPEN | G_BRIGHT},     /* schr4nz: rumbling, the metal, open */
    {G_DARK | G_DUB,       G_SPARSE | G_SHIFT,    G_HALF | G_DUB},        /* psydub: darker, emptier, half time */
    {G_GHOST | G_KSYNC,    G_HAT16 | G_BASSUP,    G_HALF | G_DARK},       /* neur0funk: ghosts, the roller, half time */
    {G_SHIFT,              G_GHOST,               G_BRIGHT},              /* (fr3i's tracks 5 and 6) */
    {G_DARK | G_SHIFT,     G_DUB | G_SPARSE,      G_HAT16 | G_BRIGHT},    /* dubt3ch: deeper, drowned, the shaker */
    {G_KSYNC | G_SHIFT,    G_GHOST | G_BASSUP,    G_DARK | G_KSYNC},      /* el3ctro: broken, answered, colder */
    {G_GHOST | G_SHIFT,    G_HAT16 | G_BASSUP,    G_KSYNC | G_OPEN},      /* 2st3p: shuffled, bouncing, pushed */
};
static uint8_t addv(uint8_t v, int by) { int x = (int)v + by; return (uint8_t)(x < 0 ? 0 : x > 127 ? 127 : x); }
static int melodic(const romi_track_t *tr)
{
    return tr->engine == ROMI_ENG_STAB || tr->engine == ROMI_ENG_PIIP || tr->engine == ROMI_ENG_VOX;
}
static void genre_var(romi_pattern_t *d, int k)
{
    int t;
    uint32_t i, n;
    for (t = 0; t < ROMI_TRACKS; t++) {
        romi_track_t *tr = &d->tr[t];
        uint32_t op = GVAR[GS(t)][k - 1], len = tr->len ? tr->len : 1u;
        if (t == ROMI_KICK) {
            if ((op & G_HALF) && len == 16u) {
                tr->step[4].flags = tr->step[12].flags = 0;
                if (GS(t) == 5) {       /* neur0funk: the snare from 2 and 4 to the 3 */
                    romi_track_t *sn = &d->tr[ROMI_PERC];
                    if (sn->len == 16u && (sn->step[4].flags & ROMI_ST_ON)) {
                        sn->step[8] = sn->step[4];
                        sn->step[8].flags |= ROMI_ST_ACC;
                        sn->step[4].flags = sn->step[12].flags = 0;
                    }
                }
            }
            if ((op & G_KSYNC) && len == 16u && !(tr->step[10].flags & ROMI_ST_ON)) {
                tr->step[10] = tr->step[0];
                tr->step[10].flags = ROMI_ST_ON;
                tr->step[10].chance = 75;
            }
        } else if (t == ROMI_SUB) {
            if (op & G_BASSUP)
                for (i = len; i-- > 0;)
                    if (tr->step[i].flags & ROMI_ST_ON) {
                        if (i && tr->step[i].note + 12 <= ROMI_NOTE_MAX) {
                            tr->step[i].note = (int8_t)(tr->step[i].note + 12);
                            tr->slide |= (uint16_t)(1u << i);
                        }
                        break;
                    }
            if (op & G_DARK)
                tr->p[1] = addv(tr->p[1], -14);
        } else if (t == ROMI_HAT) {
            if (op & G_HAT16)
                for (i = 1; i < len; i += 2)
                    if (!(tr->step[i].flags & ROMI_ST_ON)) {
                        tr->step[i].flags = ROMI_ST_ON;
                        tr->step[i].chance = 60;
                        tr->step[i].note = 0;
                        tr->step[i].cond = 0;
                    }
            if (op & G_OPEN)
                for (i = 2; i < len; i += 4)
                    if (tr->step[i].flags & ROMI_ST_ON)
                        tr->step[i].flags |= ROMI_ST_ACC;
            if (op & G_BRIGHT)
                tr->p[1] = addv(tr->p[1], 12);
        } else {                        /* the percussion, tracks 5 and 6 */
            int mel = t >= ROMI_STAB && melodic(tr);
            if ((op & G_GHOST) && t == ROMI_PERC)
                for (i = 3; i < len; i += 4)
                    if (!(tr->step[i].flags & ROMI_ST_ON)) {
                        tr->step[i].flags = ROMI_ST_ON;
                        tr->step[i].chance = 50;
                        tr->step[i].note = tr->step[(i + 1u) % len].note;
                        tr->step[i].cond = 0;
                    }
            if ((op & G_SHIFT) && mel && track_used(tr))
                turn_loop(tr, 2);
            if (op & G_DUB)
                tr->dly = addv(tr->dly, 30);
            if (op & G_DARK) {
                tr->p[1] = addv(tr->p[1], -16);
                if (tr->fcut < 127 && tr->fres < 40)   /* (a resonant one stays: lower, it would ring on the tones) */
                    tr->fcut = addv(tr->fcut, -16);
            }
            if ((op & G_BRIGHT) && mel)
                tr->p[1] = addv(tr->p[1], 14);
            if (op & G_SPARSE)
                for (n = 0, i = 0; i < len; i++)
                    if ((tr->step[i].flags & ROMI_ST_ON) && !(tr->step[i].flags & ROMI_ST_ACC) && n++ % 2u)
                        tr->step[i].flags = 0;
            if ((op & G_TOMS) && t == ROMI_PERC && len == 16u)
                for (i = 12; i < 16; i++) {
                    tr->step[i].flags = (uint8_t)(ROMI_ST_ON | (i == 15u ? ROMI_ST_ACC : 0u));
                    tr->step[i].note = (int8_t)scale_note((int)(i - 12u) * 2);
                    tr->step[i].chance = 0;
                    tr->step[i].cond = 0;
                }
        }
    }
}

static void derive(int k)                           /* pattern k (1..3: B..D) made from A */
{
    romi_pattern_t *d = &R.prj.pat[k];
    *d = *BASE;
    vr_state = ((uint32_t)R.prj.var_seed[k - 1] << 4 | (uint32_t)k) * 2654435761u | 1u;
    xs32(&vr_state);
    if (k == 1)
        vary(d);
    else if (k == 2)
        rolls(d);
    else
        to_key(d);
    genre_var(d, k);
}
static void derive_all(void)
{
    int k;
    for (k = 1; k < ROMI_PATTERNS; k++)
        derive(k);
    R.base_changed = 0;
}
static void new_seeds(void)
{
    int k;
    for (k = 0; k < 3; k++)
        R.prj.var_seed[k] = (uint16_t)(xs32(&R.ui_rng) >> 8);
}

/* the EUCLID page: hits spread as evenly as the loop allows, rotated; the notes stay */
static void apply_euclid(int t)
{
    romi_track_t *tr = &EDT->tr[t];
    uint32_t i, n = 0, len = tr->len ? tr->len : 1u, racc = 0;
    if (tr->eu_hits > len)
        tr->eu_hits = (uint8_t)len;
    if (tr->eu_rot >= len)
        tr->eu_rot = (uint8_t)(len - 1u);
    for (i = 0; i < ROMI_STEPS; i++)
        tr->step[i].flags = 0;
    for (i = 0; i < len; i++)
        if (i * tr->eu_hits % len < tr->eu_hits) {
            uint32_t acc = tr->eu_acc == 5u ? (urand(3) == 0 ? ROMI_ST_ACC : 0u)   /* RANDOM: newly thrown on each turn */
                         : tr->eu_acc && n % tr->eu_acc == 0u ? ROMI_ST_ACC : 0u;
            racc |= acc;
            tr->step[(i + tr->eu_rot) % len].flags = (uint8_t)(ROMI_ST_ON | acc);
            tr->step[(i + tr->eu_rot) % len].chance = tr->eu_prob >= 100u ? 0u : tr->eu_prob;   /* stepless, 1..100 % */
            n++;
        }
    if (tr->eu_acc == 5u && !racc && n) {   /* RANDOM: one accent at least */
        uint32_t k = urand(n);
        for (i = 0; i < len; i++)
            if ((tr->step[i].flags & ROMI_ST_ON) && k-- == 0u) {
                tr->step[i].flags |= ROMI_ST_ACC;
                break;
            }
    }
}

static void mutate_track(int t)
{
    romi_track_t *tr = &EDT->tr[t];
    uint32_t i = urand(tr->len ? tr->len : 1u), kind = urand(4);
    romi_step_t *st = &tr->step[i];
    if (t == ROMI_KICK && (i & 3u) == 0u)
        kind = 1;                       /* the four on the floor stays; its probability does not change either */
    if (kind == 0) {
        if (st->flags & ROMI_ST_ON)
            st->flags = (uint8_t)(st->flags & ~ROMI_ST_ON);
        else
            set_step(tr, i, 0, 1 + (int)urand(3), st->note);
    } else if (kind == 1 && t != ROMI_KICK) {
        if (st->flags & ROMI_ST_ON) {
            int c = (int)ROMI_CHANCE(st) + (int)urand(41) - 20;   /* nudged, stepless */
            st->chance = (uint8_t)(c >= 100 ? 0 : c < 10 ? 10 : c);
        }
    } else if (kind == 2) {
        if ((st->flags & ROMI_ST_ON) && t != ROMI_KICK && t != ROMI_HAT && t != ROMI_CLICK) {
            int nn = scale_step(st->note, urand(2) ? 1 : -1);   /* one scale step, so the line stays a line */
            if (nn >= -12 && nn <= 19)
                st->note = (int8_t)nn;
        }
    } else if (st->flags & ROMI_ST_ON) {
        st->flags ^= ROMI_ST_ACC;
    }
}

static void rotate_track(int t, int dir)
{
    romi_track_t *tr = &EDT->tr[t];
    uint32_t i, n = tr->len;
    romi_step_t s;
    if (n < 2u)
        return;
    if (dir > 0) {
        s = tr->step[n - 1u];
        for (i = n - 1u; i > 0; i--)
            tr->step[i] = tr->step[i - 1u];
        tr->step[0] = s;
    } else {
        s = tr->step[0];
        for (i = 0; i + 1u < n; i++)
            tr->step[i] = tr->step[i + 1u];
        tr->step[n - 1u] = s;
    }
}

/* an engine's sound on track 5 or 6: its first and second page, level, pan, sends and glide */
static void engine_sound(romi_track_t *tr, int en)
{
    static const uint8_t D[ROMI_NENG][13] = {
        /* p0   p1   p2   p3 level pan  dly  rev  q0  q1  q2  q3 glide */
        {  66,  80,  30,  40,  78,  64,  70,  60, 24, 38,  0,  0,  24},   /* STAB: decay bright chord detune */
        {  40,  78,  84,  90,  86,  64,  40,  30, 24,  0,  0,  0,   0},   /* CLICK: decay freq reso scatter */
        {  30,  46,  40,  30,  76,  80,  70,  40, 24, 64,  0,  0,   0},   /* PIIP: wave decay arp vibrato | SPEED */
        {   1,  56,  77,  40,  80,  64,  20,  50, 24,  0,  0,  0,   0},   /* NOISE: CLAP, tail 150 ms, 1.3 kHz */
        {  48,  40,  52,  30,  84,  56,  50,  52, 24, 20, 10,  0,  20},   /* VOX: vowel (O..A) glide decay breath */
    };
    const uint8_t *d = D[en % ROMI_NENG];
    int i;
    tr->engine = (uint8_t)(en % ROMI_NENG);
    for (i = 0; i < 4; i++) {
        tr->p[i] = d[i];
        tr->q[i] = d[8 + i];
    }
    tr->level = d[4];
    tr->pan = d[5];
    tr->dly = d[6];
    tr->rev = d[7];
    tr->glide = d[12];
}

static void pattern_defaults_g(romi_pattern_t *p, int st)   /* as genre st starts (never R.prj.style changed for
                                                             * it: the audio reads it at any moment) */
{
    static const uint8_t DEF[ROMI_TRACKS][8] = {
        /* p0   p1   p2   p3  level pan  dly  rev */
        {  44,  62,  70,  30,  92,  64,   0,   0},   /* kick: tune decay punch drive (level 92: 72 %) */
        {  70,  40,   0,  45, 104,  64,   0,   0},   /* sub: decay fm ratio glide (no boost of its own: the low end
                                                       * is the master's BASS, GROOVE 2) */
        {  42,  70,  80,  64,  90,  74,  18,  20},   /* hat: decay tone metal open */
        {   0,  12,  40,  16,  78,  46,  50,  40},   /* perc: decay fm ratio bend (in the back: the shortest, little
                                                       * FM, less bend, level 78: 61 %) */
        {  66,  80,  30,  40,  78,  64,  70,  60},   /* stab: decay bright chord detune (bright 80: in the 1-3 kHz,
                                                       * the presence the rest leaves free) */
        {  40,  78,  84,  90,  86,  64,  40,  30},   /* click: decay freq reso scatter */
    };
    int t, i;
    for (t = 0; t < ROMI_TRACKS; t++) {
        romi_track_t *tr = &p->tr[t];
        for (i = 0; i < 4; i++)
            tr->p[i] = DEF[t][i];
        tr->level = DEF[t][4];
        tr->pan = DEF[t][5];
        tr->dly = DEF[t][6];
        tr->rev = DEF[t][7];
        tr->mute = 0;
        tr->eu_hits = tr->eu_rot = tr->eu_acc = tr->dep_src = tr->dep_mode = 0;
        tr->tshift = 0;
        tr->follow = t == ROMI_SUB ? ROMI_STAB + 1 : 0;   /* the bass follows the stab's chords */
        tr->slide = 0;
        tr->glide = t == ROMI_STAB ? 24 : 0;          /* the stab: a short glide between overlapping chords */
        tr->acc_src = tr->lfo_rst = tr->env_src = 0;
        tr->env_depth = 0;
        tr->env_tgt = 4;                              /* (the level, once a source is chosen) */
        tr->sl_mode = 0;                              /* SLICE off; when turned on: 1/64 or 1/48, some chance, most */
        tr->sl_rate = 64;
        tr->sl_rand = 40;
        tr->sl_mix = 100;
        tr->slfo.rate = 4;                            /* SLICE's LFO: a bar, off until turned, on RATE */
        tr->slfo.depth = 0;
        tr->slfo.target = 0;
        tr->slfo.shape = 0;
        tr->fcut = 127;                               /* FILTER: open, a low-pass that does nothing until turned */
        tr->fres = 0;
        tr->fmode = 0;
        tr->fenv = 0;
        tr->engine = 0;
        {   /* SOUND 2: as the sound was before it had the page (kick click 0.25, pitch 22 ms; sub FM 60 ms; perc
             * bend 12 ms; stab attack 2.3 ms); no pitch, drive or crush */
            static const uint8_t Q[ROMI_TRACKS][4] = {{24, 68, 79, 0}, {24, 82, 0, 0}, {24, 0, 0, 0},
                                                      {24, 64, 0, 0}, {24, 38, 0, 0}, {24, 0, 0, 0}};
            for (i = 0; i < 4; i++)
                tr->q[i] = Q[t][i];
        }
        for (i = 0; i < ROMI_LFOS; i++) {
            tr->lfo[i].rate = (uint8_t)(i ? 6 : 4);   /* 1 bar, 4 bars */
            tr->lfo[i].depth = 0;                     /* off until turned */
            tr->lfo[i].target = (uint8_t)(i ? 5 : 1); /* the second parameter (mostly a decay or brightness), pan */
            tr->lfo[i].shape = 0;
        }
        tr->eu_prob = 100;
        tr->sc = t == ROMI_KICK ? 0 : 127;  /* (the sub ducks as all: its low end is the BASS knob's) */
        tr->len = 16;
        for (i = 0; i < ROMI_STEPS; i++) {
            tr->step[i].flags = 0;
            tr->step[i].note = 0;
            step_plain(&tr->step[i]);
        }
    }
#if ROMI_SUOMI
    if (st >= 7) {                      /* dubt3ch, el3ctro, 2st3p: their borrowed voices set as they start */
        new_defaults(p, st);
        return;
    }
    if (st == 1)
        su_defaults(p);
    else if (st == 2)
        tek_defaults(p);
    else if (st == 3)
        sch_defaults(p);
    else if (st == 4)
        psy_defaults(p);
    else if (st == 5)
        neu_defaults(p);
#endif
    /* tracks 5 and 6: ro:MINImal starts with STAB and CLICK, suom1saundi with PIIP and CLICK, FRE3tek with PIIP and
     * NOISE, schr4nz with NOISE (a clap) and PIIP */
    engine_sound(&p->tr[ROMI_STAB], st == 3 ? ROMI_ENG_NOISE : st && st != 4 && st != 5 ? ROMI_ENG_PIIP : ROMI_ENG_STAB);
    engine_sound(&p->tr[ROMI_CLICK], st == 2 || st == 5 ? ROMI_ENG_NOISE : st == 3 || st == 4 ? ROMI_ENG_PIIP : ROMI_ENG_CLICK);
#if ROMI_SUOMI
    if (st == 2)
        tek_engines(p);                 /* the screech and the sirens */
    else if (st == 3)
        sch_engines(p);                 /* the clap and the alarm */
    else if (st == 4)
        psy_engines(p);                 /* the dub chord and the ping */
    else if (st == 5)
        neu_engines(p);                 /* the stab and the riser */
#endif
}

/* the pattern as the style starts it; fr3i: each of tracks 1..4 as its genre starts it, 5 and 6 as ro:MINImal's */
static void pattern_defaults(romi_pattern_t *p)
{
#if ROMI_SUOMI
    if (FREI) {
        static romi_pattern_t g;        /* (static: not on a small stack) */
        int t, k;
        pattern_defaults_g(p, 0);
        for (k = 1; k < NGENRE; k++)
            for (t = 0; t < 4; t++)
                if (R.prj.vg[t] == k && k != 6) {
                    pattern_defaults_g(&g, k);
                    for (t = 0; t < 4; t++)
                        if (R.prj.vg[t] == k)
                            p->tr[t] = g.tr[t];
                    break;
                }
        return;
    }
#endif
    pattern_defaults_g(p, (int)STYLE);
}

/* --------------------------------------------------------------- project --- */
static void prj_sanitize(romi_project_t *p)
{
    int a, t, i;
#define LIM(v, lo, hi) do { if ((v) < (lo)) (v) = (lo); if ((v) > (hi)) (v) = (hi); } while (0)
    LIM(p->bpm, 70, 200);
    LIM(p->swing, 50, 75);
    for (a = 0; a < ROMI_PATTERNS; a++) {
        LIM(p->pp[a].len, 1, 16);
        LIM(p->pp[a].swing, 49, 75);
        LIM(p->pp[a].transp, 0, 24);
        LIM(p->pp[a].dens, 0, 127);
        LIM(p->pp[a].fill, 0, ROMI_FILLS - 1);
    }
    LIM(p->drift, 0, 127);
    LIM(p->duck, 0, 127);
    LIM(p->root, 24, 47);
    LIM(p->scale, 0, NSCALES - 1);
    LIM(p->dly_time, 0, 2);
    LIM(p->dly_fb, 0, 127);
    LIM(p->rev_size, 0, 127);
    LIM(p->rev_damp, 0, 127);
    LIM(p->clock_out, 0, 2);
    LIM(p->cur_pat, 0, ROMI_PATTERNS - 1);
    LIM(p->chain, 0, 4);
    LIM(p->mode, 0, 1);
    LIM(p->style, 0, ROMI_SUOMI ? NGENRE - 1 : 0);
    for (t = 0; t < 4; t++) {
        LIM(p->vg[t], 0, ROMI_SUOMI ? NGENRE - 1 : 0);
        p->vg[t] = (uint8_t)NOT6(p->vg[t]);
    }
    LIM(p->work, 0, 1);
    LIM(p->air, 0, 127);
    LIM(p->order, 0, 2);
    LIM(p->sc_src, 0, ROMI_TRACKS - 1);
    LIM(p->sc_rel, 0, 127);
    for (a = 0; a < ROMI_PATTERNS; a++)
        for (t = 0; t < ROMI_TRACKS; t++) {
            romi_track_t *tr = &p->pat[a].tr[t];
            LIM(tr->len, 1, ROMI_STEPS);
            LIM(tr->mute, 0, 1);
            LIM(tr->level, 0, 127);
            LIM(tr->pan, 0, 127);
            LIM(tr->dly, 0, 127);
            LIM(tr->rev, 0, 127);
            LIM(tr->sc, 0, 127);
            LIM(tr->dep_src, 0, ROMI_TRACKS);
            LIM(tr->dep_mode, 0, 2);
            LIM(tr->tshift, -8, 8);
            LIM(tr->follow, 0, ROMI_TRACKS);
            LIM(tr->glide, 0, 127);
            LIM(tr->acc_src, 0, ROMI_TRACKS);
            LIM(tr->lfo_rst, 0, ROMI_TRACKS);
            LIM(tr->env_src, 0, ROMI_TRACKS);
            LIM(tr->env_tgt, 0, 13);
            LIM(tr->sl_mode, 0, t >= SL_FIRST ? 3 : 0);
            LIM(tr->sl_rate, 0, 127);
            LIM(tr->sl_rand, 0, 127);
            LIM(tr->sl_mix, 0, 127);
            LIM(tr->engine, 0, t >= ROMI_STAB ? ROMI_NENG - 1 : 0);
            LIM(tr->fcut, 0, 127);
            LIM(tr->fres, 0, 127);
            LIM(tr->fmode, 0, 2);
            LIM(tr->fenv, -64, 63);
            LIM(tr->slfo.rate, 0, 8);
            LIM(tr->slfo.target, 0, 2);
            LIM(tr->slfo.shape, 0, 4);
            if (tr->slfo.depth < -64)
                tr->slfo.depth = -64;
            if (tr->env_depth < -64)
                tr->env_depth = -64;
            for (i = 0; i < ROMI_STEPS; i++)
                if (tr->step[i].cond >= ROMI_NCOND)
                    tr->step[i].cond = 0;
            for (i = 0; i < ROMI_LFOS; i++) {
                LIM(tr->lfo[i].rate, 0, 8);
                LIM(tr->lfo[i].depth, -64, 63);
                LIM(tr->lfo[i].target, 0, 13);
                LIM(tr->lfo[i].shape, 0, 4);
            }
            LIM(tr->eu_hits, 0, tr->len);
            LIM(tr->eu_rot, 0, tr->len - 1);
            LIM(tr->eu_prob, 1, 100);
            LIM(tr->eu_acc, 0, 5);
            for (i = 0; i < 4; i++)
                LIM(tr->p[i], 0, 127);
            LIM(tr->q[0], 0, 48);
            for (i = 1; i < 4; i++)
                LIM(tr->q[i], 0, 127);
            for (i = 0; i < ROMI_STEPS; i++) {
                int k;
                LIM(tr->step[i].note, ROMI_NOTE_MIN, ROMI_NOTE_MAX);
                LIM(tr->step[i].shift, -ROMI_SHIFT_MAX, ROMI_SHIFT_MAX);
                for (k = 0; k < 8; k++)
                    LIM(tr->step[i].lock[k], 0, 128);
                if (tr->step[i].lock[4] > 49)
                    tr->step[i].lock[4] = 49;
            }
        }
#undef LIM
}

static int lock_count_track(const romi_track_t *tr)
{
    int i, k, n = 0;
    for (i = 0; i < ROMI_STEPS; i++)
        for (k = 0; k < 8; k++)
            n += tr->step[i].lock[k] != 0;
    return n;
}
static int lock_count(const romi_pattern_t *p)
{
    int t, n = 0;
    for (t = 0; t < ROMI_TRACKS; t++)
        n += lock_count_track(&p->tr[t]);
    return n;
}

/* ---- the store: packed objects, byte by byte (no struct dumped: the layout is the format) ----
 *   header   'R' 'M' kind ('S' settings, 'P' a pattern) version index
 *   settings bpm swing drift duck root scale dly_time dly_fb rev_size rev_damp clock_out cur_pat chain sc_src sc_rel
 *   pattern  per track: len mute p0..p3 level pan dly rev eu_hits eu_rot eu_prob eu_acc sc dep_src tshift dep_mode
 *            follow, its two LFOs (rate depth target shape each), q0..q3 (SOUND 2), slide (2 bytes, little-endian),
 *            glide (version 14 on; 13 had neither), acc_src lfo_rst env_src env_depth env_tgt (15 on), sl_mode sl_rate sl_rand sl_mix (18 on),
 *            engine, SLICE's LFO rate depth target shape (19 on), then its
 *            16 steps, two
 *            bytes each:
 *              b0 = flags (on, accent, ratchet: bits 7, 6, 1..0) | shift's high bits << 2
 *              b1 = note + 32 (6 bits) | shift's low bits << 6          (shift stored + 8: 1..15)
 *              b2 = chance (0: sure, 1..100 %)   (version 13: no b2; b0 bits 5..4 the chance in four steps)
 *              b3 = trig condition               (version 15 on)
 *            then the locks: their count, and each as track << 4 | step, parameter, value
 *   trailer  Adler-32 of all before it, little-endian */
static uint32_t adler(const uint8_t *b, uint32_t n)
{
    uint32_t i, a = 1, c = 0;
    for (i = 0; i < n; i++) {
        a = (a + b[i]) % 65521u;
        c = (c + a) % 65521u;
    }
    return c << 16 | a;
}

static uint32_t pack(int obj, uint8_t *d)   /* d holds ROMI_OBJ_MAX bytes; returns the length */
{
    uint32_t n = 0, sum;
    int t, i, k;
    d[n++] = 'R';
    d[n++] = 'M';
    d[n++] = obj ? 'P' : 'S';
    d[n++] = (uint8_t)ROMI_VERSION;
    d[n++] = (uint8_t)(obj ? obj - 1 : 0);
    if (!obj) {
        const romi_project_t *p = &R.prj;
        d[n++] = p->bpm; d[n++] = p->swing; d[n++] = p->drift; d[n++] = p->duck; d[n++] = p->root;
        d[n++] = p->scale; d[n++] = p->dly_time; d[n++] = p->dly_fb; d[n++] = p->rev_size; d[n++] = p->rev_damp;
        d[n++] = p->clock_out; d[n++] = p->cur_pat; d[n++] = p->chain; d[n++] = p->sc_src; d[n++] = p->sc_rel;
        for (k = 0; k < 3; k++) {
            d[n++] = (uint8_t)p->var_seed[k];
            d[n++] = (uint8_t)(p->var_seed[k] >> 8);
        }
        d[n++] = p->mode;
        d[n++] = p->order;
        d[n++] = p->style;
        d[n++] = p->filter;
        d[n++] = p->bass;
        d[n++] = p->work;
        d[n++] = p->air;
        for (k = 0; k < 4; k++)
            d[n++] = p->vg[k];          /* fr3i: the genre of each of tracks 1..4 (24 on) */
        for (k = 0; k < ROMI_PATTERNS; k++) {   /* each pattern's own properties (25 on) */
            d[n++] = p->pp[k].len; d[n++] = p->pp[k].swing; d[n++] = p->pp[k].transp; d[n++] = p->pp[k].dens;
            d[n++] = p->pp[k].fill;
        }
    } else {
        const romi_pattern_t *pt = &R.prj.pat[obj - 1];
        uint32_t nl = 0, at;
        for (t = 0; t < ROMI_TRACKS; t++) {
            const romi_track_t *tr = &pt->tr[t];
            d[n++] = tr->len; d[n++] = tr->mute;
            for (k = 0; k < 4; k++)
                d[n++] = tr->p[k];
            d[n++] = tr->level; d[n++] = tr->pan; d[n++] = tr->dly; d[n++] = tr->rev;
            d[n++] = tr->eu_hits; d[n++] = tr->eu_rot; d[n++] = tr->eu_prob; d[n++] = tr->eu_acc;
            d[n++] = tr->sc; d[n++] = tr->dep_src; d[n++] = (uint8_t)tr->tshift; d[n++] = tr->dep_mode;
            d[n++] = tr->follow;
            for (k = 0; k < ROMI_LFOS; k++) {
                d[n++] = tr->lfo[k].rate; d[n++] = (uint8_t)tr->lfo[k].depth;
                d[n++] = tr->lfo[k].target; d[n++] = tr->lfo[k].shape;
            }
            for (k = 0; k < 4; k++)
                d[n++] = tr->q[k];
            d[n++] = (uint8_t)tr->slide; d[n++] = (uint8_t)(tr->slide >> 8); d[n++] = tr->glide;
            d[n++] = tr->acc_src; d[n++] = tr->lfo_rst; d[n++] = tr->env_src; d[n++] = (uint8_t)tr->env_depth;
            d[n++] = tr->env_tgt;
            d[n++] = tr->sl_mode; d[n++] = tr->sl_rate; d[n++] = tr->sl_rand; d[n++] = tr->sl_mix;
            d[n++] = tr->engine; d[n++] = tr->slfo.rate; d[n++] = (uint8_t)tr->slfo.depth; d[n++] = tr->slfo.target;
            d[n++] = tr->slfo.shape;
            d[n++] = tr->fcut; d[n++] = tr->fres; d[n++] = tr->fmode; d[n++] = (uint8_t)tr->fenv;   /* (23 on) */
            for (i = 0; i < ROMI_STEPS; i++) {
                const romi_step_t *st = &tr->step[i];
                uint32_t sh = (uint32_t)(st->shift + 8), nt = (uint32_t)(st->note - ROMI_NOTE_MIN);
                d[n++] = (uint8_t)((st->flags & 0xC3u) | ((sh >> 2) & 3u) << 2);
                d[n++] = (uint8_t)((nt & 0x3Fu) | (sh & 3u) << 6);
                d[n++] = st->chance;
                d[n++] = st->cond;
            }
        }
        at = n++;                       /* the count, once known */
        for (t = 0; t < ROMI_TRACKS; t++)
            for (i = 0; i < ROMI_STEPS; i++)
                for (k = 0; k < 8; k++)
                    if (pt->tr[t].step[i].lock[k] && nl < ROMI_MAX_LOCKS) {
                        d[n++] = (uint8_t)(t << 4 | i);
                        d[n++] = (uint8_t)k;
                        d[n++] = (uint8_t)(pt->tr[t].step[i].lock[k] - 1u);
                        nl++;
                    }
        d[at] = (uint8_t)nl;
    }
    sum = adler(d, n);
    d[n++] = (uint8_t)sum; d[n++] = (uint8_t)(sum >> 8); d[n++] = (uint8_t)(sum >> 16); d[n++] = (uint8_t)(sum >> 24);
    return n;
}

static uint8_t pk[ROMI_OBJ_MAX];        /* (static: not on the stack of a small device; main loop only) */

uint32_t romi_store_get(int obj, void *dst, uint32_t max)
{
    uint32_t n, i;
    if (obj < 0 || obj >= ROMI_NOBJ)
        return 0;
    n = pack(obj, pk);
    if (n > max)
        return 0;
    for (i = 0; i < n; i++)
        ((uint8_t *)dst)[i] = pk[i];
    return n;
}

int romi_store_set(int obj, const void *src, uint32_t len)
{
    static romi_pattern_t in;
    const uint8_t *b = (const uint8_t *)src;
    /* older versions load: 13 without slide and glide, steps of 2 bytes; 14 without the links of 15 (accent,
     * restart, ENV) and the trig conditions, steps of 3 bytes */
    uint32_t ver = len > 3u ? b[3] : 0u, old = ver == 13u, v14 = ver == 14u, v15 = ver == 15u;
    uint32_t want = obj ? 5u + ROMI_TRACKS * (19u + 4u * ROMI_LFOS + 4u + (old ? 0u : 3u) + (old || v14 ? 0u : 5u) + (ver >= 18u ? 4u : 0u) + (ver >= 19u ? 5u : 0u) + (ver >= 23u ? 4u : 0u) +
                                              (old ? 2u : v14 ? 3u : 4u) * ROMI_STEPS) + 1u
                        : 5u + (ver >= 25u ? 52u : ver >= 24u ? 32u : ver >= 22u ? 28u : ver >= 21u ? 27u : ver >= 20u ? 26u : ver >= 16u ? 24u : 23u), n = 5, nl, j;   /* (16: the style; 20: the
                                                                           * master's filter and bass) */
    int t, i, k;
    if (obj < 0 || obj >= ROMI_NOBJ || len < want + 4u || len > ROMI_OBJ_MAX)
        return -1;
    if (b[0] != 'R' || b[1] != 'M' || b[2] != (obj ? 'P' : 'S') || (b[3] != ROMI_VERSION && !old && !v14 && !v15 && ver != 16u && ver != 17u && ver != 18u && ver != 19u &&
         ver != 20u && ver != 21u && ver != 22u && ver != 23u && ver != 24u) ||
        b[4] != (obj ? obj - 1 : 0))
        return -2;
    if (obj)
        want += 3u * b[want - 1u];
    if (len != want + 4u || adler(b, want) != ((uint32_t)b[want] | (uint32_t)b[want + 1u] << 8 |
                                               (uint32_t)b[want + 2u] << 16 | (uint32_t)b[want + 3u] << 24))
        return -3;
    if (!obj) {
        romi_project_t *p = &R.prj;
        p->bpm = b[n++]; p->swing = b[n++]; p->drift = b[n++]; p->duck = b[n++]; p->root = b[n++];
        p->scale = b[n++]; p->dly_time = b[n++]; p->dly_fb = b[n++]; p->rev_size = b[n++]; p->rev_damp = b[n++];
        p->clock_out = b[n++]; p->cur_pat = b[n++]; p->chain = b[n++]; p->sc_src = b[n++]; p->sc_rel = b[n++];
        for (k = 0; k < 3; k++, n += 2)
            p->var_seed[k] = (uint16_t)(b[n] | b[n + 1] << 8);
        p->mode = b[n++];
        p->order = b[n++];
        p->style = ver >= 16u ? b[n++] : 0u;    /* (before 16: ro:MINImal) */
        p->filter = ver >= 20u ? b[n++] : 64u;
        p->bass = ver >= 20u ? b[n++] : 0u;
        p->work = ver >= 21u ? b[n++] : 0u;     /* (before 21: LIVE) */
        p->air = ver >= 22u ? b[n++] : 40u;     /* (before 22: the default) */
        for (k = 0; k < 4; k++)
            p->vg[k] = ver >= 24u ? b[n++] : 0u;   /* (before 24: no fr3i) */
        for (k = 0; k < ROMI_PATTERNS; k++)    /* (before 25: as a pattern always was) */
            if (ver >= 25u) {
                p->pp[k].len = b[n++]; p->pp[k].swing = b[n++]; p->pp[k].transp = b[n++]; p->pp[k].dens = b[n++];
                p->pp[k].fill = b[n++];
            } else {
                p->pp[k].len = 16;
                p->pp[k].swing = 49;
                p->pp[k].transp = 12;
                p->pp[k].dens = 64;
                p->pp[k].fill = 0;
            }
    } else {
        for (t = 0; t < ROMI_TRACKS; t++) {
            romi_track_t *tr = &in.tr[t];
            tr->len = b[n++]; tr->mute = b[n++];
            for (k = 0; k < 4; k++)
                tr->p[k] = b[n++];
            tr->level = b[n++]; tr->pan = b[n++]; tr->dly = b[n++]; tr->rev = b[n++];
            tr->eu_hits = b[n++]; tr->eu_rot = b[n++]; tr->eu_prob = b[n++]; tr->eu_acc = b[n++];
            if (ver < 17u)                  /* before 17: the EUCLID chance in four steps, 0..3 for 25..100 % */
                tr->eu_prob = (uint8_t)(25u * ((tr->eu_prob & 3u) + 1u));
            tr->sc = b[n++]; tr->dep_src = b[n++]; tr->tshift = (int8_t)b[n++]; tr->dep_mode = b[n++];
            tr->follow = b[n++];
            for (k = 0; k < ROMI_LFOS; k++) {
                tr->lfo[k].rate = b[n++]; tr->lfo[k].depth = (int8_t)b[n++];
                tr->lfo[k].target = b[n++]; tr->lfo[k].shape = b[n++];
            }
            for (k = 0; k < 4; k++)
                tr->q[k] = b[n++];
            if (old) {
                tr->slide = 0;
                tr->glide = t == ROMI_STAB ? 24 : 0;
            } else {
                tr->slide = (uint16_t)(b[n] | b[n + 1] << 8);
                tr->glide = b[n + 2];
                n += 3;
            }
            if (old || v14) {
                tr->acc_src = tr->lfo_rst = tr->env_src = 0;
                tr->env_depth = 0;
                tr->env_tgt = 4;
            } else {
                tr->acc_src = b[n]; tr->lfo_rst = b[n + 1]; tr->env_src = b[n + 2];
                tr->env_depth = (int8_t)b[n + 3]; tr->env_tgt = b[n + 4];
                n += 5;
            }
            if (ver >= 18u) {               /* SLICE (18 on) */
                tr->sl_mode = b[n]; tr->sl_rate = b[n + 1]; tr->sl_rand = b[n + 2]; tr->sl_mix = b[n + 3];
                n += 4;
            } else {
                tr->sl_mode = 0;
                tr->sl_rate = 64;
                tr->sl_rand = 40;
                tr->sl_mix = 100;
            }
            if (ver >= 19u) {               /* the engine, SLICE's LFO (19 on) */
                tr->engine = b[n];
                tr->slfo.rate = b[n + 1]; tr->slfo.depth = (int8_t)b[n + 2]; tr->slfo.target = b[n + 3];
                tr->slfo.shape = b[n + 4];
                n += 5;
            } else {                        /* before: the style's engines */
                tr->engine = t == ROMI_STAB ? (STYLE ? ROMI_ENG_PIIP : ROMI_ENG_STAB) : t == ROMI_CLICK ? ROMI_ENG_CLICK : 0;
                tr->slfo.rate = 4;
                tr->slfo.depth = 0;
                tr->slfo.target = 0;
                tr->slfo.shape = 0;
            }
            if (ver >= 23u) {               /* the track's FILTER (23 on) */
                tr->fcut = b[n]; tr->fres = b[n + 1]; tr->fmode = b[n + 2]; tr->fenv = (int8_t)b[n + 3];
                n += 4;
            } else {
                tr->fcut = 127;
                tr->fres = 0;
                tr->fmode = 0;
                tr->fenv = 0;
            }
            for (i = 0; i < ROMI_STEPS; i++) {
                romi_step_t *st = &tr->step[i];
                uint32_t b0 = b[n++], b1 = b[n++], sh = ((b0 >> 2) & 3u) << 2 | b1 >> 6;
                st->flags = (uint8_t)(b0 & 0xC3u);
                st->chance = old ? PCT[b0 >> 4 & 3u] : b[n++];
                if (st->chance > 100u)
                    st->chance = 0;
                st->cond = old || v14 ? 0u : b[n++];
                st->note = (int8_t)((int)(b1 & 0x3Fu) + ROMI_NOTE_MIN);
                st->shift = (int8_t)((int)sh - 8);
                for (k = 0; k < 8; k++)
                    st->lock[k] = 0;
            }
        }
        nl = b[n++];
        for (j = 0; j < nl; j++, n += 3) {
            uint32_t tt = b[n] >> 4, ss = b[n] & 15u, kk = b[n + 1];
            if (tt < ROMI_TRACKS && kk < 8u && b[n + 2] < 128u)
                in.tr[tt].step[ss].lock[kk] = (uint8_t)(b[n + 2] + 1u);
        }
        if (obj > 1 && !R.prj.mode) {   /* LAZY: a HARD pattern, kept aside */
            R.aside[obj - 2] = in;
            R.aside_ok |= (uint8_t)(1u << (obj - 2));
        } else {
            R.prj.pat[obj - 1] = in;
        }
        if (R.undo_pat == obj - 1)
            R.undo_ok = 0;
    }
    prj_sanitize(&R.prj);
    if (!R.prj.mode)
        derive_all();
    R.saved_sum[obj] = adler(b, want);
    R.playing = 0;
    R.pending_pat = 0xFFu;
    R.unsaved = 0;
    R.dirty = ~0u;
    return 0;
}

uint32_t romi_save_wanted(void)
{
    uint32_t mask = 0;
    int k;
    if (!R.save_wanted)
        return 0;
    R.save_wanted = 0;
    R.unsaved = 0;
    for (k = 0; k < (R.prj.mode ? ROMI_NOBJ : 2); k++) {   /* LAZY: the settings and A (B..D come from them) */
        uint32_t n = pack(k, pk);
        if (adler(pk, n - 4u) != R.saved_sum[k])
            mask |= 1u << k;
    }
    return mask;
}

void romi_store_saved(int obj)
{
    if (obj >= 0 && obj < ROMI_NOBJ) {
        uint32_t n = pack(obj, pk);
        R.saved_sum[obj] = adler(pk, n - 4u);
    }
}

/* ---- project slots: a header ('R' 'P' 'J', format 1, gen, style, tempo, the objects' count), then each object of
 * the store as it packs, its length in two bytes before it ---- */
uint32_t romi_blob_get(void *dst, uint32_t max, uint32_t gen)
{
    uint8_t *d = (uint8_t *)dst;
    uint32_t n = 13u, k, m, i;
    if (max < n)
        return 0;
    d[0] = 'R'; d[1] = 'P'; d[2] = 'J'; d[3] = 1u;
    for (i = 0; i < 4u; i++)
        d[4 + i] = (uint8_t)(gen >> (8u * i));
    d[8] = R.prj.style;
    d[9] = R.prj.bpm;
    d[10] = R.prj.cur_pat;
    d[11] = R.prj.mode;
    d[12] = (uint8_t)ROMI_NOBJ;
    for (k = 0; k < ROMI_NOBJ; k++) {
        m = pack((int)k, pk);
        if (n + 2u + m > max)
            return 0;
        d[n++] = (uint8_t)m;
        d[n++] = (uint8_t)(m >> 8);
        for (i = 0; i < m; i++)
            d[n++] = pk[i];
    }
    return n;
}

int romi_blob_head(const void *src, uint32_t len, uint32_t *gen, uint32_t *style, uint32_t *bpm)
{
    const uint8_t *b = (const uint8_t *)src;
    if (len < 13u || b[0] != 'R' || b[1] != 'P' || b[2] != 'J' || b[3] != 1u || b[12] != ROMI_NOBJ)
        return -1;
    if (gen)
        *gen = (uint32_t)b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16 | (uint32_t)b[7] << 24;
    if (style)
        *style = b[8];
    if (bpm)
        *bpm = b[9];
    return 0;
}

int romi_blob_set(const void *src, uint32_t len)
{
    const uint8_t *b = (const uint8_t *)src;
    uint32_t n = 13u, k, m, was = R.playing;
    int bad = 0;
    if (romi_blob_head(src, len, 0, 0, 0))
        return -1;
    for (k = 0; k < ROMI_NOBJ; k++) {   /* all there first: a slot cut short is not half loaded */
        if (n + 2u > len)
            return -2;
        m = (uint32_t)b[n] | (uint32_t)b[n + 1] << 8;
        if (n + 2u + m > len)
            return -2;
        n += 2u + m;
    }
    for (n = 13u, k = 0; k < ROMI_NOBJ; k++) {
        m = (uint32_t)b[n] | (uint32_t)b[n + 1] << 8;
        bad |= romi_store_set((int)k, b + n + 2u, m) != 0;   /* (each on its own, as at power-on) */
        n += 2u + m;
    }
    R.undo_ok = 0;
    R.aside_ok = R.prj.mode ? 0u : R.aside_ok;
    if (R.page == ROMI_PG_FREI && !FREI)
        R.page = ROMI_PG_HOME;
    if (was)
        R.want_play = 1;                /* (on from the top, in the project loaded) */
    return bad ? -3 : 0;
}

void romi_slots(uint32_t used, int cur)
{
    R.slot_used = (uint8_t)used;
    R.slot_cur = (int8_t)(cur >= 0 && cur < ROMI_SLOTS ? cur : -1);
}

uint32_t romi_slots_used(void) { return R.slot_used; }

void romi_slot_info(int n, uint32_t style, uint32_t bpm)
{
    if (n >= 0 && n < ROMI_SLOTS) {
        R.slot_style[n] = (uint8_t)style;
        R.slot_bpm[n] = (uint8_t)bpm;
        R.slot_used |= (uint8_t)(1u << n);
    }
}

int romi_slot_want(void)
{
    int r = R.slot_req;
    R.slot_req = -1;
    return r;
}

void romi_slot_done(int slot, int ok, int loaded)
{
    static char t[12] = "PROJECT 1";
    if (slot < 0 || slot >= ROMI_SLOTS)
        return;
    t[8] = (char)('1' + slot);
    if (ok) {
        R.slot_cur = (int8_t)slot;
        R.slot_used |= (uint8_t)(1u << slot);
        R.slot_style[slot] = R.prj.style;
        R.slot_bpm[slot] = R.prj.bpm;
    }
    romi_message(t, !ok ? "FAILED" : loaded ? "LOADED" : "SAVED");
    R.dirty = ~0u;
}

romi_project_t *romi_project(void) { return &R.prj; }

/* the project's own defaults for its style: tempo, swing, drift, the sidechain, key and scale, the effects */
static void prj_style_defaults(void)
{
    romi_project_t *p = &R.prj;
    int k;
    for (k = 0; k < ROMI_PATTERNS; k++) {   /* each pattern's own: 16 steps, the project's swing, no transpose, as
                                         * written, the genre's FILL */
        p->pp[k].len = 16;
        p->pp[k].swing = 49;
        p->pp[k].transp = 12;
        p->pp[k].dens = 64;
        p->pp[k].fill = 1;
    }
    p->sc_src = ROMI_KICK;
    p->dly_time = 2;
    p->air = 40;                        /* a little presence and air (+2.4 dB): the hats and the clicks forward */
    if (DUBT) {                         /* dubt3ch: 120 BPM, a little loose, D minor; the delay a dotted eighth, long
                                         * (feedback 82), a big dark room, the kick ducking the chord and the sub
                                         * gently */
        p->bpm = 120;
        p->swing = 52;
        p->drift = 30;
        p->duck = 50;
        p->sc_rel = 60;
        p->root = 26;                   /* D1 */
        p->scale = 0;
        p->dly_time = 2;                /* (three sixteenths) */
        p->dly_fb = 82;
        p->rev_size = 104;
        p->rev_damp = 80;
        p->air = 30;
    } else if (ELEC) {                  /* el3ctro: 130 BPM, straight, E phrygian, a short echo, a small cold room */
        p->bpm = 130;
        p->swing = 50;
        p->drift = 12;
        p->duck = 40;
        p->sc_rel = 30;
        p->root = 28;                   /* E1 */
        p->scale = 2;                   /* phrygian */
        p->dly_time = 1;
        p->dly_fb = 40;
        p->rev_size = 50;
        p->rev_damp = 40;
        p->air = 50;
    } else if (TWOS) {                  /* 2st3p: 132 BPM, swung hard (62 %), F minor; the bass ducked by the kick */
        p->bpm = 132;
        p->swing = 62;
        p->drift = 22;
        p->duck = 60;
        p->sc_rel = 40;
        p->root = 29;                   /* F1 */
        p->scale = 0;
        p->dly_time = 1;
        p->dly_fb = 36;
        p->rev_size = 56;
        p->rev_damp = 60;
        p->air = 44;
    } else if (NEU) {                   /* neur0funk: 174 BPM (drum & bass: 170..176), straight, F minor; the reese
                                         * ducked by the kick, a short dark delay, a small room */
        p->bpm = 174;
        p->swing = 50;
        p->drift = 18;
        p->duck = 70;
        p->sc_rel = 30;
        p->root = 29;                   /* F1 */
        p->scale = 0;                   /* minor */
        p->dly_fb = 36;
        p->rev_size = 40;
        p->rev_damp = 70;
        p->air = 30;
    } else if (PSY) {                   /* psydub: 100 BPM (the genre: 70..110, often 80..100), a little loose, D
                                         * phrygian; the delay long and dark (a dotted
                                         * eighth, feedback 78), a big reverb, the kick ducking the others only softly */
        p->bpm = 100;
        p->swing = 52;
        p->drift = 55;
        p->duck = 62;
        p->sc_rel = 60;
        p->root = 26;                   /* D1 */
        p->scale = 2;                   /* phrygian */
        p->dly_fb = 78;
        p->rev_size = 92;
        p->rev_damp = 48;
        p->air = 26;
    } else if (SCH) {                   /* schr4nz: 150 BPM, straight as a press, G minor; the rumble under the kick,
                                         * ducked hard by it (the pump), a dry room */
        p->bpm = 150;
        p->swing = 50;
        p->drift = 20;
        p->duck = 90;
        p->sc_rel = 36;
        p->root = 31;                   /* G1 */
        p->scale = 0;                   /* minor */
        p->dly_fb = 40;
        p->rev_size = 30;
        p->rev_damp = 85;
        p->air = 14;
    } else if (TEK) {                   /* FRE3tek: 180 BPM, straight, F phrygian, the kick is the bass */
        p->bpm = 180;
        p->swing = 50;
        p->drift = 30;
        p->duck = 56;                   /* (memetek's bass rolls between the kicks: ducked a little, quickly back) */
        p->sc_rel = 30;
        p->root = 29;                   /* F1 */
        p->scale = 2;                   /* phrygian */
        p->dly_fb = 50;
        p->rev_size = 40;
        p->rev_damp = 80;
        p->air = 8;                     /* hardly any air: the hats fizz enough */
    } else if (STYLE) {                 /* suom1saundi: 145 BPM, straight, F# phrygian dominant, the bass pumping */
        p->bpm = 145;
        p->swing = 50;
        p->drift = 40;
        p->duck = 100;
        p->sc_rel = 50;
        p->root = 30;                   /* F#1 */
        p->scale = 4;                   /* phrygian dominant */
        p->dly_fb = 60;
        p->rev_size = 60;
        p->rev_damp = 60;
    } else {
        p->bpm = 126;
        p->swing = 56;
        p->drift = 48;
        p->duck = 70;
        p->sc_rel = 54;                 /* about 90 ms */
        p->root = 29;                   /* F1 */
        p->scale = 0;
        p->dly_fb = 62;
        p->rev_size = 70;
        p->rev_damp = 60;
    }
}

void romi_init(uint32_t seed)
{
    uint32_t i;
    uint8_t *z = (uint8_t *)&R;

    for (i = 0; i < sizeof R; i++)
        z[i] = 0;
    sin_init();
    romi_panic();
    R.rng = seed | 1u;
    R.ui_rng = (seed * 2654435761u) | 1u;
    R.jg_rng = 22222u;
    R.mus_on = 1;
    R.mus_g = 1.0f;
    R.boot = 1;
    R.prev_style = ROMI_SUOMI ? ROMI_START_STYLE : 0;
    R.slot_req = -1;
    R.slot_cur = -1;
    R.pending_pat = 0xFFu;
    R.solo = -1;
    R.prj.style = ROMI_SUOMI ? ROMI_START_STYLE : 0;   /* the firmware ro:MINImal or suom1saundi */
    prj_style_defaults();
    R.prj.clock_out = 1;
    R.prj.filter = 64;                  /* the master filter off, no bass shelf */
    R.prj.bass = 0;
    R.br_req = R.br_on = -1;
    R.prj.cur_pat = 0;                  /* A, and B..D made from it */
    pattern_defaults(BASE);
    gen_all();
    if (!STYLE) {                       /* the first groove's percussion: the shortest, little FM (the defaults) */
        BASE->tr[ROMI_PERC].p[0] = 0;
        BASE->tr[ROMI_PERC].p[1] = 12;
    }
    new_seeds();
    derive_all();
    R.dirty = ~0u;
}

/* ---------------------------------------------------------------- canvas --- */
#define RGB(r, g, b) ((uint16_t)((((r) >> 3) << 11) | (((g) >> 2) << 5) | ((b) >> 3)))
#define C_BG (PSY ? RGB(233, 221, 195) : SCH ? RGB(26, 29, 32) : DUBT ? RGB(5, 9, 22) : TWOS ? RGB(18, 5, 20) : 0x0000u)   /* black;
                                         * schr4nz on steel; psydub on sand; dubt3ch deep under water; 2st3p in a
                                         * club's purple */
#define C_FG (PSY ? RGB(74, 52, 38) : RGB(228, 224, 212))   /* warm white: what is set (psydub: dark brown) */
#define C_MID (PSY ? RGB(128, 104, 82) : RGB(150, 147, 138))
#define C_DIM (PSY ? RGB(176, 157, 126) : RGB(92, 90, 84))
#define C_LINE (PSY ? RGB(212, 198, 168) : RGB(44, 43, 40))   /* empty steps, rules */
#define C_ACC (DUBT ? RGB(70, 120, 255) : ELEC ? RGB(0, 220, 255) : TWOS ? RGB(255, 60, 180) : FREI ? RGB(176, 124, 255) : NEU ? RGB(0, 255, 176) : PSY ? RGB(181, 89, 60) : SCH ? RGB(255, 204, 0) : TEK ? RGB(178, 22, 34) : STYLE ? RGB(170, 255, 60) : RGB(255, 98, 44))
#define FR_VIO RGB(176, 124, 255)
static const uint16_t FR_GC[NGENRE] = {RGB(255, 98, 44), RGB(170, 255, 60), RGB(178, 22, 34), RGB(255, 204, 0),
                                       RGB(181, 89, 60), RGB(0, 255, 176), RGB(176, 124, 255), RGB(70, 120, 255),
                                       RGB(0, 220, 255), RGB(255, 60, 180)};   /* each genre's colour */
static const char *const FR_GN[NGENRE] = {"RO:MINIMAL", "SUOM1SAUNDI", "FRE3TEK", "SCHR4NZ", "P5YDUB", "NEUR0FUNK",
                                          "FR3I", "DUBT3CH", "EL3CTRO", "2ST3P"};
static const char *const FR_GD[NGENRE] = {"MINIMAL, MICROHOUSE", "PSYTRANCE", "FREE TEKNO", "SCHRANZ",
                                          "PSYTRANCE + DUB", "NEUROFUNK, D&B", "EMPTY, ALL GENRES", "DUB TECHNO",
                                          "ELECTRO, DETROIT", "UK GARAGE"};
                                        /* the one colour: orange; suom1saundi's acid green; FRE3tek's dark red;
                                         * schr4nz's warning yellow */

static uint16_t *cv;
static int cv_y0;
static uint32_t cv_alpha = 256u;        /* below 256: rect mixes its colour over what is there (the fade) */

static uint16_t mix565(uint32_t a, uint32_t b, uint32_t al)   /* b over a, al of 256 */
{
    uint32_t r = ((a >> 11) * (256u - al) + (b >> 11) * al) >> 8;
    uint32_t g = ((a >> 5 & 63u) * (256u - al) + (b >> 5 & 63u) * al) >> 8;
    uint32_t bl = ((a & 31u) * (256u - al) + (b & 31u) * al) >> 8;
    return (uint16_t)(r << 11 | g << 5 | bl);
}
static void rect(int x, int y, int w, int h, uint16_t c)
{
    int xx, yy, x1 = x + w, y1 = y + h;
    y -= cv_y0;
    y1 -= cv_y0;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x1 > ROMI_W) x1 = ROMI_W;
    if (y1 > ROMI_STRIP_H) y1 = ROMI_STRIP_H;
    if (cv_alpha < 256u) {
        for (yy = y; yy < y1; yy++)
            for (xx = x; xx < x1; xx++)
                cv[yy * ROMI_W + xx] = mix565(cv[yy * ROMI_W + xx], c, cv_alpha);
        return;
    }
    for (yy = y; yy < y1; yy++)
        for (xx = x; xx < x1; xx++)
            cv[yy * ROMI_W + xx] = c;
}

/* 5 x 7, columns, bit 0 at the top: 0x20 .. 0x5F, then a l m o r */
static const uint8_t FONT[69][5] = {
    {0x00,0x00,0x00,0x00,0x00},{0x00,0x00,0x5F,0x00,0x00},{0x00,0x07,0x00,0x07,0x00},{0x14,0x7F,0x14,0x7F,0x14},
    {0x24,0x2A,0x7F,0x2A,0x12},{0x23,0x13,0x08,0x64,0x62},{0x36,0x49,0x55,0x22,0x50},{0x00,0x05,0x03,0x00,0x00},
    {0x00,0x1C,0x22,0x41,0x00},{0x00,0x41,0x22,0x1C,0x00},{0x14,0x08,0x3E,0x08,0x14},{0x08,0x08,0x3E,0x08,0x08},
    {0x00,0x50,0x30,0x00,0x00},{0x08,0x08,0x08,0x08,0x08},{0x00,0x60,0x60,0x00,0x00},{0x20,0x10,0x08,0x04,0x02},
    {0x3E,0x51,0x49,0x45,0x3E},{0x00,0x42,0x7F,0x40,0x00},{0x42,0x61,0x51,0x49,0x46},{0x21,0x41,0x45,0x4B,0x31},
    {0x18,0x14,0x12,0x7F,0x10},{0x27,0x45,0x45,0x45,0x39},{0x3C,0x4A,0x49,0x49,0x30},{0x01,0x71,0x09,0x05,0x03},
    {0x36,0x49,0x49,0x49,0x36},{0x06,0x49,0x49,0x29,0x1E},{0x00,0x36,0x36,0x00,0x00},{0x00,0x56,0x36,0x00,0x00},
    {0x08,0x14,0x22,0x41,0x00},{0x14,0x14,0x14,0x14,0x14},{0x00,0x41,0x22,0x14,0x08},{0x02,0x01,0x51,0x09,0x06},
    {0x32,0x49,0x79,0x41,0x3E},{0x7E,0x11,0x11,0x11,0x7E},{0x7F,0x49,0x49,0x49,0x36},{0x3E,0x41,0x41,0x41,0x22},
    {0x7F,0x41,0x41,0x22,0x1C},{0x7F,0x49,0x49,0x49,0x41},{0x7F,0x09,0x09,0x09,0x01},{0x3E,0x41,0x49,0x49,0x7A},
    {0x7F,0x08,0x08,0x08,0x7F},{0x00,0x41,0x7F,0x41,0x00},{0x20,0x40,0x41,0x3F,0x01},{0x7F,0x08,0x14,0x22,0x41},
    {0x7F,0x40,0x40,0x40,0x40},{0x7F,0x02,0x0C,0x02,0x7F},{0x7F,0x04,0x08,0x10,0x7F},{0x3E,0x41,0x41,0x41,0x3E},
    {0x7F,0x09,0x09,0x09,0x06},{0x3E,0x41,0x51,0x21,0x5E},{0x7F,0x09,0x19,0x29,0x46},{0x46,0x49,0x49,0x49,0x31},
    {0x01,0x01,0x7F,0x01,0x01},{0x3F,0x40,0x40,0x40,0x3F},{0x1F,0x20,0x40,0x20,0x1F},{0x3F,0x40,0x38,0x40,0x3F},
    {0x63,0x14,0x08,0x14,0x63},{0x07,0x08,0x70,0x08,0x07},{0x61,0x51,0x49,0x45,0x43},{0x00,0x7F,0x41,0x41,0x00},
    {0x02,0x04,0x08,0x10,0x20},{0x00,0x41,0x41,0x7F,0x00},{0x04,0x02,0x01,0x02,0x04},{0x40,0x40,0x40,0x40,0x40},
    {0x20,0x54,0x54,0x54,0x78},{0x00,0x41,0x7F,0x40,0x00},{0x7C,0x04,0x18,0x04,0x78},{0x38,0x44,0x44,0x44,0x38},
    {0x7C,0x08,0x04,0x04,0x08},
};

static int text(int x, int y, const char *s, uint16_t c, int sc)
{
    for (; *s; s++) {
        int ch = (uint8_t)*s, g, col, row;
        if (ch == 'a') g = 64;
        else if (ch == 'l') g = 65;
        else if (ch == 'm') g = 66;
        else if (ch == 'o') g = 67;
        else if (ch == 'r') g = 68;
        else {
            if (ch >= 'a' && ch <= 'z')
                ch -= 32;
            g = ch >= 0x20 && ch <= 0x5F ? ch - 0x20 : '?' - 0x20;
        }
        for (col = 0; col < 5; col++)
            for (row = 0; row < 7; row++)
                if (FONT[g][col] >> row & 1)
                    rect(x + col * sc, y + row * sc, sc, sc, c);
        x += 6 * sc;
    }
    return x;
}
static void cat(char *d, const char *s);
static void cat_int(char *d, int v);
static void cond_name(char *t, int c)   /* "1:4", "FILL", "!PRE" ... */
{
    static const char *const NAME[6] = {"FILL", "!FILL", "PRE", "!PRE", "1ST", "!1ST"};
    if (c >= 1 && c <= 17) {
        char ab[4] = {(char)('0' + COND_A[c - 1]), ':', (char)('0' + COND_B[c - 1]), 0};
        cat(t, ab);
    } else if (c >= ROMI_COND_FILL && c < ROMI_NCOND) {
        cat(t, NAME[c - ROMI_COND_FILL]);
    }
}
static int text_w(const char *s, int sc)
{
    int n = 0;
    while (s[n])
        n++;
    return n ? n * 6 * sc - sc : 0;
}

static void cat(char *d, const char *s)
{
    while (*d)
        d++;
    while (*s)
        *d++ = *s++;
    *d = 0;
}
static void cat_int(char *d, int v)
{
    char t[12];
    int n = 0;
    uint32_t u = (uint32_t)(v < 0 ? -v : v);
    while (*d)
        d++;
    do
        t[n++] = (char)('0' + u % 10u);
    while ((u /= 10u) && n < 11);
    if (v < 0)
        *d++ = '-';
    while (n)
        *d++ = t[--n];
    *d = 0;
}

/* ------------------------------------------------------------ parameters --- */
enum { F_NUM, F_BPM, F_PCT, F_PAN, F_ROOT, F_SCALE, F_DTIME, F_ONOFF, F_SUBRATIO, F_PRATIO, F_CHORD, F_CHAIN, F_EPROB, F_EACC, F_TRACK, F_DEPSRC, F_DEPMODE, F_SHIFT, F_LRATE, F_LDEPTH, F_LTARGET, F_LSHAPE, F_PITCH, F_MODE, F_ORDER, F_RST, F_STYLE, F_PWAVE, F_PARP, F_SLMODE, F_SLRATE, F_ENGINE, F_SLTGT, F_P127, F_NLEN, F_NSWEEP, F_FILT, F_WORK, F_FMODE, F_FCUT, F_MIDIOUT, F_PSWING, F_TRANSP, F_FILLT, F_PLEN };
typedef struct { const char *name; uint8_t *v; uint8_t lo, hi, fmt, big; } param_t;

static const char *const TRACK_NAMES[NGENRE][ROMI_TRACKS] = {{"KICK", "SUB", "HAT", "PERC", "STAB", "CLICK"},
                                                        {"POTKU", "BASSO", "HATTU", "HAPPO", "PIIP", "KLIKKI"},
                                                        {"KICK", "ACID", "HAT", "TRIBE", "SCREAM", "SIREN"},
                                                        {"KICK", "RUMBLE", "HAT", "METAL", "CLAP", "ALARM"},
                                                        {"KICK", "DUB", "HAT", "BUBBLE", "CHORD", "PING"},
                                                        {"KICK", "REESE", "HAT", "SNARE", "STAB", "RISER"},
                                                        {"KICK", "SUB", "HAT", "PERC", "STAB", "CLICK"},
                                                        {"KICK", "SUB", "HAT", "RIM", "CHORD", "VINYL"},
                                                        {"808", "BASS", "HATS", "BELL", "CLAP", "ROBOT"},
                                                        {"KICK", "BASS", "HAT", "SNARE", "ORGAN", "VOCAL"}};
static const char *const ENG_NAMES[NGENRE][ROMI_NENG] = {{"STAB", "CLICK", "8-BIT", "NOISE", "VOX"}, {"STAB", "KLIKKI", "PIIP", "SUHINA", "LAULU"},
                                                    {"STAB", "CLICK", "SCREAM", "SIREN", "SHOUT"},
                                                    {"STAB", "CLICK", "ALARM", "CLAP", "SHOUT"},
                                                    {"CHORD", "DROP", "PING", "WIND", "CHANT"},
                                                    {"STAB", "CLICK", "8-BIT", "RISER", "VOX"},
                                                    {"STAB", "CLICK", "8-BIT", "NOISE", "VOX"},
                                                    {"CHORD", "VINYL", "8-BIT", "HISS", "VOX"},
                                                    {"STAB", "ZAP", "8-BIT", "CLAP", "ROBOT"},
                                                    {"ORGAN", "CLICK", "8-BIT", "NOISE", "VOCAL"}};   /* (PIIP
                                                                                 * is called 8-BIT in ro:MINImal) */
static const char *track_name(int t)    /* tracks 5 and 6 by their engine */
{
    if (t >= ROMI_STAB)
        return ENG_NAMES[GS(t)][EDT->tr[t].engine % ROMI_NENG];
    return TRACK_NAMES[GS(t)][t];
}
static const char *const PAGE_NAME[ROMI_NPAGES] = {"GROOVE", "SOUND", "MIX", "FX", "GLOBAL", "EUCLID", "SIDECHAIN", "LINK", "TIMING", "LFO 1", "LFO 2", "SOUND 2",
                                                    "GLOBAL 2", "MOD", "SLICE", "GROOVE 2", "SLICE LFO", "FILTER", "FR3I", "PATTERN"};
static const char *const SOUND_NAMES[6][ROMI_TRACKS][4] = {{
    {"TUNE", "DECAY", "PUNCH", "DRIVE"}, {"DECAY", "FM", "RATIO", "GLIDE"}, {"DECAY", "TONE", "METAL", "OPEN"},
    {"DECAY", "FM", "RATIO", "BEND"}, {"DECAY", "BRIGHT", "CHORD", "DETUNE"}, {"DECAY", "FREQ", "RESO", "SCATTER"},
}, {                                    /* suom1saundi */
    {"TUNE", "DECAY", "SWEEP", "DRIVE"}, {"CUTOFF", "RESO", "ENVMOD", "DECAY"}, {"DECAY", "TONE", "METAL", "OPEN"},
    {"CUTOFF", "RESO", "ENVMOD", "DECAY"}, {"WAVE", "DECAY", "ARP", "VIBRATO"}, {"DECAY", "FREQ", "RESO", "SCATTER"},
}, {                                    /* FRE3tek: suom1saundi's kick, acid and hat, ro:MINImal's percussion */
    {"TUNE", "DECAY", "SWEEP", "DRIVE"}, {"CUTOFF", "RESO", "ENVMOD", "DECAY"}, {"DECAY", "TONE", "METAL", "OPEN"},
    {"DECAY", "FM", "RATIO", "BEND"}, {"WAVE", "DECAY", "ARP", "VIBRATO"}, {"DECAY", "FREQ", "RESO", "SCATTER"},
}, {                                    /* schr4nz: memetek's kick and hat, the rumble, ro:MINImal's percussion as metal */
    {"TUNE", "DECAY", "SWEEP", "DRIVE"}, {"TONE", "SMEAR", "GRIT", "DECAY"}, {"DECAY", "TONE", "METAL", "OPEN"},
    {"DECAY", "FM", "RATIO", "BEND"}, {"LENGTH", "SWEEP", "TONE", "RESO"}, {"WAVE", "DECAY", "ARP", "VIBRATO"},
}, {                                    /* psydub: suom1saundi's kick, bass, hat and acid, the bass a dub bass */
    {"TUNE", "DECAY", "SWEEP", "DRIVE"}, {"CUTOFF", "RESO", "ENVMOD", "DECAY"}, {"DECAY", "TONE", "METAL", "OPEN"},
    {"CUTOFF", "RESO", "ENVMOD", "DECAY"}, {"WAVE", "DECAY", "ARP", "VIBRATO"}, {"DECAY", "FREQ", "RESO", "SCATTER"},
}, {                                    /* neur0funk: memetek's kick and hat, the reese, a snare of its own */
    {"TUNE", "DECAY", "SWEEP", "DRIVE"}, {"VOWEL", "MOVE", "DIRT", "DECAY"}, {"DECAY", "TONE", "METAL", "OPEN"},
    {"DECAY", "TONE", "SNAP", "CRACK"}, {"DECAY", "BRIGHT", "CHORD", "DETUNE"}, {"LENGTH", "SWEEP", "TONE", "RESO"},
}};
static const char *const SOUND2_NAMES[6][ROMI_TRACKS][4] = {{
    {"PITCH", "CLICK", "P.TIME", "CRUSH"}, {"PITCH", "FM.TIME", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"},
    {"PITCH", "B.TIME", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"},
}, {
    {"PITCH", "CLICK", "SNAP", "CRUSH"}, {"PITCH", "WAVE", "DRIVE", "CRUSH"}, {"PITCH", "CHIP", "DRIVE", "CRUSH"},
    {"PITCH", "WAVE", "DRIVE", "CRUSH"}, {"PITCH", "SPEED", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"},
}, {
    {"PITCH", "CLICK", "SNAP", "CRUSH"}, {"PITCH", "WAVE", "DRIVE", "CRUSH"}, {"PITCH", "CHIP", "DRIVE", "CRUSH"},
    {"PITCH", "B.TIME", "DRIVE", "CRUSH"}, {"PITCH", "SPEED", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"},
}, {
    {"PITCH", "CLICK", "SNAP", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"}, {"PITCH", "CHIP", "DRIVE", "CRUSH"},
    {"PITCH", "B.TIME", "DRIVE", "CRUSH"}, {"PITCH", "SWELL", "DRIVE", "CRUSH"}, {"PITCH", "SPEED", "DRIVE", "CRUSH"},
}, {
    {"PITCH", "CLICK", "SNAP", "CRUSH"}, {"PITCH", "WAVE", "DRIVE", "CRUSH"}, {"PITCH", "CHIP", "DRIVE", "CRUSH"},
    {"PITCH", "WAVE", "DRIVE", "CRUSH"}, {"PITCH", "SPEED", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"},
}, {
    {"PITCH", "CLICK", "SNAP", "CRUSH"}, {"PITCH", "DETUNE", "DRIVE", "CRUSH"}, {"PITCH", "CHIP", "DRIVE", "CRUSH"},
    {"PITCH", "CLICK", "DRIVE", "CRUSH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"}, {"PITCH", "SWELL", "DRIVE", "CRUSH"},
}};
static const char *const ENG_SOUND[ROMI_NENG][2][4] = {
    {{"DECAY", "BRIGHT", "CHORD", "DETUNE"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"}},   /* STAB */
    {{"DECAY", "FREQ", "RESO", "SCATTER"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"}},     /* CLICK */
    {{"WAVE", "DECAY", "ARP", "VIBRATO"}, {"PITCH", "SPEED", "DRIVE", "CRUSH"}},       /* PIIP */
    {{"LENGTH", "SWEEP", "TONE", "RESO"}, {"PITCH", "SWELL", "DRIVE", "CRUSH"}},       /* NOISE */
    {{"VOWEL", "GLIDE", "DECAY", "BREATH"}, {"PITCH", "ATTACK", "DRIVE", "CRUSH"}},     /* VOX */
};
static const char *sound_name(int t, int i)
{
    if (t >= ROMI_STAB)
        return ENG_SOUND[EDT->tr[t].engine % ROMI_NENG][0][i & 3];
    return SOUND_NAMES[VS(t)][t][i & 3];   /* (a voice's controls: whose voice it is) */
}
static const char *sound2_name(int t, int i)
{
    if (t >= ROMI_STAB)
        return ENG_SOUND[EDT->tr[t].engine % ROMI_NENG][1][i & 3];
    return SOUND2_NAMES[VS(t)][t][i & 3];
}
/* the tracks with SLIDE steps and a GLIDE: ro:MINImal's sub and stab; suom1saundi's bass, acid and melody */
static int slides(int t)
{
    if (t >= ROMI_STAB)                 /* tracks 5 and 6: STAB and PIIP slide, a click does not */
        return EDT->tr[t].engine == ROMI_ENG_STAB || EDT->tr[t].engine == ROMI_ENG_PIIP || EDT->tr[t].engine == ROMI_ENG_VOX;
    return t == ROMI_SUB || (t == ROMI_PERC && SUOK_T(ROMI_PERC));   /* (FRE3tek: its ACID) */
}
static const char *const NOTE_NAME[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};

static int page_params(param_t p[4])
{
    romi_track_t *tr = &EDT->tr[R.track];
    int i;
    for (i = 0; i < 4; i++) {
        p[i].name = 0;
        p[i].v = 0;
        p[i].lo = 0;
        p[i].hi = 127;
        p[i].fmt = F_NUM;
        p[i].big = 1;
    }
#define P(i, n, ptr, l, h, f, b) (p[i].name = (n), p[i].v = (ptr), p[i].lo = (l), p[i].hi = (h), p[i].fmt = (f), p[i].big = (b))
    switch (R.page) {
    case ROMI_PG_HOME:
        P(0, "TEMPO", &R.prj.bpm, 70, 200, F_BPM, 0);
        P(1, "SWING", &R.prj.swing, 50, 75, F_PCT, 0);
        P(2, "DRIFT", &R.prj.drift, 0, 127, F_NUM, 1);
        P(3, "DUCK", &R.prj.duck, 0, 127, F_NUM, 1);
        break;
    case ROMI_PG_SOUND:
        for (i = 0; i < 4; i++)
            P(i, sound_name(R.track, i), &tr->p[i], 0, 127, F_NUM, 1);
        if (R.track >= ROMI_STAB) {     /* tracks 5 and 6: PIIP's wave and arpeggio, the stab's chord */
            if (tr->engine == ROMI_ENG_PIIP) {
                p[0].fmt = F_PWAVE;
                p[2].fmt = F_PARP;
            } else if (tr->engine == ROMI_ENG_STAB) {
                p[2].fmt = F_CHORD;
            } else if (tr->engine == ROMI_ENG_NOISE) {
                p[0].fmt = F_NLEN;
                p[1].fmt = F_NSWEEP;
                if (tr->p[0] * 9 / 128 == 0) {   /* CLAP: SWEEP is its tail */
                    p[1].name = "TAIL";
                    p[1].fmt = F_P127;
                }
            }
            break;
        }
        if (STYLE && !(TPERC && R.track == ROMI_PERC))
            break;
        if (R.track == ROMI_SUB && !STYLE)
            p[2].fmt = F_SUBRATIO;
        if (R.track == ROMI_PERC)
            p[2].fmt = F_PRATIO;
        break;
    case ROMI_PG_MIX:
        P(0, "LEVEL", &tr->level, 0, 127, F_NUM, 1);
        P(1, "PAN", &tr->pan, 0, 127, F_PAN, 1);
        P(2, "DELAY", &tr->dly, 0, 127, F_NUM, 1);
        P(3, "REVERB", &tr->rev, 0, 127, F_NUM, 1);
        break;
    case ROMI_PG_FX:
        P(0, "D.TIME", &R.prj.dly_time, 0, 2, F_DTIME, 0);
        P(1, "D.FDBK", &R.prj.dly_fb, 0, 127, F_NUM, 1);
        P(2, "R.SIZE", &R.prj.rev_size, 0, 127, F_NUM, 1);
        P(3, "R.DAMP", &R.prj.rev_damp, 0, 127, F_NUM, 1);
        break;
    case ROMI_PG_EUCLID:
        P(0, "HITS", &tr->eu_hits, 0, tr->len, F_NUM, 0);
        P(1, "ROTATE", &tr->eu_rot, 0, (uint8_t)(tr->len - 1u), F_NUM, 0);
        P(2, "CHANCE", &tr->eu_prob, 1, 100, F_EPROB, 0);   /* stepless, 1 % a click */
        P(3, "ACCENT", &tr->eu_acc, 0, 5, F_EACC, 0);
        break;
    case ROMI_PG_TIMING: {              /* (signed values: F_SHIFT is handled apart, -8..8) */
        static char name[10];
        name[0] = 0;
        cat(name, "STEP ");
        cat_int(name, R.cursor + 1);
        P(0, name, (uint8_t *)&tr->step[R.cursor & 15u].shift, 0, 2 * ROMI_SHIFT_MAX, F_SHIFT, 0);
        P(1, "TRACK", (uint8_t *)&tr->tshift, 0, 16, F_SHIFT, 0);
        if (R.track == ROMI_SUB && !STYLE)   /* GLIDE: the sub's own (SOUND's fourth knob), the stab's */
            P(2, "GLIDE", &tr->p[3], 0, 127, F_NUM, 1);
        else if (slides(R.track))
            P(2, "GLIDE", &tr->glide, 0, 127, F_NUM, 1);
        P(3, "FILL", &PP->fill, 0, ROMI_FILLS - 1, F_FILLT, 0);   /* the pattern's: the bar before it is left */
        break;
    }
    case ROMI_PG_PATTERN:               /* SEQ four times: the pattern playing, its own (in LAZY too) */
        P(0, "LENGTH", &PP->len, 1, 16, F_PLEN, 0);
        P(1, "SWING", &PP->swing, 49, 75, F_PSWING, 0);
        P(2, "TRANSP", &PP->transp, 0, 24, F_TRANSP, 0);
        P(3, "DENSITY", &PP->dens, 0, 127, F_NUM, 1);
        break;
    case ROMI_PG_FILTER:                /* every track's own filter, after its voice: LP, BP or HP, the cutoff moved by
                                         * its own envelope (ENV), and by an LFO (TARGET CUTOFF, RESO) */
        P(0, "CUTOFF", &tr->fcut, 0, 127, F_FCUT, 1);
        P(1, "RESO", &tr->fres, 0, 127, F_NUM, 1);
        P(2, "MODE", &tr->fmode, 0, 2, F_FMODE, 0);
        P(3, "ENV", (uint8_t *)&tr->fenv, 0, 128, F_LDEPTH, 1);
        break;
    case ROMI_PG_SOUND2:
        P(0, sound2_name(R.track, 0), &tr->q[0], 0, 48, F_PITCH, 0);
        for (i = 1; i < 4; i++)
            P(i, sound2_name(R.track, i), &tr->q[i], 0, 127, F_NUM, 1);
        break;
    case ROMI_PG_LFO1:
    case ROMI_PG_LFO2: {
        romi_lfo_t *l = &tr->lfo[R.page - ROMI_PG_LFO1];
        P(0, "RATE", &l->rate, 0, 8, F_LRATE, 0);
        P(1, "DEPTH", (uint8_t *)&l->depth, 0, 128, F_LDEPTH, 1);
        P(2, "TARGET", &l->target, 0, 13, F_LTARGET, 0);
        P(3, "SHAPE", &l->shape, 0, 4, F_LSHAPE, 0);
        break;
    }
    case ROMI_PG_LINK:
        P(0, "SOURCE", &tr->dep_src, 0, ROMI_TRACKS, F_DEPSRC, 0);
        P(1, "MODE", &tr->dep_mode, 0, 2, F_DEPMODE, 0);
        P(2, "FOLLOW", &tr->follow, 0, ROMI_TRACKS, F_DEPSRC, 0);
        P(3, "ACCENT", &tr->acc_src, 0, ROMI_TRACKS, F_DEPSRC, 0);   /* its accents accent this track too */
        break;
    case ROMI_PG_ENGINE:                /* GROOVE 2 (HOME twice): what tracks 5 and 6 play, in either style */
        P(0, "TRACK 5", &EDT->tr[ROMI_STAB].engine, 0, ROMI_NENG - 1, F_ENGINE, 0);
        P(1, "TRACK 6", &EDT->tr[ROMI_CLICK].engine, 0, ROMI_NENG - 1, F_ENGINE, 0);
        P(2, "FILTER", &R.prj.filter, 0, 127, F_FILT, 1);   /* the master: LP <- off -> HP */
        P(3, "BASS", &R.prj.bass, 0, 127, F_P127, 1);       /* the master's low shelf */
        break;
    case ROMI_PG_FREI:                  /* fr3i (HOME three times): the genre of each of tracks 1..4 */
        for (i = 0; i < 4; i++)
            P(i, TRACK_NAMES[R.prj.vg[i] % NGENRE][i], &R.prj.vg[i], 0, NGENRE - 1, F_STYLE, 0);
        break;
    case ROMI_PG_SLFO:                  /* FX a fourth time: SLICE's own LFO */
        if (R.track >= SL_FIRST) {
            P(0, "RATE", &tr->slfo.rate, 0, 8, F_LRATE, 0);
            P(1, "DEPTH", (uint8_t *)&tr->slfo.depth, 0, 128, F_LDEPTH, 1);
            P(2, "TARGET", &tr->slfo.target, 0, 2, F_SLTGT, 0);
            P(3, "SHAPE", &tr->slfo.shape, 0, 4, F_LSHAPE, 0);
        }
        break;
    case ROMI_PG_SLICE:                 /* FX a third time: hat, perc, stab, click cut up (not kick and sub) */
        if (R.track >= SL_FIRST) {
            P(0, "MODE", &tr->sl_mode, 0, 3, F_SLMODE, 0);
            P(1, "RATE", &tr->sl_rate, 0, 127, F_SLRATE, 1);
            P(2, "RANDOM", &tr->sl_rand, 0, 127, F_NUM, 1);
            P(3, "MIX", &tr->sl_mix, 0, 127, F_NUM, 1);
        }
        break;
    case ROMI_PG_MOD:                   /* LFO a third time: what restarts the LFOs; the ENV follower */
        P(0, "RESTART", &tr->lfo_rst, 0, ROMI_TRACKS, F_RST, 0);
        P(1, "ENV SRC", &tr->env_src, 0, ROMI_TRACKS, F_DEPSRC, 0);
        P(2, "ENV DEPTH", (uint8_t *)&tr->env_depth, 0, 128, F_LDEPTH, 1);
        P(3, "ENV TGT", &tr->env_tgt, 0, 13, F_LTARGET, 0);
        break;
    case ROMI_PG_SC:
        P(0, "SOURCE", &R.prj.sc_src, 0, ROMI_TRACKS - 1, F_TRACK, 0);
        P(1, "DEPTH", &R.prj.duck, 0, 127, F_NUM, 1);
        P(2, "RELEASE", &R.prj.sc_rel, 0, 127, F_NUM, 1);
        P(3, "AMOUNT", &tr->sc, 0, 127, F_NUM, 1);
        break;
    case ROMI_PG_GLOBAL2:
        P(0, "MODE", &R.prj.mode, 0, 1, F_MODE, 0);
        P(1, "PLAY", &R.prj.order, 0, 2, F_ORDER, 0);
        P(2, "AIR", &R.prj.air, 0, 127, F_P127, 1);        /* the master's presence and air */
        P(3, "WORK", &R.prj.work, 0, 1, F_WORK, 0);       /* LIVE or PROD */
        break;
    default:
        P(0, "ROOT", &R.prj.root, 24, 47, F_ROOT, 0);
        P(1, "SCALE", &R.prj.scale, 0, NSCALES - 1, F_SCALE, 0);
        P(2, "MIDI OUT", &R.prj.clock_out, 0, 2, F_MIDIOUT, 0);
        P(3, "CHAIN", &R.prj.chain, 0, 4, F_CHAIN, 0);
        break;
    }
#undef P
    {   /* amounts in per cent of 127 (levels, sends, depths, drive...); times, pitches and counts stay as they are */
        static const char *const RAW[] = {"HITS", "ROTATE", "RELEASE", "GLIDE", "TUNE", "DECAY", "TONE", "FREQ",
                                          "CUTOFF", "RATIO", "FM.TIME", "P.TIME", "B.TIME", "ATTACK", "SNAP", "SPEED",
                                          "ZTIME", "PITCH", "RATE"};
        for (i = 0; i < 4; i++)
            if (p[i].v && p[i].fmt == F_NUM && p[i].hi == 127) {
                uint32_t k, raw = 0;
                for (k = 0; k < sizeof RAW / sizeof RAW[0]; k++) {
                    const char *a = p[i].name, *b = RAW[k];
                    while (*a && *a == *b) a++, b++;
                    raw |= !*a && !*b;
                }
                if (!raw)
                    p[i].fmt = F_P127;
            }
    }
    return 4;
}

static void param_text(const param_t *p, char *t)
{
    static const char *const SCALE[NSCALES] = {"MIN", "DOR", "PHR", "PEN", "PDOM", "HMIN"};
    static const char *const DTIME[3] = {"1/16", "1/8", "3/16"};
    static const char *const CHORD[5] = {"TRIAD", "7TH", "9TH", "SUS", "5TH"};   /* (in the key) */
    static const char *const CHAIN[5] = {"OFF", "A-B", "A-C", "A-D", "EVOLVE"};
    static const char *const EACC[6] = {"OFF", "ALL", "2ND", "3RD", "4TH", "RANDOM"};
    static const char *const DEPMODE[3] = {"WITH", "GAPS", "AFTER"};
    int v = *p->v;
    t[0] = 0;
    switch (p->fmt) {
    case F_PCT: cat_int(t, v); cat(t, "%"); break;
    case F_P127: cat_int(t, (v * 100 + 63) / 127); cat(t, "%"); break;   /* 0..127 as 0..100 % */
    case F_NLEN: {
        static const char *const L[9] = {"CLAP", "1/16", "1/8", "1/4", "1/2", "1 BAR", "2 BARS", "4 BARS", "8 BARS"};
        cat(t, L[v * 9 / 128]);
        break;
    }
    case F_NSWEEP:                      /* down, none, up */
        if (v < 62 || v > 66) {
            cat(t, v < 64 ? "DOWN " : "UP ");
            cat_int(t, ((v < 64 ? 64 - v : v - 64) * 100 + 31) / 63);
            cat(t, "%");
        } else {
            cat(t, "NONE");
        }
        break;
    case F_FILT:                        /* the master filter: LP below the middle, HP above */
        if (v < 62 || v > 66) {
            cat(t, v < 64 ? "LP " : "HP ");
            cat_int(t, ((v < 64 ? 64 - v : v - 64) * 100 + 31) / 63);
            cat(t, "%");
        } else {
            cat(t, "OFF");
        }
        break;
    case F_PAN:
        if (v == 64) cat(t, "C");
        else { cat(t, v < 64 ? "L" : "R"); cat_int(t, v < 64 ? 64 - v : v - 64); }
        break;
    case F_ROOT: cat(t, NOTE_NAME[v % 12]); cat_int(t, v / 12 - 1); break;
    case F_SCALE: cat(t, SCALE[v < NSCALES ? v : 0]); break;
    case F_DTIME: cat(t, DTIME[v > 2 ? 2 : v]); break;
    case F_ONOFF: cat(t, v ? "ON" : "OFF"); break;
    case F_MIDIOUT: cat(t, v == 2 ? "+NOTES" : v ? "CLOCK" : "OFF"); break;
    case F_SUBRATIO: cat(t, "X"); cat_int(t, 1 + v * 3 / 128); break;
    case F_PRATIO: cat(t, "R"); cat_int(t, 1 + (v >> 4)); break;
    case F_CHORD: cat(t, CHORD[v * 5 / 128]); break;
    case F_CHAIN: cat(t, CHAIN[v > 4 ? 4 : v]); break;
    case F_EPROB: cat_int(t, v); cat(t, "%"); break;
    case F_EACC: cat(t, EACC[v > 5 ? 5 : v]); break;
    case F_TRACK: cat(t, track_name(v % ROMI_TRACKS)); break;
    case F_DEPSRC: cat(t, v && v <= ROMI_TRACKS ? track_name(v - 1) : "OFF"); break;
    case F_DEPMODE: cat(t, DEPMODE[v > 2 ? 2 : v]); break;
    case F_LRATE: {
        static const char *const RATE[9] = {"1/16", "1/8", "1/4", "1/2", "1 BAR", "2 BAR", "4 BAR", "8 BAR", "16 BAR"};
        cat(t, RATE[v > 8 ? 8 : v]);
        break;
    }
    case F_LTARGET: {
        static const char *const MIXT[4] = {"LEVEL", "PAN", "DELAY", "REVERB"};
        cat(t, v < 4 ? sound_name(R.track, v) : v < 8 ? MIXT[(v - 4) & 3] : v < 12 ? sound2_name(R.track, (v - 8) & 3)
               : v == 12 ? "CUTOFF" : "RESO");
        break;
    }
    case F_LSHAPE: {
        static const char *const SHAPE[5] = {"SINE", "TRI", "SAW", "SQR", "RAND"};
        cat(t, SHAPE[v > 4 ? 4 : v]);
        break;
    }
    case F_MODE: cat(t, v ? "HARD" : "LAZY"); break;
    case F_ORDER: cat(t, v == 1 ? "A-D" : v == 2 ? "RANDOM" : "LOOP"); break;
    case F_RST: cat(t, v && v <= ROMI_TRACKS ? track_name(v - 1) : "FREE"); break;
    case F_STYLE: cat(t, v == 9 ? "2ST3P" : v == 8 ? "EL3CT" : v == 7 ? "DUBT3" : v == 6 ? "FR3I" : v == 5 ? "NEUR0" : v == 4 ? "P5YD" : v == 3 ? "SCHR4" : v == 2 ? "FRE3" : v ? "SUOM1" : "ROMI"); break;
    case F_WORK: cat(t, v ? "PROD" : "LIVE"); break;
    case F_PSWING: if (v < 50) cat(t, "GLOBAL"); else { cat_int(t, v); cat(t, "%"); } break;
    case F_TRANSP: if (v > 12) cat(t, "+"); cat_int(t, v - 12); break;
    case F_PLEN: cat_int(t, v); cat(t, v == 16 ? " STEPS" : ""); break;
    case F_FILLT: {
        static const char *const FL[ROMI_FILLS] = {"OFF", "GENRE", "ROLL", "PAUSE", "SWEEP", "ECHO"};
        cat(t, FL[v % ROMI_FILLS]);
        break;
    }
    case F_ENGINE: cat(t, ENG_NAMES[FREI ? 0 : STYLE % NGENRE][v % ROMI_NENG]); break;
    case F_SLTGT: cat(t, v == 1 ? "RANDOM" : v == 2 ? "MIX" : "RATE"); break;
    case F_SLMODE: {
        static const char *const M[4] = {"OFF", "GATE", "STUTTER", "GRAIN"};
        cat(t, M[v & 3]);
        break;
    }
    case F_SLRATE: {                    /* the slice: a note value, or a grain in milliseconds */
        static const char *const G[5] = {"1/32", "1/48", "1/64", "1/96", "1/128"};
        static const char *const S[6] = {"1/16", "1/32", "1/48", "1/64", "1/96", "1/128"};
        uint8_t m = EDT->tr[R.track].sl_mode;
        if (m == 1)
            cat(t, G[v * 5 / 128]);
        else if (m == 2)
            cat(t, S[v * 6 / 128]);
        else {
            cat_int(t, (int)(4000.0f * fexp2(-(float)v * (3.32f / 127.0f)) * (1000.0f / (float)ROMI_SR) + 0.5f));
            cat(t, "MS");
        }
        break;
    }
    case F_PWAVE: {
        static const char *const W[6] = {"P12", "P25", "P50", "TRI", "SAW", "NOISE"};
        cat(t, W[v * 6 / 128]);
        break;
    }
    case F_PARP: {
        static const char *const A[7] = {"OFF", "OCT", "MIN", "MAJ", "SUS", "5+8", "DIM"};
        cat(t, A[v * 7 / 128]);
        break;
    }

    case F_PITCH:                       /* semitones, 24 = none */
        if (v > 24)
            cat(t, "+");
        cat_int(t, v - 24);
        break;
    case F_FMODE: cat(t, v == 2 ? "HP" : v == 1 ? "BP" : "LP"); break;
    case F_FCUT:                        /* the cutoff in Hz (kHz above 1000) */
        v = (int)(30.0f * fexp2((float)v * (9.3f / 127.0f)));
        if (v >= 1000) {
            cat_int(t, v / 1000);
            cat(t, ".");
            cat_int(t, v / 100 % 10);
            cat(t, "K");
        } else {
            cat_int(t, v);
        }
        break;
    case F_LDEPTH:                      /* -64..63 as -100..+100 % */
        v = (int8_t)*p->v;
        v = v >= 0 ? (v * 100 + 31) / 63 : -((-v * 100 + 32) / 64);
        if (v > 0)
            cat(t, "+");
        cat_int(t, v);
        cat(t, "%");
        break;
    case F_SHIFT:                       /* - early, + late */
        v = (int8_t)*p->v;
        if (v > 0)
            cat(t, "+");
        cat_int(t, v);
        break;
    default: cat_int(t, v); break;
    }
}

/* ------------------------------------------------------------------ draw --- */
#define GRID_Y 25
#define LANE_H 20
#define CELL_X 46
#define CELL_W 12
#define PARAM_Y 152
#define FOOT_Y 214

static int held_step(void)              /* the lowest held white key in step mode: the step being edited, or -1 */
{
    static const uint8_t WK[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
    int i;
    if (R.keys_mode || R.page == ROMI_PG_TIMING)
        return -1;
    for (i = 0; i < 16; i++)
        if (R.keys >> WK[i] & 1u)
            return i;
    return -1;
}

/* the glyph of a character in FONT (the lower-case a l m o r have their own) */
static int glyph(int ch)
{
    if (ch == 'a') return 64;
    if (ch == 'l') return 65;
    if (ch == 'm') return 66;
    if (ch == 'o') return 67;
    if (ch == 'r') return 68;
    if (ch >= 'a' && ch <= 'z')
        ch -= 32;
    return ch >= 0x20 && ch <= 0x5F ? ch - 0x20 : '?' - 0x20;
}

/* the screensaver: black, the name alone. It swells on every kick like a ball from its middle (the middle more
 * than the edges) and settles; grey, and on every step the next letter orange, one at a time. Behind it, dimmed,
 * the sequencer's dots light with what plays. The name drifts and bounces off the edges. Drawn in the main loop, 30 frames a
 * second; nothing of the audio path. */
#define SV_NAME (DUBT ? "DUBT3CH" : ELEC ? "EL3CTRO" : TWOS ? "2ST3P" : FREI ? "FR3I" : NEU ? "NEUR0FUNK" : PSY ? "P5YDUB" : SCH ? "SCHR4NZ" : TEK ? "FRE3TEK" : STYLE ? "SUOM1SAUNDI" : "ro:MINImal")
#define SV_PX (DUBT || ELEC ? 3.2f : TWOS ? 4.0f : FREI ? 4.0f : NEU ? 2.6f : TEKV || PSY ? 3.2f : STYLE ? 2.2f : 2.6f)   /* a font pixel, at rest (the longer name smaller) */
static int sv_len(void) { const char *s = SV_NAME; int n = 0; while (s[n]) n++; return n; }
#define SV_PUMP 0.22f                   /* how much a kick swells all of it */
#define SV_SWELL 0.14f                  /* and the middle more: the ball */
/* a filled ellipse, clipped to the strip being drawn */
static void fill_ell(int cx, int cy, int rx, int ry, uint16_t c)
{
    int j;
    if (rx <= 0 || ry <= 0) {           /* (flat: a line, or nothing; the loop below would never end with ry 0) */
        if (rx > 0 && ry == 0)
            rect(cx - rx, cy, 2 * rx + 1, 1, c);
        return;
    }
    if (rx > 400)
        rx = 400;
    if (ry > 400)
        ry = 400;
    if (cy + ry < cv_y0 || cy - ry >= cv_y0 + ROMI_STRIP_H)
        return;
    for (j = -ry; j <= ry; j++) {
        int w = 0;
        if (cy + j < cv_y0 || cy + j >= cv_y0 + ROMI_STRIP_H)
            continue;
        while (w < rx && (int64_t)(w + 1) * (w + 1) * ry * ry + (int64_t)j * j * rx * rx <= (int64_t)rx * rx * ry * ry)
            w++;
        rect(cx - w, cy + j, 2 * w + 1, 1, c);
    }
}
static void fill_disc(int cx, int cy, int r, uint16_t c) { fill_ell(cx, cy, r, r, c); }
static void psy_stroke(int k, float u1, int ox, int oy, float s, int r, uint16_t c);

/* The screensaver's mascot (30 % of the time in place of the name): what each style shows in its own show, small, in
 * the saver's greys with the one colour, pumping with the kick: ro:MINImal a speaker's cone, suom1saundi the UFO,
 * FRE3tek the speaker wall's cone with its LED, schr4nz the gas mask (its lenses flash), p5ydub the Om */
static void draw_mascot(int cx, int cy, float env)
{
    float k = 1.0f + env * (SV_PUMP + SV_SWELL * 0.5f);
    int hit = env > 0.45f, j;
#define MS(v) ((int)((float)(v) * k + 0.5f))
    if (NEU) {                          /* an oscilloscope: its screen, the reese's wave, bent on the beat */
        int x;
        rect(cx - MS(44), cy - MS(30), MS(88), MS(60), C_DIM);
        rect(cx - MS(41), cy - MS(27), MS(82), MS(54), C_LINE);
        for (x = -MS(38); x < MS(38); x++) {
            float u = (float)x / (float)MS(38);
            float w = fsin(u * 1.5f) * 0.6f + fsin(u * 1.5f * (hit ? 3.1f : 2.0f)) * 0.3f;
            rect(cx + x, cy + (int)(w * (float)MS(20)), 1, 2, hit ? C_ACC : C_MID);
        }
    } else if (PSY) {                   /* the Om, in brown, its crescent and dot terracotta on the beat */
        int i;
        for (i = 0; i < 7; i++)
            psy_stroke(i, 1.0f, cx - 3, cy, 0.92f * k, 3, i == 6 && hit ? C_ACC : C_FG);
        fill_disc(cx - 3 + MS(-18 * 0.92f + 19 * 0.92f), cy + MS(-48 * 0.92f + 3), MS(4), hit ? C_ACC : C_MID);
    } else if (SCH) {                   /* the gas mask */
        fill_ell(cx, cy, MS(30), MS(40), C_DIM);
        for (j = -1; j <= 1; j += 2) {
            fill_disc(cx + j * MS(14), cy - MS(10), MS(10), C_MID);
            fill_disc(cx + j * MS(14), cy - MS(10), MS(7), hit ? C_ACC : C_LINE);
        }
        rect(cx - MS(7), cy + MS(2), MS(14), MS(12), C_MID);
        fill_disc(cx, cy + MS(26), MS(12), C_MID);
        fill_disc(cx, cy + MS(26), MS(8), C_DIM);
        for (j = -1; j <= 1; j++)
            rect(cx - MS(6), cy + MS(26) + j * MS(4), MS(12), hit ? 2 : 1, C_LINE);
    } else if (TEK) {                   /* a speaker: its box, the cone, the dust cap, the LED */
        rect(cx - MS(40), cy - MS(40), MS(80), MS(80), C_DIM);
        rect(cx - MS(37), cy - MS(37), MS(74), MS(74), C_LINE);
        fill_disc(cx, cy, MS(28), C_MID);
        fill_disc(cx, cy, MS(18), C_DIM);
        fill_disc(cx, cy, MS(7), C_LINE);
        rect(cx + MS(28), cy - MS(34), MS(5), MS(5), hit ? C_ACC : C_DIM);
    } else if (SUOMI) {                 /* the UFO: a dome, the saucer, three lamps */
        fill_ell(cx, cy - MS(10), MS(15), MS(13), C_FG);
        fill_ell(cx, cy + MS(4), MS(42), MS(13), C_MID);
        fill_ell(cx, cy + MS(11), MS(26), MS(5), C_DIM);
        for (j = -1; j <= 1; j++)
            fill_disc(cx + j * MS(22), cy + MS(4), MS(3), hit ? C_ACC : C_LINE);
    } else if (DUBT) {                  /* dubt3ch: a drop and its rings, the newest lit on the beat */
        for (j = 3; j >= 1; j--) {
            fill_disc(cx, cy, MS(12 * j + (hit ? 4 : 0)), j == 1 && hit ? C_ACC : j == 1 ? C_MID : C_DIM);
            fill_disc(cx, cy, MS(12 * j - 3 + (hit ? 4 : 0)), C_BG);
        }
        fill_disc(cx, cy, MS(5), hit ? C_ACC : C_MID);
    } else if (ELEC) {                  /* el3ctro: a robot's head, its eyes on the beat */
        rect(cx - MS(30), cy - MS(26), MS(60), MS(52), C_MID);
        rect(cx - MS(26), cy - MS(22), MS(52), MS(44), C_LINE);
        rect(cx - MS(18), cy - MS(10), MS(12), MS(8), hit ? C_ACC : C_DIM);
        rect(cx + MS(6), cy - MS(10), MS(12), MS(8), hit ? C_ACC : C_DIM);
        for (j = 0; j < 5; j++)
            rect(cx - MS(15) + j * MS(7), cy + MS(10), MS(4), MS(hit && (j & 1) ? 6 : 3), C_MID);
        rect(cx - MS(2), cy - MS(36), MS(4), MS(10), C_MID);
    } else if (TWOS) {                  /* 2st3p: two steps, the second one lit on the beat */
        rect(cx - MS(40), cy, MS(40), MS(26), hit ? C_MID : C_ACC);
        rect(cx, cy - MS(26), MS(40), MS(52), hit ? C_ACC : C_MID);
    } else if (FREI) {                  /* fr3i: six bars, one a genre in its colour, the playing one lit */
        for (j = 0; j < 6; j++)
            rect(cx - MS(40), cy - MS(33) + j * MS(12), MS(80), MS(8), hit && (int)(R.gstep_ui % 6u) == j ? FR_GC[j] : C_DIM);
    } else {                            /* ro:MINImal: a speaker cone alone, a ring and a dot */
        fill_disc(cx, cy, MS(34), C_MID);
        fill_disc(cx, cy, MS(26), C_LINE);
        fill_disc(cx, cy, MS(9), hit ? C_ACC : C_FG);
    }
#undef MS
}

static void draw_saver(void)
{
    const char *name = SV_NAME;
    int k, n, letters = DUBT || ELEC ? 7 : TWOS ? 5 : FREI ? 4 : NEU ? 9 : PSY ? 6 : TEKV ? 7 : STYLE ? 11 : 9, lit = R.playing ? (int)(R.gstep_ui % (uint32_t)letters) : -1;   /* the step's
                                                                                 * letter (not the colon) */
    float hw = (float)(6 * sv_len() - 1) * 0.5f;   /* half the name's width, in font pixels */
    float cx = (float)R.sv_x * (1.0f / 16.0f), cy = (float)R.sv_y * (1.0f / 16.0f), env = (float)R.sv_env * (1.0f / 255.0f);
    {                                   /* behind it, dimmed: the sequencer's 16 x 6 dots, lit by what plays */
        const uint16_t TC[ROMI_TRACKS] = {C_ACC, C_FG, RGB(176, 173, 163), RGB(200, 160, 120), C_FG, C_MID};
        int t, i;
        for (t = 0; t < ROMI_TRACKS; t++) {
            int y = 72 + t * 18;
            if (cv_y0 > y + 12 || cv_y0 + ROMI_STRIP_H < y - 4)
                continue;
            for (i = 0; i < 16; i++) {
                int g = R.sv_glow[t][i] * 3 / 5, x = 32 + i * 11, sz;   /* (at most 60 %: the name in front) */
                uint16_t c = TC[t];
                if (g < 8) {
                    rect(x + 3, y + 3, 2, 2, C_LINE);
                    continue;
                }
                c = (uint16_t)(((c >> 11) * g / 255) << 11 | (((c >> 5) & 63) * g / 255) << 5 | (c & 31) * g / 255);
                sz = g > 100 ? 8 : g > 45 ? 6 : 4;
                rect(x + 4 - sz / 2, y + 4 - sz / 2, sz, sz, c);
            }
        }
    }
    if (R.sv_mascot) {
        if (!(cv_y0 > (int)cy + 56 || cv_y0 + ROMI_STRIP_H < (int)cy - 56))
            draw_mascot((int)cx, (int)cy, env);
        return;
    }
    if (cv_y0 > (int)cy + 24 || cv_y0 + ROMI_STRIP_H < (int)cy - 24)
        return;
    for (n = 0, k = 0; name[k]; k++) {
        int g = glyph((uint8_t)name[k]), col, row, letter = name[k] != ':' ? n++ : -2;
        uint16_t c = letter == lit ? C_ACC : C_MID;
        for (col = 0; col < 5; col++)
            for (row = 0; row < 7; row++)
                if (FONT[g][col] >> row & 1) {
                    /* the pixel's place from the name's middle, in font pixels. A ball: all of it swells, the
                     * middle more, falling off with the square of the distance (30: half the name's width); each
                     * pixel as big as the swell is steep there, so no letter runs into the next */
                    float u = (float)(k * 6 + col) - hw + 0.5f, v = (float)row - 3.0f;
                    float r2 = (u * u + v * v) / (hw * hw);
                    float f = 1.0f + env * (SV_PUMP + SV_SWELL * (1.0f - r2));
                    float sz = SV_PX * (1.0f + env * (SV_PUMP + SV_SWELL * (1.0f - 3.0f * r2)));
                    rect((int)(cx + u * SV_PX * f - sz * 0.5f), (int)(cy + v * SV_PX * f - sz * 0.5f),
                         (int)(sz + 0.99f), (int)(sz + 0.99f), c);
                }
    }
}

/* the animation, a frame: the kick swells the name and sends a ring; the name moves */
static void saver_frame(void)
{
    int k, w = (int)((float)(6 * sv_len()) * 0.5f * SV_PX * (1.0f + SV_PUMP + SV_SWELL)) + 2;
    int h = (int)(4.0f * SV_PX * (1.0f + SV_PUMP + SV_SWELL)) + 2;
    if (R.sv_mascot)                    /* the mascot is a box of about 100 x 100 */
        w = h = 56;
    R.sv_env = (uint8_t)(R.sv_env * 3 / 4);   /* settles in about 150 ms */
    for (k = 0; k < ROMI_TRACKS; k++) {
        uint32_t h = R.hits[k], i;
        for (i = 0; i < 16; i++)
            R.sv_glow[k][i] = (uint8_t)(R.sv_glow[k][i] * 7 / 8);
        if (h != R.sv_hits[k]) {
            R.sv_hits[k] = h;
            R.sv_glow[k][R.pos[k] & 15u] = 255;
            if (k == ROMI_KICK)
                R.sv_env = 255;
        }
    }
    if (!R.playing && urand(4) == 0)    /* stopped: the dots twinkle */
        R.sv_glow[urand(ROMI_TRACKS)][urand(16)] = (uint8_t)(120 + urand(100));
    R.sv_x += R.sv_dx;
    R.sv_y += R.sv_dy;
    if (R.sv_x < w << 4 || R.sv_x > (ROMI_W - w) << 4)
        R.sv_dx = (int16_t)-R.sv_dx, R.sv_x += R.sv_dx;
    if (R.sv_y < h << 4 || R.sv_y > (ROMI_H - h) << 4)
        R.sv_dy = (int16_t)-R.sv_dy, R.sv_y += R.sv_dy;
}

/* GLO held, the change of style, at 30 frames a second. First the picture collapses like an old tube's: to a
 * bright band, a line, a dot (CRT_FRAMES). To suom1saundi then: a green 8-bit UFO comes down over a forest in greys
 * and lands in its clearing (frames 0..47), the screen zooms onto it as it shakes (48..65), it explodes and out of
 * it the name, in suom1saundi's letters (66..104). A world of 120 x 120 big pixels, drawn twice the size and zoomed
 * around a focus. To ro:MINImal: black, clean, the name flies in, huge, and settles (FLY_FRAMES) */
#define CRT_FRAMES 14
#define UFO_FRAMES 105
#define FLY_FRAMES 46
#define TEK_FRAMES 66
#define SCH_FRAMES 70
#define PSY_FRAMES 86
#define NEU_FRAMES 72
#define FR_FRAMES 66
#define DT_FRAMES 72
#define EL_FRAMES 66
#define TS_FRAMES 66
#define FADE_OF(u) ((u) >= 3u ? (u) + 1u : (u))   /* the show's name faded into the pages (3..10: 4..11) */
#define JG_OF(u) ((u) >= 3u ? 2u * (u) - 1u : (u))   /* the show's sound (3..10: 5, 7 .. 19; at power-on one more) */
#define CHANGE_MS(m) ((uint32_t)(CRT_FRAMES + ((m) == 1u ? UFO_FRAMES : (m) == 3u ? TEK_FRAMES : (m) == 4u ? SCH_FRAMES \
                                                 : (m) == 5u ? PSY_FRAMES : (m) == 6u ? NEU_FRAMES : (m) == 7u ? FR_FRAMES \
                                                 : (m) == 8u ? DT_FRAMES : (m) == 9u ? EL_FRAMES : (m) == 10u ? TS_FRAMES \
                                                 : FLY_FRAMES)) * 33u)
#define GREY(v) RGB(v, v, v)
static float uf_fx, uf_fy, uf_z;        /* the focus, in world pixels; a world pixel, in screen pixels */
static void wpx(float x, float y, float w, float h, uint16_t c)
{
    int x0 = (int)(120.0f + (x - uf_fx) * uf_z + 1000.0f) - 1000, y0 = (int)(120.0f + (y - uf_fy) * uf_z + 1000.0f) - 1000;
    int x1 = (int)(120.0f + (x + w - uf_fx) * uf_z + 1000.0f) - 1000, y1 = (int)(120.0f + (y + h - uf_fy) * uf_z + 1000.0f) - 1000;
    if (y1 < cv_y0 || y0 >= cv_y0 + ROMI_STRIP_H || x1 < 0 || x0 >= ROMI_W)
        return;
    rect(x0, y0, x1 - x0 > 0 ? x1 - x0 : 1, y1 - y0 > 0 ? y1 - y0 : 1, c);
}
static uint32_t uf_hash(uint32_t x)
{
    x ^= x >> 16;
    x *= 2146121005u;
    x ^= x >> 15;
    x *= 2221713035u;
    return x ^ x >> 16;
}
static void uf_pine(float x, float base, int h, uint16_t c, uint16_t trunk)
{
    int j, tier = h / 3 > 0 ? h / 3 : 1;
    for (j = 0; j < h; j++) {           /* three tiers, each wider than the one above */
        int w = 1 + 2 * (j % tier / 2 + j / tier);
        wpx(x - (float)w * 0.5f, base - 4.0f - (float)(h - j), (float)w, 1.0f, c);
    }
    wpx(x - 1.0f, base - 4.0f, 2.0f, 4.0f, trunk);
}
static void draw_suomi_name(void)
{
    int i = text(21, 109, "SUOM", C_FG, 3);
    i = text(i, 109, "1", RGB(170, 255, 60), 3);
    text(i, 109, "SAUNDI", C_FG, 3);
}
static void draw_ufo(int f)
{
    static const char *const SHIP[7] = {"    .ooo.    ", "   .ooooo.   ", "  GGGGGGGGG  ", " GGGGGGGGGGGG",
                                        "GLGGLGGLGGLGG", "  ddddddddd  ", "   d     d   "};
    int i, j;
    float ux, uy, zz;
    if (f >= 66) {                      /* the bang: a flash, then the pieces fly from the middle */
        int e = f - 66;
        if (e < 2) {
            rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, e ? RGB(170, 255, 60) : GREY(255));
            return;
        }
        for (i = 0; i < 48; i++) {
            uint32_t h = uf_hash((uint32_t)i + 77u);
            float a = (float)i * (1.0f / 48.0f) + (float)(h & 255u) * (0.02f / 255.0f);   /* in turns */
            float sp = 4.0f + (float)(h >> 8 & 15u) * 0.6f, r = sp * (float)e;
            int sz = 12 - e / 2 > 3 ? 12 - e / 2 : 3;
            static const uint16_t PC[4] = {RGB(60, 220, 80), RGB(255, 230, 90), RGB(255, 255, 255), RGB(255, 98, 44)};
            rect((int)(120.0f + fsin(a + 0.25f) * r) - sz / 2, (int)(120.0f + fsin(a) * r) - sz / 2, sz, sz, PC[(h >> 12) & 3u]);
        }
        for (i = 0; i < 32; i++) {      /* the ring */
            float a = (float)i * (1.0f / 32.0f), r = 14.0f * (float)e;
            rect((int)(120.0f + fsin(a + 0.25f) * r) - 2, (int)(120.0f + fsin(a) * r) - 2, 4, 4, GREY(200));
        }
        if (e >= 9)                     /* the name, as suom1saundi writes it */
            draw_suomi_name();
        return;
    }
    zz = f < 48 ? 0.0f : (float)(f - 48) * (1.0f / 17.0f);
    zz = zz * zz * (3.0f - 2.0f * zz);
    uf_z = 2.0f * (1.0f + 2.6f * zz);
    uf_fx = 60.0f;
    uf_fy = 60.0f + 28.0f * zz;
    if (f > 56) {                       /* it shakes before it goes */
        uf_fx += (float)((int)(uf_hash((uint32_t)f) & 3u) - 1) * 0.35f;
        uf_fy += (float)((int)(uf_hash((uint32_t)f + 9u) & 3u) - 1) * 0.35f;
    }
    /* the sky: stars that twinkle, a moon */
    for (i = 0; i < 26; i++) {
        uint32_t h = uf_hash((uint32_t)i * 7u + 3u);
        int v = (h >> 16 & 3u) == (uint32_t)(f / 4 & 3) ? 230 : 110;
        wpx((float)(h % 118u), (float)(h >> 8 & 63u), 1.0f, 1.0f, GREY(v));
    }
    for (j = -7; j <= 7; j++) {
        int w = 0;
        while ((w + 1) * (w + 1) + j * j <= 49)
            w++;
        wpx(95.0f - (float)w, 22.0f + (float)j, (float)(2 * w + 1), 1.0f, GREY(196));
    }
    wpx(92.0f, 19.0f, 2.0f, 2.0f, GREY(160));
    wpx(97.0f, 24.0f, 3.0f, 2.0f, GREY(160));
    /* the forest: a far row, the ground, a near row around the clearing */
    for (i = 0; i < 15; i++)
        uf_pine((float)(i * 9) + (float)(uf_hash((uint32_t)i) & 3u), 98.0f, 16 + (int)(uf_hash((uint32_t)i + 40u) % 9u), GREY(62), GREY(40));
    wpx(0.0f, 96.0f, 120.0f, 24.0f, GREY(30));
    for (i = 0; i < 40; i++) {
        uint32_t h = uf_hash((uint32_t)i + 200u);
        wpx((float)(h % 120u), 97.0f + (float)(h >> 8 & 15u) * 1.4f, 2.0f, 1.0f, GREY(52));
    }
    {
        static const int8_t NX[8] = {4, 15, 27, 39, 82, 94, 105, 116};
        for (i = 0; i < 8; i++)
            uf_pine((float)NX[i], 112.0f + (float)(i & 1) * 4.0f, 26 + (int)(uf_hash((uint32_t)i + 90u) % 12u),
                    GREY(i & 1 ? 128 : 100), GREY(70));
    }
    /* the UFO: down an easing arc, wobbling; lands at frame 36 */
    if (f < 36) {
        float u = (float)f * (1.0f / 36.0f), d = 1.0f - u;
        ux = 8.0f + 52.0f * u + 7.0f * fsin(u * 1.75f) * d;
        uy = -4.0f + 100.0f * (1.0f - d * d);
    } else {
        ux = 60.0f;
        uy = 96.0f;
    }
    if (f >= 22 && f < 48) {            /* the beam, dotted, flickering */
        for (j = (int)uy; j < 96; j += 2)
            for (i = -5 - (96 - j) / 5; i <= 5 + (96 - j) / 5; i += 2)
                if (((uint32_t)(i + j + f)) & 1u)
                    wpx(ux + (float)i, (float)j, 1.0f, 1.0f, RGB(120, 200, 130));
    }
    if (f >= 36 && f < 52) {            /* dust where it set down */
        int e = f - 36;
        for (i = 0; i < 6; i++)
            wpx(ux - 14.0f - (float)(e * (i + 2)) * 0.3f, 94.0f - (float)(i & 1), 1.0f, 1.0f, GREY(150 - e * 6));
        for (i = 0; i < 6; i++)
            wpx(ux + 14.0f + (float)(e * (i + 2)) * 0.3f, 94.0f - (float)(i & 1), 1.0f, 1.0f, GREY(150 - e * 6));
    }
    for (j = 0; j < 7; j++) {
        if (j == 6 && f < 30)           /* the legs come out late */
            continue;
        for (i = 0; i < 13; i++) {
            char ch = SHIP[j][i];
            uint16_t c;
            if (ch == ' ')
                continue;
            c = ch == 'o' ? RGB(180, 255, 200) : ch == '.' ? RGB(90, 170, 120) : ch == 'G' ? RGB(60, 220, 80)
                : ch == 'd' ? RGB(30, 110, 50)
                : (i / 3 + f / 3) % 3 == 0 || f > 56 ? RGB(255, 240, 120) : RGB(255, 255, 255);
            wpx(ux - 13.0f + (float)(2 * i), uy - 14.0f + (float)(2 * j), 2.0f, 2.0f, c);   /* a ship pixel: 2 x 2 */
        }
    }
}

/* the tube collapses: the picture shrinks to a bright band around the middle (frames 0..5), then a line that
 * narrows to a dot and goes out */
static void draw_main(uint16_t *px, int strip);
static void draw_crt(uint16_t *px, int strip, int f)
{
    int y, x;
    if (f < 6) {
        float u = (float)(f + 1) * (1.0f / 6.0f), hh = 120.0f * (1.0f - u) * (1.0f - u) + 1.0f;
        int w = (int)(u * 26.0f);       /* toward white, of 32 */
        draw_main(px, strip);
        cv = px;
        cv_y0 = strip * ROMI_STRIP_H;
        for (y = 0; y < ROMI_STRIP_H; y++) {
            float d = (float)(cv_y0 + y) + 0.5f - 120.0f;
            uint16_t *row = px + y * ROMI_W;
            if (d > hh || d < -hh) {
                for (x = 0; x < ROMI_W; x++)
                    row[x] = C_BG;
                continue;
            }
            for (x = 0; x < ROMI_W; x++) {
                uint32_t c = row[x], r = c >> 11, g = c >> 5 & 63u, b = c & 31u;
                r += (31u - r) * (uint32_t)w / 32u;
                g += (63u - g) * (uint32_t)w / 32u;
                b += (31u - b) * (uint32_t)w / 32u;
                row[x] = (uint16_t)(r << 11 | g << 5 | b);
            }
        }
        return;
    }
    cv = px;
    cv_y0 = strip * ROMI_STRIP_H;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, C_BG);
    {
        float u = (float)(f - 6) * (1.0f / (float)(CRT_FRAMES - 6));
        int w = (int)(240.0f * (1.0f - u) * (1.0f - u) * (1.0f - u)) + 4, v = f < CRT_FRAMES - 2 ? 255 : 150;
        rect(120 - w / 2, 119, w, 2, RGB(v, v, v));
        rect(120 - w / 2 - 2, 118, w + 4, 1, GREY(90));
        rect(120 - w / 2 - 2, 121, w + 4, 1, GREY(90));
        rect(118, 117, 4, 6, RGB(v, v, v));
    }
}

/* to ro:MINImal: the name, clean on black, flies in from huge and settles; it fades up as it comes */
/* FRE3tek: a wall of speakers pumping at 180 (a beat each 10 frames), then the name slams in, its 3 dark red */
#define TEK_RED RGB(178, 22, 34)
static void draw_tek_name(int sc, int y)
{
    int w = 7 * 6 * sc - sc, x = 120 - w / 2;
    x = text(x, y, "FRE", C_FG, sc);
    x = text(x, y, "3", TEK_RED, sc);
    text(x, y, "TEK", C_FG, sc);
}
static void draw_tek(int f)
{
    int s, c, beat = f % 10 < 3, dy = beat ? 2 : 0;
    for (s = 0; s < 3; s++)
        for (c = 0; c < 3; c++) {
            int x = 14 + s * 74, y = 52 + c * 56 + dy, r = beat ? 19 : 15, j;
            rect(x, y, 66, 52, GREY(90));
            rect(x + 2, y + 2, 62, 48, GREY(34));
            for (j = -r; j <= r; j++) {     /* the cone */
                int w = 0;
                while ((w + 1) * (w + 1) + j * j <= r * r)
                    w++;
                rect(x + 33 - w, y + 26 + j, 2 * w + 1, 1, GREY(64));
            }
            rect(x + 30, y + 23, 7, 7, GREY(16));
            rect(x + 56, y + 6, 4, 4, beat ? TEK_RED : GREY(50));   /* the LED */
        }
    if (f >= 30) {                      /* the name slams in */
        int e = f - 30, sc = e < 5 ? 9 - e : 4;
        if (e < 2)
            rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, e ? GREY(40) : TEK_RED);
        rect(0, 120 - 7 * sc / 2 - 8, ROMI_W, 7 * sc + 16, C_BG);
        draw_tek_name(sc, 120 - 7 * sc / 2);
        if (e >= 10)
            text(120 - text_w("SOUND SYSTEM", 1) / 2, 120 + 7 * sc / 2 + 2, "SOUND SYSTEM", GREY(150), 1);
    }
}

/* schr4nz: warning stripes slide in from top and bottom, a gas mask comes up out of the dark and breathes at 150 (a
 * beat each 12 frames: the lenses flash, the filter puffs), then the name comes down like a press, its 4 yellow */
#define SCH_YEL RGB(255, 204, 0)
static void draw_sch_name(int sc, int y)
{
    int w = 7 * 6 * sc - sc, x = 120 - w / 2;
    x = text(x, y, "SCHR", C_FG, sc);
    x = text(x, y, "4", SCH_YEL, sc);
    text(x, y, "NZ", C_FG, sc);
}
static void sch_stripes(int y0, int h, int off)   /* yellow and black, diagonal, 12 px */
{
    int y, x;
    for (y = y0; y < y0 + h; y++) {
        if (y < cv_y0 || y >= cv_y0 + ROMI_STRIP_H)
            continue;
        for (x = (y + off) % 24 - 24; x < ROMI_W; x += 24) {
            int x0 = x < 0 ? 0 : x, x1 = x + 12 > ROMI_W ? ROMI_W : x + 12;
            if (x1 > x0)
                rect(x0, y, x1 - x0, 1, SCH_YEL);
        }
    }
}
static void sch_ell(int cx, int cy, int rx, int ry, uint16_t c)   /* a filled ellipse */
{
    int j;
    for (j = -ry; j <= ry; j++) {
        int w = 0;
        if (cy + j < cv_y0 || cy + j >= cv_y0 + ROMI_STRIP_H)
            continue;                   /* (only this strip's rows: five strips a frame) */
        while ((w + 1) * (w + 1) * ry * ry + j * j * rx * rx <= rx * rx * ry * ry)
            w++;
        rect(cx - w, cy + j, 2 * w + 1, 1, c);
    }
}
static void draw_sch(int f)
{
    int in = f < 10 ? f : 10, lv = f < 8 ? 0 : f < 24 ? (f - 8) * 16 : 256, b = f % 12, beat = b < 3, k;
#define SG(v) GREY((v) * lv / 256)
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, RGB(26, 29, 32));   /* steel, already (C_BG is still FRE3tek's) */
    sch_stripes(-24 + in * 24 / 10, 24, f * 2);              /* the bands slide in */
    sch_stripes(ROMI_H - in * 24 / 10, 24, f * 2);
    if (lv) {
        rect(0, 70, 54, 9, SG(40));                         /* the straps */
        rect(186, 70, 54, 9, SG(40));
        sch_ell(120, 102, 64, 76, SG(78));                  /* the rubber */
        sch_ell(120, 104, 58, 70, SG(58));
        for (k = 0; k < 2; k++) {                           /* the lenses */
            int ex = k ? 148 : 92;
            sch_ell(ex, 86, 23, 23, SG(118));
            sch_ell(ex, 86, 18, 18, beat && f >= 24 ? SCH_YEL : RGB(52 * lv / 256, 46 * lv / 256, 12 * lv / 256));
            rect(ex - 10, 75, 5, 3, SG(200));               /* the glint */
        }
        rect(104, 112, 32, 20, SG(92));                     /* the snout */
        sch_ell(74, 140, 10, 10, SG(100));                  /* the valves */
        sch_ell(166, 140, 10, 10, SG(100));
        sch_ell(120, 152, 23, 23, SG(150));                 /* the filter */
        sch_ell(120, 152, 19, 19, SG(112));
        for (k = -2; k <= 2; k++)                           /* its grille, wider on the breath */
            rect(106, 151 + k * 6 - (beat ? 1 : 0), 28, beat ? 3 : 2, SG(36));
        if (f >= 24 && b < 8)                               /* the puff */
            for (k = 0; k < 5; k++)
                rect(120 + (k - 2) * 9 + (int)(uf_hash((uint32_t)(f / 12 * 7 + k)) % 5u) - 2, 176 - b * 3 - (k & 1) * 4,
                     3 + (k & 1), 3, GREY(150 - b * 16));
    }
#undef SG
    if (f >= 42) {                      /* the press */
        int e = f - 42, sc = e < 5 ? 9 - e : 4;
        if (e < 2)
            rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, e ? GREY(60) : SCH_YEL);
        rect(0, 196 - 7 * sc / 2 - 6, ROMI_W, 7 * sc + 12, RGB(26, 29, 32));
        draw_sch_name(sc, 196 - 7 * sc / 2);
        if (e >= 10)
            text(120 - text_w("BIS ZUM SCHLUSS", 1) / 2, 28, "BIS ZUM SCHLUSS", GREY(170), 1);
    }
}

/* psydub: an Om, drawn stroke by stroke in earth tones on sand, a warm sun behind it and rings that breathe at 100 (a
 * beat each 18 frames); then the name arrives, and its echoes after it (a dotted eighth apart, each fainter: dub) */
#define PSY_BROWN RGB(74, 52, 38)
#define PSY_TERRA RGB(181, 89, 60)
#define PSY_OCHRE RGB(201, 143, 43)
#define PSY_OLIVE RGB(107, 107, 58)
#define PSY_SAND RGB(233, 221, 195)
static void draw_psy_name(int sc, int y, int echoes)
{
    int w = 6 * 6 * sc - sc, x0, x, k;
    if (echoes > 2)
        echoes = 2;
    x0 = 120 - w / 2 - echoes * 6 * sc / 2;
    x = text(x0, y, "P", PSY_BROWN, sc);
    x = text(x, y, "5", PSY_TERRA, sc);
    x = text(x, y, "YDUB", PSY_BROWN, sc);
    for (k = 1; k <= echoes; k++)       /* the last letter goes on, fainter each time: the delay's repeats */
        x = text(x, y, "B", mix565(PSY_SAND, PSY_BROWN, 150u - (uint32_t)k * 55u), sc);
}
#define psy_disc fill_disc
/* the Om as seven cubic strokes in a 100 x 100 box: the two lobes of the "3", the curl under them, the tail that
 * rises from the waist and turns down, the crescent; and the dot above it */
static const int8_t PSY_OM[7][8] = {
    {22, 26, 20, 6, 60, 4, 60, 28},
    {60, 28, 60, 46, 40, 46, 28, 44},
    {28, 44, 74, 40, 80, 70, 60, 80},
    {60, 80, 44, 96, 16, 90, 20, 70},
    {52, 43, 74, 30, 98, 36, 94, 60},
    {94, 60, 92, 78, 74, 76, 74, 66},
    {64, 12, 70, 32, 86, 32, 90, 12},
};
static void psy_stroke(int k, float u1, int ox, int oy, float s, int r, uint16_t c)
{
    const int8_t *q = PSY_OM[k];
    int i, n = 24;
    if (u1 <= 0.0f)
        return;
    for (i = 0; i <= n; i++) {
        float u = u1 * (float)i * (1.0f / (float)n), v = 1.0f - u;
        float b0 = v * v * v, b1 = 3.0f * v * v * u, b2 = 3.0f * v * u * u, b3 = u * u * u;
        float x = b0 * q[0] + b1 * q[2] + b2 * q[4] + b3 * q[6], y = b0 * q[1] + b1 * q[3] + b2 * q[5] + b3 * q[7];
        psy_disc(ox + (int)((x - 58.0f) * s + 1000.5f) - 1000, oy + (int)((y - 50.0f) * s + 1000.5f) - 1000, r, c);
    }
}
/* neur0funk: a lab's oscilloscope on black, its grid in a dark green. A clean sine; a second wave a few cents off
 * joins it and they beat into a reese, bent harder and harder; rows of the picture slip sideways, lines flash cyan
 * and magenta; then the name comes in letter by letter, split into colours, and settles, the 0 toxic green */
#define NEU_GRN RGB(0, 255, 176)
#define NEU_MAG RGB(255, 40, 160)
#define NEU_CYA RGB(40, 200, 255)
static void draw_neu_name(int sc, int y, int e)   /* e: frames since the name came; 99: settled */
{
    static const char NM[] = "NEUR0FUNK";
    int i, w = 9 * 6 * sc - sc, x0 = 120 - w / 2;
    for (i = 0; i < 9; i++) {
        char one[2];
        int x = x0 + i * 6 * sc, j = 0, settled = e >= i * 2 + 8;
        uint32_t h = uf_hash((uint32_t)(e * 31 + i));
        if (e < i * 2)
            continue;                   /* not yet */
        one[0] = NM[i];
        one[1] = 0;
        if (!settled) {                 /* coming in: jittered, split into magenta and cyan */
            j = (int)(h % 7u) - 3;
            text(x - 2, y + j, one, NEU_MAG, sc);
            text(x + 2, y - j, one, NEU_CYA, sc);
        }
        text(x, y + j / 2, one, i == 4 ? NEU_GRN : RGB(230, 236, 232), sc);
    }
}
/* fr3i: six lanes, one a genre in its colour, come in from both sides, shrink into the empty grid; the name */
static void draw_frei_name(int sc, int y)
{
    int w = 4 * 6 * sc - sc, x = 120 - w / 2;
    x = text(x, y, "FR", C_FG, sc);
    x = text(x, y, "3", FR_VIO, sc);
    text(x, y, "I", C_FG, sc);
}
static void draw_frei(int f)
{
    int i, k;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, 0x0000u);   /* black (C_BG may still be the style before) */
    for (i = 0; i < 6; i++) {
        int y = 36 + i * 30, h = f < 24 ? 18 : f < 34 ? 18 - (f - 24) * 16 / 10 : 2, off = f < 24 ? (24 - f) * 11 - i * 6 : 0;
        int x = i & 1 ? (off > 0 ? off : 0) : (off > 0 ? -off : 0);
        if (off >= 240)
            continue;
        rect(x < 0 ? 0 : x, y + (18 - h) / 2, ROMI_W - (x < 0 ? -x : x), h, FR_GC[i]);
        if (f < 24)
            text((i & 1 ? x : 0) + 8 + (x < 0 ? 0 : 0), y + 5, FR_GN[i], 0x0000u, 1);
        if (f >= 28)                    /* the empty steps along each lane */
            for (k = 0; k < 16; k++)
                rect(10 + k * 14, y + 4, 9, 9, f >= 34 ? RGB(44, 43, 40) : FR_GC[i]);
    }
    if (f >= 36) {                      /* the name */
        int e = f - 36, sc = e < 5 ? 10 - e : 5;
        rect(0, 120 - 7 * sc / 2 - 8, ROMI_W, 7 * sc + 16, 0x0000u);
        draw_frei_name(sc, 120 - 7 * sc / 2);
        if (e >= 10)
            text(120 - text_w("OHNE GRENZEN", 1) / 2, 160, "OHNE GRENZEN", FR_VIO, 1);
    }
}

/* the names of dubt3ch, el3ctro, 2st3p (g 7..9), the 3 in the accent; echo: copies trailing, as through a delay */
static void draw_new_name(int g, int sc, int y, int echo)
{
    static const char *const A[3] = {"DUBT", "EL", "2ST"}, *const B[3] = {"CH", "CTRO", "P"};
    static const int N[3] = {7, 7, 5};
    int k = g - 7, w = N[k] * 6 * sc - sc, x0 = 120 - w / 2, e, x;
    uint16_t acc = FR_GC[g];
    for (e = echo; e >= 0; e--) {   /* the echoes first, darker, further on */
        uint32_t lv = (uint32_t)(150 >> e);
        uint16_t fg = e ? mix565(C_BG, C_FG, lv) : C_FG, ac = e ? mix565(C_BG, acc, lv) : acc;
        x = text(x0 + e * sc, y + e * sc * 4, A[k], fg, sc);   /* (the echoes below, fainter, a little later) */
        x = text(x, y + e * sc * 4, "3", ac, sc);
        text(x, y + e * sc * 4, B[k], fg, sc);
    }
}
/* dubt3ch: a drop falls into dark water, its rings spread and fade; the name with its echoes */
static void draw_dubt(int f)
{
    int j;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, RGB(5, 9, 22));
    if (f < 8)                          /* the drop */
        fill_disc(120, 20 + f * 12, 4, RGB(150, 190, 255));
    for (j = 5; j >= 0; j--) {          /* six rings, one every five frames */
        int r = (f - 8 - j * 5) * 5;
        uint32_t lv;
        if (r <= 0 || r > 170)
            continue;
        lv = (uint32_t)(256 - r * 256 / 170);
        fill_ell(120, 120, r, r * 2 / 5 + 1, mix565(RGB(5, 9, 22), RGB(70, 120, 255), lv));
        fill_ell(120, 120, r - 3 > 0 ? r - 3 : 0, (r - 3) * 2 / 5 > 0 ? (r - 3) * 2 / 5 : 0, RGB(5, 9, 22));
    }
    if (f >= 36) {
        int e = f - 36;
        draw_new_name(7, 5, 70, e < 9 ? e / 3 : 3);
        if (e >= 14)
            text(120 - text_w("DUB TECHNO", 1) / 2, 196, "DUB TECHNO", RGB(70, 120, 255), 1);
    }
}
/* el3ctro: a grid runs toward you under a black sky, a sun of lines on the horizon; the name in chrome */
static void draw_elec(int f)
{
    int j, y;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, 0x0000u);
    for (j = 0; j < 6; j++)             /* the sun: bars, cut by the lines */
        rect(70, 60 + j * 8, 100, 5 - j * 4 / 6, mix565(RGB(255, 60, 180), RGB(0, 220, 255), (uint32_t)(j * 50)));
    rect(0, 108, ROMI_W, 2, RGB(0, 220, 255));
    for (j = 0; j < 8; j++) {           /* the cross lines, coming closer */
        float z = (float)((j * 8 + f * 2) % 64) / 64.0f;
        y = 110 + (int)(z * z * 130.0f);
        rect(0, y, ROMI_W, 1, mix565(0x0000u, RGB(0, 220, 255), (uint32_t)(60 + z * 196.0f)));
    }
    for (j = -6; j <= 6; j++)           /* the lines to the horizon */
        for (y = 110; y < 240; y += 3) {
            int x = 120 + j * (y - 110) * 3 / 2;
            if (x >= 0 && x < ROMI_W)
                rect(x, y, 1, 2, RGB(0, 150, 190));
        }
    if (f >= 30) {
        int e = f - 30, sc = e < 2 ? 6 - e : 4, yy = 70 - 7 * sc / 2;
        rect(0, yy - 6, ROMI_W, 7 * sc + 12, 0x0000u);
        draw_new_name(8, sc, yy, 0);
        if (e >= 2)                     /* chrome: a line through it */
            rect(0, yy + 3 * sc, ROMI_W, 1, 0x0000u);
        if (e >= 12)
            text(120 - text_w("DETROIT ELECTRO", 1) / 2, 140, "DETROIT ELECTRO", RGB(255, 60, 180), 1);
    }
}
/* 2st3p: a pirate radio's dial, the needle searching through the static, finding the station; the name */
static void draw_twos(int f)
{
    int j, nx = 20 + (f < 30 ? f * 6 : 180) - (f < 30 ? (int)(fsin((float)f * 0.37f) * 12.0f) : 0);
    uint32_t r = 0x9E3779B9u * (uint32_t)(f + 1);
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, RGB(18, 5, 20));
    rect(10, 150, 220, 40, RGB(40, 14, 38));
    for (j = 0; j <= 20; j++)           /* the scale, 88 to 108 */
        rect(20 + j * 10, 156, 1, j & 1 ? 6 : 12, RGB(230, 200, 220));
    text(16, 176, "88", RGB(230, 200, 220), 1);
    text(212, 176, "108", RGB(230, 200, 220), 1);
    rect(nx, 150, 2, 40, RGB(255, 60, 180));   /* the needle */
    if (f < 32)                         /* static: grains, fewer as it tunes in */
        for (j = 0; j < 90 - f * 2; j++) {
            r = r * 1664525u + 1013904223u;
            rect((int)(r >> 8) % 240, 20 + (int)(r >> 20) % 120, 2, 2, (r & 0x300u) ? RGB(120, 100, 120) : RGB(230, 220, 230));
        }
    if (f >= 32) {
        int e = f - 32, sc = e < 3 ? 8 - e : 5, bump = (e / 4) & 1 ? 2 : 0;   /* the name: on the two-step */
        draw_new_name(9, sc, 70 - 7 * sc / 2 - bump, 0);
        if (e >= 8)
            text(120 - text_w("101.3 FM", 2) / 2, 120, "101.3 FM", RGB(255, 60, 180), 2);
    }
}

static void draw_neu(int f)
{
    int x, y, py = 0, k;
    float a = f < 12 ? 0.0f : f < 40 ? (float)(f - 12) * (1.0f / 28.0f) : 1.0f;   /* how much reese */
    float amp = f < 6 ? (float)f * (1.0f / 6.0f) : 1.0f, dirt = 1.0f + a * 4.0f;
    int name = f >= 44, e = f - 44;
    uint16_t wc = name ? RGB(0, 110, 80) : NEU_GRN;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, 0x0000u);   /* black, already (C_BG is still schr4nz's steel) */
    for (x = 0; x < ROMI_W; x += 24)    /* the grid */
        rect(x, cv_y0, 1, ROMI_STRIP_H, RGB(0, 44, 30));
    for (y = 0; y < ROMI_H; y += 24)
        rect(0, y, ROMI_W, 1, RGB(0, 44, 30));
    rect(0, 120, ROMI_W, 1, RGB(0, 70, 48));
    for (x = 0; x < ROMI_W; x++) {      /* the wave */
        float u = (float)x * (1.0f / 240.0f), p1 = u * 3.0f + (float)f * 0.05f, p2 = u * 3.0f * 1.06f + (float)f * 0.03f;
        float s1 = 2.0f * (p1 - (float)(int)p1) - 1.0f, s2 = 2.0f * (p2 - (float)(int)p2) - 1.0f;
        float w = fsin(p1) * (1.0f - a) + (s1 + s2) * 0.5f * a;
        int yy;
        w = clip1(w * dirt) * amp;
        yy = 120 - (int)(w * 70.0f);
        if (x) {
            int lo = yy < py ? yy : py, hi = yy < py ? py : yy;
            rect(x, lo, 2, hi - lo + 2, wc);
        }
        py = yy;
    }
    if (f >= 16 && cv) {                /* glitches: rows slip sideways, lines flash */
        int n = f < 44 ? (f - 16) / 3 + 1 : f < 58 ? 6 : 1;
        for (k = 0; k < n; k++) {
            uint32_t h = uf_hash((uint32_t)(f * 13 + k));
            int gy = (int)(h % 240u), gh = 2 + (int)(h >> 8 & 7u), dx = (int)(h >> 12 & 31u) - 16, r;
            for (r = gy; r < gy + gh; r++) {
                uint16_t *row, tmp[ROMI_W];
                int i;
                if (r < cv_y0 || r >= cv_y0 + ROMI_STRIP_H)
                    continue;
                row = cv + (r - cv_y0) * ROMI_W;
                for (i = 0; i < ROMI_W; i++)
                    tmp[i] = row[(i - dx + ROMI_W) % ROMI_W];
                for (i = 0; i < ROMI_W; i++)
                    row[i] = tmp[i];
            }
            if (h >> 20 & 1u)
                rect((int)(h >> 21 & 127u), gy, 40 + (int)(h >> 24 & 63u), 1, (h >> 30 & 1u) ? NEU_MAG : NEU_CYA);
        }
    }
    if (name) {
        if (e < 2)                      /* the drop: a flash */
            rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, e ? RGB(0, 60, 44) : RGB(200, 255, 236));
        rect(0, 120 - 10 - 8, ROMI_W, 21 + 16, 0x0000u);
        draw_neu_name(3, 120 - 10, e);
        if (e >= 22)
            text(120 - text_w("DRUM & BASS 174", 1) / 2, 160, "DRUM & BASS 174", RGB(0, 140, 100), 1);
    }
}

static void draw_psy(int f)
{
    static const uint8_t RINGC[4][3] = {{222, 207, 174}, {214, 198, 160}, {206, 190, 150}, {198, 182, 142}};
    int k, i, beat = f % 18 < 4, pulse = beat ? 4 : 0, cx = 120, cy = 100;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, PSY_SAND);
    for (k = 0; k < 4; k++) {           /* rings, breathing outward */
        int r = 52 + k * 20 + pulse + (f < 20 ? (20 - f) * (k + 1) : 0);
        for (i = 0; i < 72; i++) {
            float a = (float)i * (1.0f / 72.0f);
            int px_ = cx + (int)(fsin(a + 0.25f) * (float)r + 1000.5f) - 1000, py_ = cy + (int)(fsin(a) * (float)r + 1000.5f) - 1000;
            if (py_ >= cv_y0 && py_ < cv_y0 + ROMI_STRIP_H)
                rect(px_ - 1, py_ - 1, 3, 3, RGB(RINGC[k][0], RINGC[k][1], RINGC[k][2]));
        }
    }
    psy_disc(cx, cy, 58 + pulse, RGB(226, 196, 138));   /* the sun, two shades */
    psy_disc(cx, cy, 46 + pulse, RGB(218, 176, 104));
    {                                   /* the strokes, one after the other: ochre at the edge, brown in the middle */
        static const uint16_t COL[7] = {RGB(74, 52, 38), RGB(74, 52, 38), RGB(107, 62, 40), RGB(107, 62, 40),
                                        RGB(107, 107, 58), RGB(107, 107, 58), RGB(181, 89, 60)};
        for (k = 0; k < 7; k++) {
            float u = (float)(f - 5 - k * 6) * (1.0f / 10.0f);
            u = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;
            psy_stroke(k, u, cx - 4, cy, 1.72f, 5, COL[k]);
        }
        {                               /* the dot, last: it drops in */
            int e = f - 50;
            if (e >= 0) {
                int dy = e < 6 ? (6 - e) * 5 : 0;
                psy_disc(cx + (int)((77.0f - 58.0f) * 1.72f) - 4, cy + (int)((2.0f - 50.0f) * 1.72f) - dy, 6, PSY_TERRA);
            }
        }
    }
    if (f >= 56) {                      /* the name, its echoes following one by one */
        int e = f - 56, n = e / 4 > 3 ? 3 : e / 4;
        draw_psy_name(4, 188, n);
        if (e >= 14)
            text(120 - text_w("SHANTI", 1) / 2, 222, "SHANTI", PSY_OLIVE, 1);
    }
}

static void draw_flyin(int f)
{
    static const char NAME[] = "ro:MINImal";
    float u = f >= 24 ? 1.0f : (float)f * (1.0f / 24.0f), d = 1.0f - u;
    float px = 3.4f + 40.0f * d * d * d, hw = (float)(6 * 10 - 1) * 0.5f, lv = u * 2.5f > 1.0f ? 1.0f : u * 2.5f;
    int k, col, row;
    for (k = 0; NAME[k]; k++) {
        int g = glyph((uint8_t)NAME[k]), v = (int)((k < 3 || k > 6 ? 150.0f : 228.0f) * lv);
        uint16_t c = RGB(v, v, v * 15 / 16);
        float x0 = 120.0f + ((float)(k * 6) - hw) * px, sz = px + 0.99f;
        if (x0 > (float)ROMI_W || x0 + 5.0f * px < 0.0f)
            continue;
        for (col = 0; col < 5; col++)
            for (row = 0; row < 7; row++)
                if (FONT[g][col] >> row & 1)
                    rect((int)(x0 + (float)col * px), (int)(120.0f + ((float)row - 3.5f) * px), (int)sz, (int)sz, c);
    }
}

#define FADE_FRAMES 9
void romi_draw(uint16_t *px, int strip)
{
    int f;
    if (R.fade && !R.saver) {           /* the show's last picture (black, the name) fades into the pages */
        uint32_t al = (uint32_t)((R.now - R.fade_t) / 33u + 1u) * 256u / (FADE_FRAMES + 1u), i;
        draw_main(px, strip);
        cv = px;
        cv_y0 = strip * ROMI_STRIP_H;
        if (al > 256u)
            al = 256u;
        for (i = 0; i < (uint32_t)(ROMI_W * ROMI_STRIP_H); i++)   /* the pages come up out of black */
            px[i] = mix565(PSY ? C_BG : 0u, px[i], al);
        cv_alpha = 256u - al;           /* and the name goes */
        if (R.fade == 1u)
            draw_suomi_name();
        else if (R.fade == 2u)
            draw_flyin(FLY_FRAMES);
        else if (R.fade == 4u) {
            rect(0, 120 - 14 - 8, ROMI_W, 28 + 16, C_BG);
            draw_tek_name(4, 120 - 14);
        } else if (R.fade == 5u) {
            rect(0, 120 - 14 - 8, ROMI_W, 28 + 16, C_BG);
            draw_sch_name(4, 120 - 14);
        } else if (R.fade == 6u) {
            rect(0, 120 - 14 - 8, ROMI_W, 28 + 16, C_BG);
            draw_psy_name(4, 120 - 14, 3);
        } else if (R.fade == 7u) {
            rect(0, 120 - 14 - 8, ROMI_W, 28 + 16, C_BG);
            draw_neu_name(3, 120 - 10, 99);
        } else if (R.fade == 8u) {
            rect(0, 120 - 14 - 8, ROMI_W, 28 + 16, C_BG);
            draw_frei_name(5, 120 - 17);
        } else if (R.fade >= 9u && R.fade <= 11u) {
            rect(0, 120 - 14 - 8, ROMI_W, 28 + 16, C_BG);
            draw_new_name((int)R.fade - 2, 4, 120 - 14, 0);
        }
        cv_alpha = 256u;
        return;
    }
    if (!R.ufo || R.saver) {
        draw_main(px, strip);
        return;
    }
    f = (int)R.ufo_f;
    if (f < CRT_FRAMES) {
        draw_crt(px, strip, f);
        return;
    }
    cv = px;
    cv_y0 = strip * ROMI_STRIP_H;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, C_BG);
    if (R.ufo == 1u)
        draw_ufo(f - CRT_FRAMES);   /* (at power-on, ufo_t was set back by the collapse: it starts here) */
    else if (R.ufo == 3u)
        draw_tek(f - CRT_FRAMES);
    else if (R.ufo == 4u)
        draw_sch(f - CRT_FRAMES);
    else if (R.ufo == 5u)
        draw_psy(f - CRT_FRAMES);
    else if (R.ufo == 6u)
        draw_neu(f - CRT_FRAMES);
    else if (R.ufo == 7u)
        draw_frei(f - CRT_FRAMES);
    else if (R.ufo == 8u)
        draw_dubt(f - CRT_FRAMES);
    else if (R.ufo == 9u)
        draw_elec(f - CRT_FRAMES);
    else if (R.ufo == 10u)
        draw_twos(f - CRT_FRAMES);
    else
        draw_flyin(f - CRT_FRAMES);
}

/* HOME held: the ten genres, each in its colour, the cursor on one; the one playing marked */
static void draw_pick(void)
{
    int k;
    text(4, 28, "GENRE", C_FG, 2);
    text(236 - text_w("HOME: GO", 1), 32, "HOME: GO", C_MID, 1);
    for (k = 0; k < NGENRE; k++) {
        int y = 48 + k * 19, on = k == (int)R.pick_cur;
        char nb[3];
        nb[0] = (char)(k == 9 ? '1' : '1' + k);
        nb[1] = (char)(k == 9 ? '0' : 0);
        nb[2] = 0;
        rect(4, y - 2, 232, 18, on ? C_LINE : C_BG);
        rect(8, y, 16, 14, FR_GC[k]);
        text(k == 9 ? 9 : 12, y + 4, nb, 0x0000u, 1);
        text(30, y + 4, FR_GN[k], on ? C_FG : C_MID, 1);
        text(104, y + 4, FR_GD[k], on ? FR_GC[k] : C_DIM, 1);
        if (k == (int)R.prj.style)
            text(228, y + 4, "<", C_ACC, 1);
    }
}

/* SAVE held: the project slots, a white key each: its genre in its colour, its tempo; the one loaded marked */
static void draw_slots(void)
{
    int k;
    text(4, 30, "PROJECTS", C_FG, 2);
    text(236 - text_w("SAVE + KEY", 1), 34, "SAVE + KEY", C_MID, 1);
    for (k = 0; k < ROMI_SLOTS; k++) {
        int y = 54 + k * 22, used = R.slot_used >> k & 1u, cur = k == R.slot_cur, st = R.slot_style[k] % NGENRE;
        uint16_t c = FR_GC[st];
        char nb[4];
        nb[0] = (char)('1' + k);
        nb[1] = 0;
        rect(4, y - 2, 232, 20, cur ? C_LINE : C_BG);
        rect(8, y, 16, 16, used ? c : C_LINE);
        text(12, y + 4, nb, used ? 0x0000u : C_MID, 1);
        if (used) {
            char bp[4];
            uint32_t v = R.slot_bpm[k];
            text(32, y + 4, FR_GN[st], cur ? C_FG : C_MID, 1);
            bp[0] = (char)('0' + v / 100u % 10u);
            bp[1] = (char)('0' + v / 10u % 10u);
            bp[2] = (char)('0' + v % 10u);
            bp[3] = 0;
            text(196, y + 4, bp[0] == '0' ? bp + 1 : bp, cur ? C_FG : C_MID, 1);
        } else {
            text(32, y + 4, "EMPTY: SAVE HERE", C_DIM, 1);
        }
        if (cur)
            text(222, y + 4, "<", C_ACC, 1);
    }
}

/* the mixer (ENV held): six channels, each a fader (its level), a meter (its voice now), its knob; muted ones grey,
 * the group's marked G */
static void draw_mixer(void)
{
    static const char *const KN[ROMI_TRACKS] = {"K1", "K2", "K3", "K4", "ALG", "SEL"};
    char t[16];
    int i;
    for (i = 0; i < ROMI_TRACKS; i++) {
        const romi_track_t *tr = &PAT->tr[i];
        int x = i * 40, quiet = tr->mute || (R.solo >= 0 && R.solo != i), lv = tr->level * 120 / 127, e;
        uint16_t c = quiet ? C_DIM : C_FG;
        float en = voice_env(i);
        const char *nm = track_name(i);
        if (i)
            rect(x, 27, 1, 180, C_LINE);
        text(x + 20 - text_w(nm, 1) / 2, 29, nm, R.mx_mom >> i & 1u ? C_ACC : quiet ? C_DIM : C_FG, 1);
        if (tr->mute)
            rect(x + 19 - text_w(nm, 1) / 2, 32, text_w(nm, 1) + 2, 1, C_DIM);
        if (R.mx_grp >> i & 1u) {
            rect(x + 15, 40, 11, 11, C_ACC);
            text(x + 18, 42, "G", C_BG, 1);
        }
        rect(x + 13, 56, 4, 120, C_LINE);                   /* the fader */
        rect(x + 13, 176 - lv, 4, lv, c);
        rect(x + 8, 174 - lv, 14, 4, quiet ? C_MID : C_ACC);
        e = (int)(en * 120.0f);                             /* the meter */
        e = e > 120 ? 120 : e;
        rect(x + 25, 56, 3, 120, C_LINE);
        if (e > 0)
            rect(x + 25, 176 - e, 3, e, quiet ? C_DIM : C_ACC);
        t[0] = 0;
        cat_int(t, tr->level * 100 / 127);
        text(x + 20 - text_w(t, 1) / 2, 182, t, c, 1);
        text(x + 20 - text_w(KN[i], 1) / 2, 195, KN[i], C_DIM, 1);
    }
    rect(0, FOOT_Y - 4, ROMI_W, 1, C_LINE);
    if (R.msg_until) {
        i = text(4, FOOT_Y + 2, R.msg[0], C_ACC, 2);
        text(i + 6, FOOT_Y + 2, R.msg[1], C_FG, 2);
    } else {
        text(4, FOOT_Y, "MIXER", C_ACC, 1);
        text(40, FOOT_Y, "BLACK 1-6 IN/OUT  HELD: MOMENT", C_MID, 1);
        text(4, FOOT_Y + 13, "WHITE 1-6 GROUP  BLACK 7 / SEL+KNOB: IT", C_DIM, 1);
    }
}

static void draw_main(uint16_t *px, int strip)
{
    char t[32];
    int i, lane, hs = held_step();
    param_t pp[4];
    cv = px;
    cv_y0 = strip * ROMI_STRIP_H;
    rect(0, cv_y0, ROMI_W, ROMI_STRIP_H, C_BG);
    if (R.saver) {
        draw_saver();
        return;
    }

    /* header: the name, the pattern, the tempo, the transport */
    if (DUBT || ELEC || TWOS) {         /* dubt3ch, el3ctro, 2st3p: the 3 in the accent */
        const char *a = DUBT ? "DUBT" : ELEC ? "EL" : "2ST", *b = DUBT ? "CH" : ELEC ? "CTRO" : "P";
        i = text(4, 5, a, C_FG, 2);
        i = text(i, 5, "3", C_ACC, 2);
        text(i, 5, b, C_FG, 2);
    } else if (FREI) {                  /* fr3i, the 3 in violet; then the genres of tracks 1..4, each its colour */
        int g;
        i = text(4, 5, "FR", C_FG, 2);
        i = text(i, 5, "3", C_ACC, 2);
        i = text(i, 5, "I", C_FG, 2);
        for (g = 0; g < 4; g++)
            rect(i + 8 + g * 12, 7, 9, 10, FR_GC[R.prj.vg[g] % NGENRE]);
    } else if (NEU) {                          /* neur0funk, the 0 in its toxic green */
        i = text(4, 5, "NEUR", C_FG, 2);
        i = text(i, 5, "0", C_ACC, 2);
        text(i, 5, "FUNK", C_FG, 2);
    } else if (PSY) {                   /* p5ydub, the 5 in terracotta */
        i = text(4, 5, "P", C_FG, 2);
        i = text(i, 5, "5", C_ACC, 2);
        text(i, 5, "YDUB", C_FG, 2);
    } else if (SCH) {                   /* schr4nz, the 4 in its yellow */
        i = text(4, 5, "SCHR", C_FG, 2);
        i = text(i, 5, "4", C_ACC, 2);
        text(i, 5, "NZ", C_FG, 2);
    } else if (TEK) {                   /* FRE3tek, the 3 in its dark red */
        i = text(4, 5, "FRE", C_FG, 2);
        i = text(i, 5, "3", C_ACC, 2);
        text(i, 5, "TEK", C_FG, 2);
    } else if (STYLE) {                 /* suom1saundi, as it writes itself */
        i = text(3, 5, "SUOM", C_FG, 2);
        i = text(i, 5, "1", C_ACC, 2);
        text(i, 5, "SAUNDI", C_FG, 2);
    } else {
        i = text(4, 5, "ro:", C_MID, 2);
        i = text(i, 5, "MINI", C_FG, 2);
        text(i, 5, "mal", C_MID, 2);
    }
    t[0] = (char)('A' + R.prj.cur_pat);
    t[1] = 0;
    text(140, 5, t, R.pending_pat != 0xFFu ? C_DIM : C_FG, 2);
    if (R.pending_pat != 0xFFu) {
        t[0] = (char)('A' + R.pending_pat);
        text(153, 5, ">", C_DIM, 1);
        text(160, 5, t, C_ACC, 1);
    }
    if (R.fill)
        text(153, 14, "FILL", C_ACC, 1);
    t[0] = 0;
    cat_int(t, R.prj.bpm);
    text(176, 5, t, C_FG, 2);
    if (R.playing) {
        for (i = 0; i < 7; i++)         /* a triangle */
            rect(220 + i, 5 + i, 1, 14 - 2 * i, C_ACC);
    } else {
        rect(220, 7, 10, 10, C_DIM);
    }
    rect(0, 23, ROMI_W, 1, C_LINE);
    if (R.mixer) {
        draw_mixer();
        return;
    }
    if (R.slot_show) {
        draw_slots();
        return;
    }
    if (R.pick) {
        draw_pick();
        return;
    }

    /* the grid: a lane a track, each as long as its own loop */
    for (lane = 0; lane < ROMI_TRACKS; lane++) {
        const romi_track_t *tr = &PAT->tr[lane];
        int y = GRID_Y + lane * LANE_H, cur = lane == R.track;
        int quiet = tr->mute || (R.solo >= 0 && R.solo != lane);
        if (cur)
            rect(0, y, 42, 17, R.solo == lane ? C_ACC : C_FG);
        text(3, y + 5, track_name(lane), cur ? C_BG : R.solo == lane ? C_ACC : quiet ? C_DIM : C_MID, 1);
        if (tr->mute)
            rect(2, y + 8, text_w(track_name(lane), 1) + 2, 1, cur ? C_BG : C_DIM);
        if ((tr->dep_src && tr->dep_src - 1 != lane) || (tr->follow && tr->follow - 1 != lane))
            rect(37, y + 7, 3, 3, C_ACC);   /* linked to another track (its steps or its notes) */
        for (i = 0; i < ROMI_STEPS; i++) {
            int x = CELL_X + i * CELL_W, on, play;
            const romi_step_t *sp = &tr->step[i];
            uint8_t f = sp->flags;
            const uint16_t SHADE[4] = {C_FG, PSY ? RGB(116, 90, 68) : RGB(176, 173, 163), PSY ? RGB(152, 126, 98) : RGB(124, 122, 114),
                                       PSY ? RGB(184, 163, 132) : RGB(84, 82, 77)};
            uint16_t c;
            if (i >= tr->len) {
                rect(x + 4, y + 8, 2, 2, C_LINE);
                continue;
            }
            on = (f & ROMI_ST_ON) != 0;
            play = R.playing && R.pos[lane] == i;
            {
                uint32_t ch = ROMI_CHANCE(sp);
                c = quiet ? C_DIM : SHADE[ch > 87 ? 0 : ch > 62 ? 1 : ch > 37 ? 2 : 3];
            }
            if (play && on && !quiet)
                c = C_ACC;
            if (on)                     /* microtiming: the cell sits a pixel or two off its place */
                x += sp->shift / 3;
            if (!on)
                rect(x, y + 6, 10, 10, (i & 3) == 0 ? (PSY ? RGB(194, 178, 146) : RGB(60, 58, 54)) : C_LINE);
            else if (f & ROMI_ST_ACC)
                rect(x, y, 10, 16, c);  /* an accent stands taller */
            else
                rect(x, y + 6, 10, 10, c);
            if (on && (sp->lock[0] | sp->lock[1] | sp->lock[2] | sp->lock[3] | sp->lock[4] | sp->lock[5] |
                       sp->lock[6] | sp->lock[7]))
                rect(x + 3, y + 12, 4, 3, play && !quiet ? C_BG : C_ACC);   /* its own sound */
            if (on && sp->cond)             /* a trig condition: a notch in its corner */
                rect(x + 7, (f & ROMI_ST_ACC) ? y : y + 6, 3, 3, C_BG);
            if (on && (tr->slide >> i & 1u))
                rect(x - 3, y + 10, 4, 2, c);   /* a slide: tied to the step before */
            if (on) {                   /* a ratchet splits its step */
                int n = (int)ROMI_ST_RATCH(f), j;
                for (j = 1; j < n; j++)
                    rect(x + 10 * j / n, y + 6, 1, 10, C_BG);
            }
            if (play)
                rect(x, y + 17, 10, 2, C_ACC);
            if (cur && (hs == i || (R.page == ROMI_PG_TIMING && R.cursor == i)))
                rect(x, y + 17, 10, 2, C_FG);
        }
    }
    rect(0, 147, ROMI_W, 1, C_LINE);

    /* the page: what K1 .. K4 turn */
    t[0] = 0;
    cat(t, PAGE_NAME[R.page]);
    if (R.page == ROMI_PG_SOUND || R.page == ROMI_PG_MIX || R.page == ROMI_PG_EUCLID || R.page == ROMI_PG_SC ||
        R.page == ROMI_PG_LINK || R.page == ROMI_PG_TIMING || R.page == ROMI_PG_LFO1 || R.page == ROMI_PG_LFO2 ||
        R.page == ROMI_PG_SOUND2) {
        cat(t, " ");
        cat(t, track_name(R.track));
    }
    text(4, PARAM_Y, t, C_ACC, 1);
    if (hs >= 0 && (R.page == ROMI_PG_SOUND || R.page == ROMI_PG_SOUND2)) {   /* a step held: its own values */
        const romi_step_t *st = &EDT->tr[R.track].step[hs];
        const romi_track_t *ct = &EDT->tr[R.track];
        int base = R.page == ROMI_PG_SOUND2 ? 4 : 0;
        t[0] = 0;
        cat(t, "STEP ");
        cat_int(t, hs + 1);
        cat(t, " LOCKS");
        text(236 - text_w(t, 1), PARAM_Y, t, C_FG, 1);
        for (i = 0; i < 4; i++) {
            int x = 4 + i * 60, lk = st->lock[base + i], pitch = base && i == 0;
            int v = lk ? lk - 1 : base ? ct->q[i] : ct->p[i];
            text(x, PARAM_Y + 14, base ? sound2_name(R.track, i) : sound_name(R.track, i), lk ? C_ACC : C_MID, 1);
            t[0] = 0;
            if (pitch && v > 24)
                cat(t, "+");
            cat_int(t, pitch ? v - 24 : v);
            text(x, PARAM_Y + 26, t, lk ? C_FG : C_DIM, 2);
            rect(x, PARAM_Y + 46, 52, 3, C_LINE);
            rect(x, PARAM_Y + 46, v * 52 / (pitch ? 48 : 127), 3, lk ? C_ACC : C_DIM);
        }
    } else if (hs >= 0) {               /* a step is held: the knobs edit it */
        const romi_step_t *st = &EDT->tr[R.track].step[hs];
        t[0] = 0;
        cat(t, "STEP ");
        cat_int(t, hs + 1);
        cat(t, st->shift < 0 ? "  EARLY " : st->shift > 0 ? "  LATE " : "");
        if (st->shift)
            cat_int(t, st->shift < 0 ? -st->shift : st->shift);
        if (st->cond) {
            cat(t, "  ");
            cond_name(t, st->cond);
        }
        text(236 - text_w(t, 1), PARAM_Y, t, C_FG, 1);
        text(4, PARAM_Y + 14, "NOTE", C_MID, 1);
        t[0] = 0;
        if (st->note > 0)
            cat(t, "+");
        cat_int(t, st->note);
        text(4, PARAM_Y + 26, t, C_FG, 2);
        text(64, PARAM_Y + 14, "CHANCE", C_MID, 1);
        t[0] = 0;
        cat_int(t, (int)ROMI_CHANCE(st));
        cat(t, "%");
        text(64, PARAM_Y + 26, t, C_FG, 2);
        if (slides(R.track)) {
            static const char *const AS[4] = {"OFF", "ACC", "SLIDE", "A+S"};
            text(124, PARAM_Y + 14, "ACC/SLIDE", C_MID, 1);
            text(124, PARAM_Y + 26, AS[((st->flags & ROMI_ST_ACC) ? 1 : 0) | (int)(EDT->tr[R.track].slide >> hs & 1u) << 1], C_FG, 2);
        } else {
            text(124, PARAM_Y + 14, "ACCENT", C_MID, 1);
            text(124, PARAM_Y + 26, st->flags & ROMI_ST_ACC ? "ON" : "OFF", C_FG, 2);
        }
        text(184, PARAM_Y + 14, "RATCHET", C_MID, 1);
        t[0] = 0;
        cat(t, "X");
        cat_int(t, (int)ROMI_ST_RATCH(st->flags));
        text(184, PARAM_Y + 26, t, C_FG, 2);
    } else {
        page_params(pp);
        for (i = 0; i < 4; i++) {
            int x = 4 + i * 60;
            if (!pp[i].name)
                continue;
            text(x, PARAM_Y + 14, pp[i].name, C_MID, 1);
            param_text(&pp[i], t);
            text(x, PARAM_Y + 26, t, C_FG, text_w(t, 2) > 54 ? 1 : 2);
            rect(x, PARAM_Y + 46, 52, 3, C_LINE);
            if (pp[i].fmt == F_SHIFT || pp[i].fmt == F_LDEPTH) {   /* signed: from the middle */
                int v = (int8_t)*pp[i].v, m = pp[i].hi / 2;
                rect(x + 25, PARAM_Y + 44, 2, 7, C_MID);
                if (v < 0)
                    rect(x + 26 + v * 26 / m, PARAM_Y + 46, -v * 26 / m, 3, C_ACC);
                else
                    rect(x + 26, PARAM_Y + 46, v * 26 / m, 3, C_ACC);
            } else if (pp[i].hi > pp[i].lo)
                rect(x, PARAM_Y + 46, (*pp[i].v - pp[i].lo) * 52 / (pp[i].hi - pp[i].lo), 3, C_FG);
        }
    }
    rect(0, FOOT_Y - 4, ROMI_W, 1, C_LINE);

    /* the foot: a message for a moment, else where we are */
    if (R.msg_until) {
        i = text(4, FOOT_Y + 2, R.msg[0], C_ACC, 2);
        text(i + 6, FOOT_Y + 2, R.msg[1], C_FG, 2);
    } else {
        t[0] = 0;
        cat(t, track_name(R.track));
        cat(t, " LEN ");
        cat_int(t, PAT->tr[R.track].len);
        text(4, FOOT_Y, t, C_FG, 1);
        text(236 - text_w(R.keys_mode ? "KEYS" : "STEPS", 1), FOOT_Y, R.keys_mode ? "KEYS" : "STEPS",
             R.keys_mode ? C_ACC : C_MID, 1);
        if (R.unsaved)
            text(150, FOOT_Y, "UNSAVED", C_DIM, 1);
        t[0] = 0;
        if (R.prj.mode && R.prj.cur_pat)
            cat(t, "HARD: EDITS GO TO THIS PATTERN");
        else if (R.prj.cur_pat == 1)
            cat(t, "B: A VARIED  NEW: ANOTHER");
        else if (R.prj.cur_pat == 2)
            cat(t, "C: A WITH ROLLS  NEW: ANOTHER");
        else if (R.prj.cur_pat == 3) {
            cat(t, "D: A IN ");
            cat(t, NOTE_NAME[(R.prj.root + key_step() + 120) % 12]);
            cat(t, "  NEW: ANOTHER");
        }
        text(4, FOOT_Y + 13, R.keys_mode ? "KEYS PLAY THE TRACK  REC: STEPS" :
             R.page == ROMI_PG_TIMING ? "SELECT: NEXT HIT  KEY: PICK STEP" :
             t[0] ? t : "SEL MUTE/SOLO  ARP MUTATE/FILL  LFO 1/2/MOD", R.prj.cur_pat && !R.keys_mode ? C_MID : C_DIM, 1);
    }
}

/* ----------------------------------------------------------------- input --- */
#define STRIP_ALL 0x1Fu
#define STRIP_GRID 0x07u                /* rows 0 .. 143: header and grid */
#define STRIP_PAGE 0x18u                /* rows 144 .. 239 */

void romi_message(const char *a, const char *b)
{
    int i;
    for (i = 0; i < 19 && a && a[i]; i++)
        R.msg[0][i] = a[i];
    R.msg[0][i] = 0;
    for (i = 0; i < 19 && b && b[i]; i++)
        R.msg[1][i] = b[i];
    R.msg[1][i] = 0;
    R.msg_until = R.now + 1100u;
    if (!R.msg_until)
        R.msg_until = 1;
    R.dirty |= STRIP_PAGE;
}

static void changed(void)
{
    R.unsaved = 1;
    R.base_changed = 1;                 /* (B..D follow A at the end of this frame) */
    R.dirty |= STRIP_ALL;
}
static void keep_undo(void)
{
    R.eng_keep_ok = 0;                  /* (an engine's change in HARD: undone with the next undo only) */
    R.undo = *EDT;
    R.undo_pat = R.prj.mode ? R.prj.cur_pat : 0;
    R.undo_ok = 1;
}
static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* STYLE turned (GLOBAL 2): the project in the other style, a new groove in it. LAZY: A, and B..D from it; HARD: the
 * pattern playing, and the other three copies of it (the patterns kept aside belonged to the other style) */
static void set_style(void)
{
    int k;
    romi_pattern_t *e = EDT;
    if (R.page == ROMI_PG_FREI)
        R.page = ROMI_PG_HOME;          /* (fr3i's own page: gone with it) */
    prj_style_defaults();
    pattern_defaults(e);
    gen_all();
    if (R.prj.mode) {
        for (k = 0; k < ROMI_PATTERNS; k++)
            R.prj.pat[k] = *e;
    } else {
        new_seeds();
        derive_all();
    }
    R.aside_ok = 0;
    R.undo_ok = 0;
    R.unsaved = 1;
    R.dirty |= STRIP_ALL;
}

/* CLEAR held 2 s: fr3i, an empty project beyond the genres. Each of tracks 1..4 keeps the genre it had (from fr3i:
 * as it was), its sound as that genre starts it, no steps; tracks 5 and 6 keep their engine and sound, no steps. Tempo,
 * key, the effects stay. HARD: four patterns of their own, all empty (LAZY would make B..D roll out of nothing) */
static void frei_start(void)
{
    static romi_track_t keep[2];        /* (static: not on a small stack) */
    romi_pattern_t *e;
    int t, k, i;
    if (!FREI)
        for (t = 0; t < 4; t++)
            R.prj.vg[t] = R.prj.style;  /* (before the style: the audio reads both at any moment) */
    R.prj.mode = 1;
    R.prj.chain = 0;
    R.prj.order = 0;
    R.prj.cur_pat = 0;
    R.pending_pat = 0xFFu;
    e = EDT;
    keep[0] = e->tr[ROMI_STAB];
    keep[1] = e->tr[ROMI_CLICK];
    R.prj.style = 6;
    pattern_defaults(e);
    for (k = 0; k < 2; k++) {
        romi_track_t *tr = &e->tr[ROMI_STAB + k];
        *tr = keep[k];
        for (i = 0; i < ROMI_STEPS; i++) {
            tr->step[i].flags = 0;
            tr->step[i].note = 0;
            step_plain(&tr->step[i]);
        }
        tr->slide = 0;
        tr->len = 16;
    }
    for (t = 0; t < ROMI_TRACKS; t++)
        e->tr[t].mute = 0;
    for (k = 0; k < ROMI_PATTERNS; k++)
        if (&R.prj.pat[k] != e)
            R.prj.pat[k] = *e;
    R.track = 0;
    R.aside_ok = 0;
    R.undo_ok = 0;
    R.unsaved = 1;
    romi_message("FR3I", "EMPTY");
    R.dirty |= STRIP_ALL;
}

/* the FR3I page: track t's genre turned. Its sound as that genre starts it, in all four patterns; its steps, length,
 * links and timing stay */
static void frei_genre(int t)
{
    static romi_pattern_t d;            /* (static: not on a small stack) */
    int k, i;
    pattern_defaults(&d);               /* (the genres as they are now: t's new one) */
    for (k = 0; k < ROMI_PATTERNS; k++) {
        romi_track_t *tr = &R.prj.pat[k].tr[t], *s = &d.tr[t];
        for (i = 0; i < 4; i++) {
            tr->p[i] = s->p[i];
            tr->q[i] = s->q[i];
        }
        tr->level = s->level;
        tr->pan = s->pan;
        tr->dly = s->dly;
        tr->rev = s->rev;
        tr->sc = s->sc;
        tr->glide = s->glide;
        tr->follow = s->follow;
        for (i = 0; i < ROMI_LFOS; i++)
            tr->lfo[i] = s->lfo[i];
        tr->slfo = s->slfo;
        tr->sl_mode = s->sl_mode;
        tr->sl_rate = s->sl_rate;
        tr->sl_rand = s->sl_rand;
        tr->sl_mix = s->sl_mix;
        tr->fcut = s->fcut;
        tr->fres = s->fres;
        tr->fmode = s->fmode;
        tr->fenv = s->fenv;
    }
    R.undo_ok = 0;
    romi_message(FR_GN[R.prj.vg[t] % NGENRE], track_name(t));
    changed();
}

/* LFO held: the track's sound back to where it starts - SOUND, SOUND 2, the mix and sidechain, glide, both LFOs,
 * MOD (restart, ENV), SLICE and its LFO. Its steps, length, engine, links and timing stay; undo takes it back. */
static void reset_track(int t)
{
    static romi_pattern_t d;            /* (static: not on a small stack) */
    romi_track_t *tr = &EDT->tr[t], *s = &d.tr[t];
    int i;
    pattern_defaults(&d);
    if (t >= ROMI_STAB)
        engine_sound(s, tr->engine);    /* its engine's start */
    keep_undo();
    for (i = 0; i < 4; i++) {
        tr->p[i] = s->p[i];
        tr->q[i] = s->q[i];
    }
    tr->level = s->level;
    tr->pan = s->pan;
    tr->dly = s->dly;
    tr->rev = s->rev;
    tr->sc = s->sc;
    tr->glide = s->glide;
    for (i = 0; i < ROMI_LFOS; i++)
        tr->lfo[i] = s->lfo[i];
    tr->slfo = s->slfo;
    tr->lfo_rst = s->lfo_rst;
    tr->env_src = s->env_src;
    tr->env_depth = s->env_depth;
    tr->env_tgt = s->env_tgt;
    tr->sl_mode = s->sl_mode;
    tr->sl_rate = s->sl_rate;
    tr->sl_rand = s->sl_rand;
    tr->sl_mix = s->sl_mix;
    romi_message("RESET", track_name(t));
    changed();
}

/* FX held: the effects back to where the style starts - delay and reverb, the sidechain's source and release - and
 * the track's: its sidechain amount, SLICE and SLICE's LFO. Undo takes the track's part back. */
static void reset_fx(int t)
{
    static romi_pattern_t d;
    uint8_t keep[6] = {R.prj.bpm, R.prj.swing, R.prj.drift, R.prj.duck, R.prj.root, R.prj.scale};
    romi_track_t *tr = &EDT->tr[t], *s = &d.tr[t];
    pattern_defaults(&d);
    keep_undo();
    prj_style_defaults();               /* the style's effects; tempo, key and the like as they were */
    R.prj.bpm = keep[0]; R.prj.swing = keep[1]; R.prj.drift = keep[2]; R.prj.duck = keep[3];
    R.prj.root = keep[4]; R.prj.scale = keep[5];
    tr->sc = s->sc;
    tr->sl_mode = s->sl_mode;
    tr->sl_rate = s->sl_rate;
    tr->sl_rand = s->sl_rand;
    tr->sl_mix = s->sl_mix;
    tr->slfo = s->slfo;
    romi_message("RESET", "FX");
    R.unsaved = 1;
    changed();
}

/* An engine turned (GROOVE 2, HOME twice): track 5 or 6 plays another engine, muted until SEL brings it in, in all
 * four patterns (LAZY: B..D follow A; HARD: the track is copied into the other three). Its sound
 * comes from the engine's defaults, its pattern from the engine's rules (undo brings the old one back). A sub that followed a stab that is now a
 * click follows nothing. */
static void set_engine(int t, uint8_t was)
{
    romi_track_t *tr = &EDT->tr[t];
    uint8_t en = tr->engine;
    tr->engine = was;
    keep_undo();
    engine_sound(tr, en);
    gen_track(t);
    if (en == ROMI_ENG_NOISE) {         /* loaded, NOISE is a clap on 2 and 4 with its sound; risers and hiss by NEW */
        clap_steps(tr, 0);
        engine_sound(tr, en);
        tr->eu_hits = 2;
    }
    tr->mute = 1;                       /* it comes in muted: brought in live when wanted (SEL) */
    if (R.prj.mode && !R.prj.work) {    /* HARD, LIVE: the track changes in all four patterns, as in this one
                                         * (PROD: only here, a track can play another engine in each pattern) */
        int k;
        for (k = 0; k < ROMI_PATTERNS; k++)
            if (&R.prj.pat[k] != EDT) {
                R.eng_keep[k] = R.prj.pat[k].tr[t];
                R.prj.pat[k].tr[t] = *tr;
            }
        R.eng_keep_t = (uint8_t)t;
        R.eng_keep_ok = 1;
    }
    if (en == ROMI_ENG_CLICK && EDT->tr[ROMI_SUB].follow == t + 1)
        EDT->tr[ROMI_SUB].follow = 0;
    romi_message(t == ROMI_STAB ? "TRACK 5 MUTED" : "TRACK 6 MUTED", track_name(t));
}

/* LAZY <-> HARD. Into HARD: B..D are the HARD patterns kept aside (if there are), else copies of A ("all the same,
 * vary them yourself"). Into LAZY: B..D go aside (nothing is lost) and are made from A again. */
/* C paused the kick on 13..16: one time in three the kick becomes another, in every pattern alike, until it is
 * edited by hand or C's pause throws again. Another tuning (the root or its fifth), decay, pitch sweep, click and
 * drive moved a little. In LAZY it is A's kick (B..D follow); in HARD all four patterns get it. */
static int8_t knudge(int v, int by, int lo, int hi) { return (int8_t)clampi(v + (int)urand((uint32_t)(2 * by + 1)) - by, lo, hi); }
static void kick_change(void)
{
    const romi_track_t *src = R.prj.mode ? &PAT->tr[ROMI_KICK] : &BASE->tr[ROMI_KICK];
    romi_track_t nk = *src;
    int on = -99, k, i, n;
    for (i = 0; i < 16 && on == -99; i++)
        if (src->step[i].flags & ROMI_ST_ON)
            on = src->step[i].note;
    n = kick_in_key(src, on == kick_in_key(src, 0) ? 7 : 0);
    nk.p[1] = (uint8_t)knudge(nk.p[1], 18, 20, 110);
    nk.p[2] = (uint8_t)knudge(nk.p[2], 18, 10, 120);
    nk.p[3] = (uint8_t)knudge(nk.p[3], 12, 0, 90);
    nk.q[1] = (uint8_t)knudge(nk.q[1], 16, 0, 100);
    for (k = R.prj.mode ? 0 : ROMI_PATTERNS - 1; k < ROMI_PATTERNS; k++) {
        romi_track_t *tr = &R.prj.pat[R.prj.mode ? k : 0].tr[ROMI_KICK];
        tr->p[1] = nk.p[1]; tr->p[2] = nk.p[2]; tr->p[3] = nk.p[3]; tr->q[1] = nk.q[1];
        for (i = 0; i < ROMI_STEPS; i++)
            tr->step[i].note = (int8_t)n;
    }
    R.base_changed = 1;
    R.unsaved = 1;
    romi_message("KICK", "CHANGED");
}

static void set_mode(uint8_t pro)
{
    int k;
    R.prj.mode = pro ? 1u : 0u;
    for (k = 1; k < ROMI_PATTERNS; k++) {
        if (pro) {
            R.prj.pat[k] = R.aside_ok >> (k - 1) & 1u ? R.aside[k - 1] : *BASE;
        } else {
            R.aside[k - 1] = R.prj.pat[k];
            R.aside_ok |= (uint8_t)(1u << (k - 1));
        }
    }
    if (!pro)
        derive_all();
    R.undo_ok = 0;
    romi_message("MODE", pro ? "HARD" : "LAZY");
    R.unsaved = 1;
    R.dirty |= STRIP_ALL;
}

/* the show's clock: a new frame every 33 ms, but at most two frames on per frame drawn; on a screen that keeps up it is
 * real time, on a slow one the show takes longer and keeps every picture */
static void show_tick(uint32_t now_ms)
{
    uint32_t d = (now_ms - R.ufo_ms) / 33u;
    R.dirty |= STRIP_ALL;               /* (the picture still owed, if the screen has not taken it yet) */
    if (!d || R.shown == R.shown_at)    /* the last picture not drawn yet: wait for it. The FM-1 reads the panel many
                                         * times between two frames (app_input_only): stepping on there ran the show
                                         * in real time past a slow screen, and most of its pictures were never shown */
        return;
    R.ufo_f += d > 2u ? 2u : d;
    R.ufo_ms = now_ms;
    R.shown_at = R.shown;
}

/* into genre `to` with its show (0..5 a genre, 6 fr3i: an empty project); at the show's end the style changes */
static void show_to(int to, uint32_t now_ms)
{
    static const uint8_t UFO_OF[NGENRE] = {2, 1, 3, 4, 5, 6, 7, 8, 9, 10};   /* each genre's show: the fly-in, the
                                                                * UFO, the speakers, the gas mask, the Om, the
                                                                * oscilloscope, the lanes, the echo rings, the grid,
                                                                * the pirate radio */
    R.show_to = (uint8_t)to;
    R.ufo = UFO_OF[to % NGENRE];
    R.ufo_t = R.ufo_ms = now_ms;
    R.ufo_f = 0;
    R.jg_want = JG_OF(R.ufo);
    R.mus_on = 0;                       /* the music goes with the picture */
    R.dirty |= STRIP_ALL;
}

/* SCENES (SEL + black key 7 or 8: store A or B; SEL + PRESET: morph from A to B): the sound and the mix of every
 * track in every pattern, and the master's filter, echo, room and air. The morph writes the live values (UNDO-less,
 * saved with SAVE as they are); the scenes themselves live until power-off */
static uint8_t *sc_val(romi_track_t *tr, int i)
{
    return i < 4 ? &tr->p[i] : i < 7 ? &tr->q[i - 3] : i == 7 ? &tr->level : i == 8 ? &tr->dly : i == 9 ? &tr->rev
         : i == 10 ? &tr->fcut : i == 11 ? &tr->fres : &tr->pan;
}
static uint8_t *sc_mval(int i)
{
    return i == 0 ? &R.prj.filter : i == 1 ? &R.prj.dly_fb : i == 2 ? &R.prj.rev_size : &R.prj.air;
}
static void scene_store(int w)
{
    int a, t, i;
    for (a = 0; a < ROMI_PATTERNS; a++)
        for (t = 0; t < ROMI_TRACKS; t++)
            for (i = 0; i < SC_N; i++)
                R.scene[w][a][t][i] = *sc_val(&R.prj.pat[a].tr[t], i);
    for (i = 0; i < 4; i++)
        R.scene_m[w][i] = *sc_mval(i);
    R.sc_ok |= (uint8_t)(1u << w);
    R.sc_mx = (uint8_t)(w ? 127 : 0);
    romi_message("SCENE", w ? "B STORED" : "A STORED");
}
static void scene_morph(void)
{
    int a, t, i, m = R.sc_mx;
    for (a = 0; a < ROMI_PATTERNS; a++)
        for (t = 0; t < ROMI_TRACKS; t++)
            for (i = 0; i < SC_N; i++) {
                int x = R.scene[0][a][t][i], y = R.scene[1][a][t][i];
                *sc_val(&R.prj.pat[a].tr[t], i) = (uint8_t)(x + ((y - x) * m + (y > x ? 63 : -63)) / 127);
            }
    for (i = 0; i < 4; i++) {
        int x = R.scene_m[0][i], y = R.scene_m[1][i];
        *sc_mval(i) = (uint8_t)(x + ((y - x) * m + (y > x ? 63 : -63)) / 127);
    }
    for (t = 0; t < ROMI_TRACKS; t++)
        bus_update(t);
}

void romi_input(uint32_t buttons, uint32_t keys, const int32_t enc[ROMI_NE], uint32_t now_ms)
{
    static const uint8_t WK[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
    static const uint8_t BK[11] = {1, 3, 5, 8, 10, 13, 15, 17, 20, 22, 25};
    uint32_t pressed = buttons & ~R.btn, kdown = keys & ~R.keys, kup = R.keys & ~keys, lfo_tap = 0, fx_tap = 0, glo_tap = 0, home_tap = 0,
             env_tap = 0;
    romi_track_t *tr = 0;
    int i, hs, e_sel = (int)enc[ROMI_E_SELECT], e_pre = (int)enc[ROMI_E_PRESET];
    if (pressed & 1u << ROMI_B_LFO)     /* LFO: a tap turns the pages, a hold (600 ms) resets the track's sound */
        R.lfo_t = now_ms ? now_ms : 1u;
    if (R.lfo_t && (buttons & 1u << ROMI_B_LFO) && now_ms - R.lfo_t >= 600u) {
        R.lfo_t = 0;
        R.lfo_held = 1;
        reset_track(R.track);
    }
    if (!(buttons & 1u << ROMI_B_LFO) && (R.btn & 1u << ROMI_B_LFO)) {
        lfo_tap = !R.lfo_held;
        R.lfo_t = 0;
        R.lfo_held = 0;
    }
    if (pressed & 1u << ROMI_B_ENV)     /* ENV: a tap the page MIX, a hold (600 ms) opens or closes the mixer */
        R.env_t = now_ms ? now_ms : 1u;
    if (R.env_t && (buttons & 1u << ROMI_B_ENV) && now_ms - R.env_t >= 600u && !R.ufo) {
        R.env_t = 0;
        R.env_held = 1;
        R.mixer ^= 1u;
        R.mx_mom = 0;
        R.dirty |= STRIP_ALL;
    }
    if (!(buttons & 1u << ROMI_B_ENV) && (R.btn & 1u << ROMI_B_ENV)) {
        env_tap = !R.env_held;
        R.env_t = 0;
        R.env_held = 0;
    }
    if (pressed & 1u << ROMI_B_FX)      /* FX the same: a tap turns its pages, a hold resets the effects */
        R.fx_t = now_ms ? now_ms : 1u;
    if (R.fx_t && (buttons & 1u << ROMI_B_FX) && now_ms - R.fx_t >= 600u) {
        R.fx_t = 0;
        R.fx_held = 1;
        reset_fx(R.track);
    }
    if (!(buttons & 1u << ROMI_B_FX) && (R.btn & 1u << ROMI_B_FX)) {
        fx_tap = !R.fx_held;
        R.fx_t = 0;
        R.fx_held = 0;
    }
    if (pressed & 1u << ROMI_B_SAVE)
        R.save_dn = now_ms ? now_ms : 1u;
    if (!(buttons & 1u << ROMI_B_SAVE)) {
        R.save_dn = 0;
        if (R.slot_show) {
            R.slot_show = 0;
            R.dirty |= STRIP_ALL;
        }
    } else if (R.save_dn && !R.ufo && !R.mixer) {   /* SAVE held: the white keys 1..8 are
                                         * the project slots. A used one: the project (just saved by the press) for
                                         * that one; an empty one: this project saved into it too, and on in it */
        uint32_t k;
        for (k = 0; k < ROMI_SLOTS; k++)
            if (kdown >> WK[k] & 1u) {
                kdown &= ~(1u << WK[k]);
                if ((int)k != R.slot_cur)
                    R.slot_req = (int16_t)(k | (R.slot_used >> k & 1u ? 0u : 0x100u));
            }
        for (k = 0; k < 16; k++)
            keys &= ~(1u << WK[k]);     /* (no step held, none toggled) */
        if (!R.slot_show && now_ms - R.save_dn >= 300u) {
            R.slot_show = 1;
            R.dirty |= STRIP_ALL;
        }
    }
    if (R.boot) {                       /* power-on: the style's own show, without the tube's collapse */
        R.boot = 0;
        if (ROMI_SUOMI || !STYLE) {
            R.ufo = TWOS ? 10u : ELEC ? 9u : DUBT ? 8u : FREI ? 7u : SUOMI ? 1u : TEK ? 3u : SCH ? 4u : PSY ? 5u : NEU ? 6u : 2u;
            R.intro = 1;
            R.ufo_t = now_ms - (uint32_t)CRT_FRAMES * 33u;
            R.ufo_ms = now_ms;
            R.ufo_f = CRT_FRAMES;
            R.jg_want = STYLE >= 6 ? JG_OF(R.ufo) + 1u : SUOMI ? 4u : TEK ? 6u : SCH ? 8u : PSY ? 10u : NEU ? 12u : 0u;
            R.dirty |= STRIP_ALL;
        }
    }
    if (pressed & 1u << ROMI_B_GLO)     /* GLO: a tap turns its pages, held 2 s a genre at random */
        R.glo_t = now_ms ? now_ms : 1u;
    if (R.glo_t && (buttons & 1u << ROMI_B_GLO) && now_ms - R.glo_t >= 2000u) {   /* (2 s: not by chance) */
        R.glo_t = 0;
        R.glo_held = 1;
        if (ROMI_SUOMI && !R.mixer) {   /* one of the six genres, not this one (fr3i: only by choice) */
            uint32_t to;                /* (0..9 but fr3i and this one) */
            do
                to = urand(NGENRE);
            while (to == 6u || to == STYLE);
            R.pick = 0;
            show_to((int)to, now_ms);
        }
    }
    if (pressed & 1u << ROMI_B_HOME)    /* HOME: a tap turns its pages, held 0.6 s the genres to choose from */
        R.home_t = now_ms ? now_ms : 1u;
    if (R.home_t && (buttons & 1u << ROMI_B_HOME) && now_ms - R.home_t >= 600u && !R.pick) {
        R.home_t = 0;
        R.home_held = 1;
        if (ROMI_SUOMI && !R.mixer && !R.ufo) {
            R.pick = 1;
            R.pick_cur = R.prj.style;
            R.dirty |= STRIP_ALL;
        }
    }
    if (!(buttons & 1u << ROMI_B_HOME) && (R.btn & 1u << ROMI_B_HOME)) {
        home_tap = !R.home_held && R.home_t && now_ms - R.home_t < 600u;
        R.home_t = 0;
        R.home_held = 0;
    }
    if (!(buttons & 1u << ROMI_B_GLO) && (R.btn & 1u << ROMI_B_GLO)) {
        glo_tap = !R.glo_held && R.glo_t && now_ms - R.glo_t < 600u;   /* a tap; a longer press let go early: nothing */
        R.glo_t = 0;
        R.glo_held = 0;
    }
    R.now = now_ms;
    if (R.ufo && R.intro) {             /* power-on: a press ends the intro and still acts (a press, not a held key or
                                         * a knob: those twitch at power-on and skipped the show) */
        int any = (pressed | kdown) != 0u;
        if (any || R.ufo_f >= CHANGE_MS(R.ufo) / 33u) {
            if (any)
                R.jg_want = 3;
            R.fade = any ? 0u : FADE_OF(R.ufo);
            R.fade_t = R.fade_ms = now_ms;
            R.ufo = 0;
            R.intro = 0;
            R.dirty = STRIP_ALL;
        } else {
            R.btn = buttons;
            R.keys = keys;
            R.touch_ms = now_ms ? now_ms : 1u;
            show_tick(now_ms);
            return;
        }
    }
    if (R.ufo) {                        /* the show runs; a press skips to its end (and does nothing else): a button or a
                                         * key, not a knob (they twitch) */
        int any = (pressed & ~(1u << ROMI_B_GLO | 1u << ROMI_B_HOME)) || kdown;
        R.btn = buttons;
        R.keys = keys;
        R.touch_ms = now_ms ? now_ms : 1u;
        if (any || R.ufo_f >= CHANGE_MS(R.ufo) / 33u) {   /* at its end the style changes: a new groove in it */
            if (any)
                R.jg_want = 3;
            R.fade = FADE_OF(R.ufo);          /* a few frames of fade into the pages */
            R.mus_on = 1;               /* and the music back with it, from the top of the new groove */
            if (R.playing)
                R.want_play = 1;
            R.fade_t = R.fade_ms = now_ms;
            R.ufo = 0;
            if (R.show_to == 6u)
                frei_start();           /* fr3i: an empty project, the genre it came from on each track */
            else {
                R.prj.style = R.show_to;
                set_style();
            }
            R.dirty = STRIP_ALL;
        } else {
            show_tick(now_ms);
        }
        return;
    }
    if (R.pick) {                       /* the genres: any knob scrolls, HOME (or SEL) takes the one marked, white keys
                                         * 1..7 one at once; any other button: back, nothing changed */
        int d = 0, take = -1;
        uint32_t k;
        for (k = 0; k < ROMI_NE; k++)
            d += enc[k];
        if (d) {
            R.pick_cur = (uint8_t)(((int)R.pick_cur + (d > 0 ? 1 : -1) + NGENRE) % NGENRE);
            R.dirty |= STRIP_ALL;
        }
        for (k = 0; k < NGENRE; k++)
            if (kdown >> WK[k] & 1u)
                take = (int)k;
        if ((pressed & (1u << ROMI_B_HOME | 1u << ROMI_B_SEL)) && take < 0)
            take = R.pick_cur;
        if (take >= 0) {
            R.pick = 0;
            if (take != (int)R.prj.style || take == 6)
                show_to(take, now_ms);  /* (fr3i again: a new empty one) */
            R.dirty |= STRIP_ALL;
        } else if (pressed & ~(1u << ROMI_B_HOME | 1u << ROMI_B_SEL)) {
            R.pick = 0;
            R.dirty |= STRIP_ALL;
        }
        R.btn = buttons;
        R.keys = keys;
        return;
    }
    {                                   /* a touch: a button, a key, a knob; it wakes the screen and still acts */
        int any = buttons || keys;
        for (i = 0; i < ROMI_NE && !any; i++)
            any = enc[i] != 0;
        if (any || !R.touch_ms) {
            R.touch_ms = now_ms ? now_ms : 1u;
            if (R.saver) {
                R.saver = 0;
                R.dirty |= STRIP_ALL;
            }
        }
    }
    hs = held_step();                   /* from the keys as they were: a step held since before this call */
    R.btn = buttons;
    R.keys = keys;

    if (R.msg_until && (int32_t)(now_ms - R.msg_until) >= 0) {
        R.msg_until = 0;
        R.dirty |= STRIP_PAGE;
    }
    if (R.gstep_ui != R.seen_gstep) {   /* the playhead moved */
        R.seen_gstep = R.gstep_ui;
        R.dirty |= STRIP_GRID;
    }

    /* transport and pages */
    if (pressed & 1u << ROMI_B_PLAY) {
        if (R.playing)
            R.want_stop = 1;
        else
            R.want_play = 1;
        R.dirty |= STRIP_ALL;
    }
    {
        static const uint8_t PAGE_BTN[ROMI_NPAGES] = {ROMI_B_HOME, ROMI_B_EDIT, ROMI_B_ENV, ROMI_B_FX, ROMI_B_GLO,
                                                  ROMI_B_SEQ, ROMI_B_FX, ROMI_B_SEQ, ROMI_B_SEQ, ROMI_B_LFO,
                                                  ROMI_B_LFO, ROMI_B_EDIT, ROMI_B_GLO, ROMI_B_LFO, ROMI_B_FX,
                                                  ROMI_B_HOME, ROMI_B_FX, ROMI_B_EDIT, ROMI_B_HOME, ROMI_B_SEQ};
        uint8_t was = R.page;
        uint32_t pgp = (pressed & ~(1u << ROMI_B_FX | 1u << ROMI_B_GLO | 1u << ROMI_B_HOME | 1u << ROMI_B_ENV)) |
                       (fx_tap ? 1u << ROMI_B_FX : 0u) | (glo_tap ? 1u << ROMI_B_GLO : 0u) |
                       (home_tap ? 1u << ROMI_B_HOME : 0u) | (env_tap ? 1u << ROMI_B_ENV : 0u);
                                        /* (FX, GLO, HOME and ENV: at their release) */
        if ((pgp & (1u << ROMI_B_HOME | 1u << ROMI_B_EDIT | 1u << ROMI_B_ENV | 1u << ROMI_B_FX | 1u << ROMI_B_GLO |
                    1u << ROMI_B_SEQ)) || lfo_tap) {
            if (R.mixer)                /* a page: the mixer closes (ENV tapped: its page MIX) */
                R.mx_mom = 0;
            R.mixer = 0;
        }
        for (i = 0; i < ROMI_PG_EUCLID; i++)
            if (pgp & 1u << PAGE_BTN[i]) {
                R.page = (uint8_t)i;
                R.dirty |= STRIP_ALL;
            }
        if ((pgp & 1u << ROMI_B_FX) && was == ROMI_PG_FX)
            R.page = ROMI_PG_SC;        /* FX again: the sidechain */
        if ((pgp & 1u << ROMI_B_FX) && was == ROMI_PG_SC)
            R.page = ROMI_PG_SLICE;     /* and again: SLICE */
        if ((pgp & 1u << ROMI_B_FX) && was == ROMI_PG_SLICE)
            R.page = ROMI_PG_SLFO;      /* a fourth time: SLICE's LFO */
        if ((pgp & 1u << ROMI_B_EDIT) && was == ROMI_PG_SOUND)
            R.page = ROMI_PG_SOUND2;    /* EDIT again: SOUND 2 */
        if ((pgp & 1u << ROMI_B_EDIT) && was == ROMI_PG_SOUND2)
            R.page = ROMI_PG_FILTER;    /* a third time: the track's FILTER */
        if ((pgp & 1u << ROMI_B_HOME) && was == ROMI_PG_HOME)
            R.page = ROMI_PG_ENGINE;    /* HOME again: GROOVE 2, the engines of tracks 5 and 6 */
        if ((pgp & 1u << ROMI_B_HOME) && was == ROMI_PG_ENGINE && FREI)
            R.page = ROMI_PG_FREI;      /* fr3i, a third time: the genres of tracks 1..4 */
        if ((pgp & 1u << ROMI_B_GLO) && was == ROMI_PG_GLOBAL)
            R.page = ROMI_PG_GLOBAL2;   /* GLO again: GLOBAL 2 */
        if (lfo_tap) {                  /* LFO tapped: the first LFO's page; again: the second's; then MOD */
            R.page = was == ROMI_PG_LFO1 ? ROMI_PG_LFO2 : was == ROMI_PG_LFO2 ? ROMI_PG_MOD : ROMI_PG_LFO1;
            R.dirty |= STRIP_ALL;
        }
    }
    if (pressed & 1u << ROMI_B_SEQ) {   /* back to the steps, and the page that spreads them */
        R.keys_mode = 0;
        /* SEQ again: the link to another track; and again: the timing of single hits and of the track (and the
         * pattern's FILL); a fourth time: the pattern's own LENGTH, SWING, TRANSP, DENSITY */
        R.page = R.page == ROMI_PG_EUCLID ? ROMI_PG_LINK : R.page == ROMI_PG_LINK ? ROMI_PG_TIMING
               : R.page == ROMI_PG_TIMING ? ROMI_PG_PATTERN : ROMI_PG_EUCLID;   /* a fourth time: the PATTERN's own */
        R.eu_armed = 1;
        R.dirty |= STRIP_ALL;
    }
    if (pressed & 1u << ROMI_B_REC) {
        R.keys_mode ^= 1u;
        R.dirty |= STRIP_ALL;
        romi_message("KEYS", R.keys_mode ? "PLAY" : "STEPS");
    }
    if (pressed & 1u << ROMI_B_SAVE) {  /* (no copying between patterns: B..D are made from A) */
        R.save_wanted = 1;
        romi_message("SAVED", "");
        R.dirty |= STRIP_ALL;
    }

    if (R.mixer) {                      /* the mixer: K1..K4, ALGO, SELECT the six levels; SEL held, any knob the group */
        static const uint8_t MK[ROMI_TRACKS] = {ROMI_E_K1, ROMI_E_K2, ROMI_E_K3, ROMI_E_K4, ROMI_E_ALGO, ROMI_E_SELECT};
        romi_pattern_t *e = EDT;
        int any = 0, g = 0;
        if (buttons & 1u << ROMI_B_SEL) {   /* SEL held: every knob moves the group, each track by the same */
            for (i = 0; i < ROMI_TRACKS; i++)
                g += (int)enc[MK[i]];
            if (g && R.mx_grp) {
                for (i = 0; i < ROMI_TRACKS; i++)
                    if (R.mx_grp >> i & 1u)
                        e->tr[i].level = (uint8_t)clampi((int)e->tr[i].level + g, 0, 127);
                any = 1;
            } else if (g) {
                romi_message("GROUP", "EMPTY: WHITE KEYS");
            }
        } else {
            for (i = 0; i < ROMI_TRACKS; i++)
                if (enc[MK[i]]) {
                    e->tr[i].level = (uint8_t)clampi((int)e->tr[i].level + (int)enc[MK[i]], 0, 127);
                    any = 1;
                }
        }
        for (i = 0; i < 6; i++)         /* white keys 1..6: a track onto the group or off it */
            if (kdown >> WK[i] & 1u) {
                R.mx_grp ^= (uint8_t)(1u << i);
                romi_message(R.mx_grp >> i & 1u ? "GROUP +" : "GROUP -", track_name(i));
                R.dirty |= STRIP_ALL;
            }
        for (i = 0; i < 7; i++) {       /* black keys 1..6 a track, 7 the group: a tap in or out (latched); held past
                                         * a quarter second, only while held (back at the release) */
            uint8_t m = i < 6 ? (uint8_t)(1u << i) : R.mx_grp;
            if (kdown >> BK[i] & 1u) {
                int k, on = 0;
                R.mx_t[i] = now_ms ? now_ms : 1u;
                R.mx_was[i] = 0;
                if (!m)
                    romi_message("GROUP", "EMPTY: WHITE KEYS");
                for (k = 0; k < ROMI_TRACKS; k++)
                    if (m >> k & 1u) {
                        R.mx_was[i] |= (uint8_t)(e->tr[k].mute << k);
                        on |= !e->tr[k].mute;
                    }
                for (k = 0; k < ROMI_TRACKS; k++)   /* at once, on the press: out if any of it plays, else in */
                    if (m >> k & 1u)
                        e->tr[k].mute = on ? 1u : 0u;
                any = 1;
            }
            if (R.mx_t[i] && (keys >> BK[i] & 1u) && now_ms - R.mx_t[i] >= 250u)
                R.mx_mom |= (uint8_t)(1u << i);   /* held: a momentary one */
            if (R.mx_t[i] && !(keys >> BK[i] & 1u)) {
                int k;
                if (R.mx_mom >> i & 1u)     /* let go after a hold: back as it was */
                    for (k = 0; k < ROMI_TRACKS; k++)
                        if (m >> k & 1u)
                            e->tr[k].mute = (uint8_t)(R.mx_was[i] >> k & 1u);
                R.mx_mom &= (uint8_t)~(1u << i);
                R.mx_t[i] = 0;
                any = 1;
            }
        }
        if (any)
            changed();
        if (now_ms - R.mx_ms >= 33u) {  /* the meters */
            R.mx_ms = now_ms;
            R.dirty |= STRIP_ALL;
        }
        goto mixer_pre;
    }

    if (hs >= 0 && e_sel) {             /* a step held: SELECT nudges it early or late */
        romi_step_t *st = &EDT->tr[R.track].step[hs];
        st->shift = (int8_t)clampi(st->shift + e_sel, -ROMI_SHIFT_MAX, ROMI_SHIFT_MAX);
        st->flags |= ROMI_ST_ON;
        R.step_edited = 1;
        e_sel = 0;
        changed();
    }

    if (R.page == ROMI_PG_TIMING && !R.keys_mode && e_sel) {   /* SELECT walks the cursor from hit to hit */
        const romi_track_t *ct = &EDT->tr[R.track];
        int n = e_sel < 0 ? -e_sel : e_sel, dir = e_sel < 0 ? -1 : 1, len = ct->len ? ct->len : 1, k;
        while (n--)
            for (k = 1; k <= len; k++) {
                int c = ((int)R.cursor + dir * k % len + len) % len;
                if (ct->step[c].flags & ROMI_ST_ON) {
                    R.cursor = (uint8_t)c;
                    break;
                }
            }
        e_sel = 0;
        R.dirty |= STRIP_ALL;
    }

    /* the track */
    i = e_sel;
    if (R.keys_mode) {
        int o = R.octave + !!(pressed & 1u << ROMI_B_OCTUP) - !!(pressed & 1u << ROMI_B_OCTDN);
        R.octave = (int8_t)clampi(o, -2, 2);
    } else {
        i += !!(pressed & 1u << ROMI_B_OCTUP) - !!(pressed & 1u << ROMI_B_OCTDN);
    }
    if (i) {
        R.track = (uint8_t)clampi((int)R.track + i, 0, ROMI_TRACKS - 1);
        R.eu_armed = 1;
        R.dirty |= STRIP_ALL;
    }
    tr = &EDT->tr[R.track];
    if (R.cursor >= tr->len)
        R.cursor = (uint8_t)(tr->len ? tr->len - 1u : 0u);

    if (hs >= 0 && enc[ROMI_E_ALGO]) {  /* a step held: ALGORITHM picks its trig condition */
        romi_step_t *st = &tr->step[hs];
        st->cond = (uint8_t)clampi((int)st->cond + (int)enc[ROMI_E_ALGO], 0, ROMI_NCOND - 1);
        st->flags |= ROMI_ST_ON;
        R.step_edited = 1;
        changed();
    } else if (enc[ROMI_E_ALGO]) {      /* the loop's length */
        tr->len = (uint8_t)clampi((int)tr->len + (int)enc[ROMI_E_ALGO], 1, ROMI_STEPS);
        if (tr->eu_hits > tr->len)
            tr->eu_hits = tr->len;
        if (tr->eu_rot >= tr->len)
            tr->eu_rot = (uint8_t)(tr->len - 1u);
        if (R.page == ROMI_PG_EUCLID)   /* on its page the spread follows the length */
            apply_euclid(R.track);
        changed();
    }
mixer_pre:
    if (e_pre && (buttons & 1u << ROMI_B_SEL) && R.sel_t && R.sc_ok == 3u && !R.mixer) {   /* SEL + PRESET: the morph */
        static char mt[8] = "A    B";
        int m = clampi((int)R.sc_mx + e_pre * 4, 0, 127);
        R.sel_used = 1;
        if (m != R.sc_mx) {
            R.sc_mx = (uint8_t)m;
            scene_morph();
            mt[1] = (char)(m < 16 ? '<' : '-');
            mt[2] = (char)(m >= 32 && m < 96 ? '|' : '-');
            mt[3] = (char)(m >= 112 ? '>' : '-');
            romi_message("MORPH", mt);
            changed();
        }
        e_pre = 0;
    }
    if (e_pre) {                        /* the pattern: at the next bar while playing */
        int cur = R.pending_pat != 0xFFu ? R.pending_pat : R.prj.cur_pat;
        int p = clampi(cur + e_pre, 0, ROMI_PATTERNS - 1);
        R.eu_armed = 1;
        if (R.playing)
            R.pending_pat = (uint8_t)(p == R.prj.cur_pat ? 0xFF : p);
        else
            R.prj.cur_pat = (uint8_t)p;
        R.dirty |= STRIP_ALL;
    }

    if (R.mixer)
        goto mixer_end;

    /* the pattern's helpers */
    if (hs >= 0 && (pressed & 1u << ROMI_B_SEL)) {   /* a step held: SEL takes its shift and locks away */
        step_plain(&tr->step[hs]);
        R.step_edited = 1;
        romi_message("STEP", "PLAIN");
        changed();
    } else if (pressed & 1u << ROMI_B_SEL) {   /* decided at the release: see below */
        R.sel_t = now_ms ? now_ms : 1u;
        R.sel_used = 0;
    }
    if (pressed & 1u << ROMI_B_ARP)     /* ARP: a tap mutates the track (at the release); held, FILL */
        R.arp_t = now_ms ? now_ms : 1u;
    if (R.arp_t && (buttons & 1u << ROMI_B_ARP) && !R.fill && now_ms - R.arp_t >= 250u) {
        R.fill = 1;
        R.dirty |= STRIP_ALL;
    }
    if (R.arp_t && !(buttons & 1u << ROMI_B_ARP)) {
        if (R.fill) {
            R.fill = 0;
            R.dirty |= STRIP_ALL;
        } else {
            keep_undo();
            mutate_track(R.track);
            romi_message("MUTATE", track_name(R.track));
            changed();
        }
        R.arp_t = 0;
    }
    if (R.clr_t && (R.keys_mode || !(keys >> 15 & 1u)))   /* CLEAR let go (black key 7: key 15) */
        R.clr_t = 0;
    if (ROMI_SUOMI && R.clr_t && now_ms - R.clr_t >= 2000u) {   /* CLEAR held 2 s, in any style: fr3i, an empty project
                                                                 * beyond the genres, with its show */
        R.clr_t = 0;
        show_to(6, now_ms);
    }
    if (R.new_t && (R.keys_mode || !(keys >> 22 & 1u)))   /* NEW let go (black key 10: key 22) */
        R.new_t = 0;
    if (R.new_t && now_ms - R.new_t >= 450u) {        /* NEW held: the whole groove (UNDO: back to before the press) */
        R.new_t = 0;
        gen_all();
        romi_message("NEW", "GROOVE");
        changed();
    }
    /* SEL let go: a tap mutes the selected track, a hold (half a second) solos it; but if track keys were pressed
     * while it was held (each muting its own track), nothing more */
    if (R.sel_t && !(buttons & 1u << ROMI_B_SEL)) {
        if (R.sel_used) {
            /* (the track keys did it) */
        } else if (now_ms - R.sel_t < 450u) {
            tr->mute ^= 1u;
            changed();
        } else {
            R.solo = (int8_t)(R.solo == (int)R.track ? -1 : (int)R.track);
            romi_message("SOLO", R.solo < 0 ? "OFF" : track_name(R.track));
            R.dirty |= STRIP_ALL;
        }
        R.sel_t = 0;
    }

    /* K1 .. K4: the held step, or the page */
    if (hs >= 0 && (R.page == ROMI_PG_SOUND || R.page == ROMI_PG_SOUND2)) {   /* the step's own sound: locks */
        romi_step_t *st = &tr->step[hs];
        int base = R.page == ROMI_PG_SOUND2 ? 4 : 0;
        for (i = 0; i < 4; i++) {
            int d = (int)enc[ROMI_E_K1 + i], li = base + i, pitch = base && i == 0;
            int v = st->lock[li] ? st->lock[li] - 1 : base ? tr->q[i] : tr->p[i];
            if (!d)
                continue;
            if (!st->lock[li] && lock_count(EDT) >= ROMI_MAX_LOCKS) {   /* a new lock: is there room? */
                romi_message("LOCKS", "FULL");
                continue;
            }
            st->lock[li] = (uint8_t)(clampi(v + (pitch ? d : d * (d > 1 || d < -1 ? 4 : 2)), 0, pitch ? 48 : 127) + 1);
            st->flags |= ROMI_ST_ON;
            R.step_edited = 1;
            changed();
        }
    } else if (hs >= 0) {
        romi_step_t *st = &tr->step[hs];
        int any = 0;
        if (enc[ROMI_E_K1]) {
            st->note = (int8_t)clampi(st->note + (int)enc[ROMI_E_K1], -24, 24);
            any = 1;
        }
        if (enc[ROMI_E_K2]) {           /* clockwise: more likely */
            int c = clampi((int)ROMI_CHANCE(st) + (int)enc[ROMI_E_K2], 1, 100);   /* stepless, 1 % a click */
            st->chance = (uint8_t)(c == 100 ? 0 : c);
            any = 1;
        }
        if (enc[ROMI_E_K3] && slides(R.track)) {   /* OFF, ACC, SLIDE, ACC+SLIDE */
            int v = ((st->flags & ROMI_ST_ACC) ? 1 : 0) | (int)(tr->slide >> hs & 1u) << 1;
            v = clampi(v + (enc[ROMI_E_K3] > 0 ? 1 : -1), 0, 3);
            st->flags = (uint8_t)(v & 1 ? st->flags | ROMI_ST_ACC : st->flags & ~ROMI_ST_ACC);
            tr->slide = (uint16_t)(v & 2 ? tr->slide | 1u << hs : tr->slide & ~(1u << hs));
            any = 1;
        } else if (enc[ROMI_E_K3]) {
            st->flags = (uint8_t)(enc[ROMI_E_K3] > 0 ? st->flags | ROMI_ST_ACC : st->flags & ~ROMI_ST_ACC);
            any = 1;
        }
        if (enc[ROMI_E_K4]) {
            int n = clampi((int)(st->flags & 3u) + (int)enc[ROMI_E_K4], 0, 3);
            st->flags = (uint8_t)((st->flags & ~3u) | (uint32_t)n);
            any = 1;
        }
        if (any) {
            st->flags |= ROMI_ST_ON;    /* editing a step sets it */
            R.step_edited = 1;
            changed();
        }
    } else {
        param_t pp[4];
        uint8_t mode_was = R.prj.mode, style_was = R.prj.style, vg_was[4];
        for (i = 0; i < 4; i++)
            vg_was[i] = R.prj.vg[i];
        uint8_t eng_was[2] = {EDT->tr[ROMI_STAB].engine, EDT->tr[ROMI_CLICK].engine};
        int clap_was = R.track >= ROMI_STAB && tr->engine == ROMI_ENG_NOISE && tr->p[0] * 9 / 128 == 0;
        page_params(pp);
        for (i = 0; i < 4; i++) {
            int d = (int)enc[ROMI_E_K1 + i];
            if (!d || !pp[i].v)
                continue;
            if (pp[i].big)              /* 0..127: two a detent, more when turned fast */
                d *= d > 1 || d < -1 ? 4 : 2;
            if (R.page == ROMI_PG_EUCLID && R.eu_armed) {
                keep_undo();            /* what the steps were before the page spread them */
                R.eu_armed = 0;
            }
            if (pp[i].fmt == F_SHIFT || pp[i].fmt == F_LDEPTH)   /* signed */
                *pp[i].v = (uint8_t)(int8_t)clampi((int)(int8_t)*pp[i].v + d, -(int)pp[i].hi / 2,
                                                   pp[i].fmt == F_LDEPTH ? pp[i].hi / 2 - 1 : pp[i].hi / 2);
            else
                *pp[i].v = (uint8_t)clampi((int)*pp[i].v + d, pp[i].lo, pp[i].hi);
            if (R.page == ROMI_PG_EUCLID)
                apply_euclid(R.track);
            changed();
        }
        if (R.page == ROMI_PG_SLICE && tr->sl_mode == 3) {   /* GRAIN: two tracks at most */
            int t2, ng = 0;
            for (t2 = SL_FIRST; t2 < ROMI_TRACKS; t2++)
                ng += t2 != R.track && EDT->tr[t2].sl_mode == 3;
            if (ng >= SL_GRAINS_MAX) {
                tr->sl_mode = 2;
                romi_message("GRAIN", "TWO TRACKS AT MOST");
            }
        }
        if (R.page == ROMI_PG_SOUND && !clap_was && R.track >= ROMI_STAB && tr->engine == ROMI_ENG_NOISE &&
            tr->p[0] * 9 / 128 == 0) {  /* LENGTH turned to CLAP: the clap where it belongs, with a clap's sound */
            uint8_t len_now = tr->p[0];
            keep_undo();
            clap_steps(tr, 0);
            tr->p[0] = len_now;
            tr->p[1] = 56;
            tr->p[2] = 77;
            tr->q[1] = 0;
            tr->eu_hits = 2;
        }
        if (R.prj.mode != mode_was)
            set_mode(R.prj.mode);
        if (R.prj.style != style_was)
            set_style();
        for (i = 0; i < 4; i++)
            if (R.prj.vg[i] != vg_was[i]) {
                if (R.prj.vg[i] == 6)   /* (fr3i is no genre for a track: over it) */
                    R.prj.vg[i] = (uint8_t)(vg_was[i] < 6 ? 7 : 5);
                frei_genre((int)i);     /* fr3i: a track into another genre */
            }
        for (i = 0; i < 2; i++)
            if (EDT->tr[ROMI_STAB + i].engine != eng_was[i])
                set_engine(ROMI_STAB + i, eng_was[i]);
    }

    /* the keys */
    if (R.keys_mode) {
        for (i = 0; i < ROMI_NKEYS; i++)
            if (kdown >> i & 1u) {
                int note = i - 7 + 12 * R.octave;   /* key 7 is C4: the base note */
                tq_push(R.track, note, 110);
                if (R.playing) {        /* written into the step it fell on */
                    uint32_t len = tr->len ? tr->len : 1u;
                    set_step(tr, R.pos[R.track] % len, 0, 0, clampi(note, ROMI_NOTE_MIN, ROMI_NOTE_MAX));
                    changed();
                }
            }
    } else {
        if (buttons & 1u << ROMI_B_SEL) {   /* SEL held: white keys 1..4 repeat the master (a beat .. a 32nd), 5..8
                                             * PERFORM: tape stop, a filter sweep, the reverb frozen, an echo throw */
            int8_t rq = -1;
            uint8_t px = 0;
            for (i = 0; i < 4; i++)
                if (keys >> WK[i] & 1u)
                    rq = (int8_t)i;
            for (i = 0; i < 4; i++)
                if (keys >> WK[4 + i] & 1u)
                    px |= (uint8_t)(1u << i);
            if (px & ~R.pfx) {
                static const char *const PFN[4] = {"TAPE STOP", "SWEEP", "FREEZE", "THROW"};
                for (i = 0; i < 4; i++)
                    if ((px & ~R.pfx) >> i & 1u)
                        romi_message("PERFORM", PFN[i]);
            }
            R.pfx = px;
            if (rq >= 0 || px)
                R.sel_used = R.step_edited = 1;   /* (no solo at SEL's release, no step toggled at the key's) */
            if (rq != R.br_req) {
                static const char *const BRN[4] = {"1/4", "1/8", "1/16", "1/32"};
                R.br_req = rq;
                if (rq >= 0)
                    romi_message("REPEAT", BRN[rq]);
            }
        } else {
            R.br_req = -1;              /* (SEL let go: the repeat ends, and PERFORM) */
            R.pfx = 0;
        }
        for (i = 0; i < 16; i++)        /* a white key is a step: a tap toggles it */
            if (kup >> WK[i] & 1u) {
                if (R.page == ROMI_PG_TIMING) {   /* on the timing page a key picks the step, and leaves it as it is */
                    if (i < tr->len)
                        R.cursor = (uint8_t)i;
                    R.dirty |= STRIP_ALL;
                } else if (R.step_edited) {
                    if (!(keys & 0x7FFFFFFu))
                        R.step_edited = 0;
                } else if (i < tr->len) {
                    tr->step[i].flags ^= ROMI_ST_ON;
                    if (tr->step[i].flags & ROMI_ST_ON)   /* a step switched on is heard at once (with its note) */
                        tq_push(R.track, tr->step[i].note, 110);
                    changed();
                }
            }
        if (kdown || kup)
            R.dirty |= STRIP_GRID | STRIP_PAGE;
        for (i = 0; i < 11; i++) {
            if (!(kdown >> BK[i] & 1u))
                continue;
            if ((i == 6 || i == 7) && (buttons & 1u << ROMI_B_SEL) && R.sel_t) {   /* SEL + black 7 / 8: a scene */
                scene_store((int)i - 6);
                R.sel_used = 1;
            } else if (i < ROMI_TRACKS && (buttons & 1u << ROMI_B_SEL) && R.sel_t) {
                /* SEL held: the track key mutes its track or lets it play, the selection stays */
                EDT->tr[i].mute ^= 1u;
                R.sel_used = 1;
                romi_message(EDT->tr[i].mute ? "MUTE" : "PLAY", track_name(i));
                changed();
            } else if (i < ROMI_TRACKS) {   /* the first six black keys: the tracks, heard as chosen */
                R.track = (uint8_t)i;
                R.eu_armed = 1;
                tr = &EDT->tr[R.track];
                if (!R.playing)
                    tq_push(i, 0, 110);
                R.dirty |= STRIP_ALL;
            } else if (i == 6) {
                int k;
                keep_undo();
                for (k = 0; k < ROMI_STEPS; k++) {
                    tr->step[k].flags = 0;
                    step_plain(&tr->step[k]);
                }
                romi_message("CLEAR", track_name(R.track));
                R.clr_t = now_ms ? now_ms : 1u;   /* held 2 s: fr3i */
                changed();
            } else if (i == 7 || i == 8) {
                keep_undo();
                rotate_track(R.track, i == 8 ? 1 : -1);
                changed();
            } else if (i == 9 && R.prj.cur_pat && !R.prj.mode) {   /* LAZY, NEW on B..D: that variation again */
                static const char *const VAR[3] = {"VARIATION", "ROLLS", "KEY"};
                R.prj.var_seed[R.prj.cur_pat - 1] = (uint16_t)(xs32(&R.ui_rng) >> 8);
                derive(R.prj.cur_pat);
                romi_message("NEW", VAR[R.prj.cur_pat - 1]);
                R.new_t = now_ms ? now_ms : 1u;
                R.unsaved = 1;
                R.dirty |= STRIP_ALL;
            } else if (i == 9) {            /* NEW: the selected track, at once; held, the whole groove */
                keep_undo();
                gen_track(R.track);
                romi_message("NEW", track_name(R.track));
                R.new_t = now_ms ? now_ms : 1u;
                changed();
            } else if (R.undo_ok && R.undo_pat == (R.prj.mode ? R.prj.cur_pat : 0)) {
                static romi_pattern_t now;      /* (static: not on a small stack) */
                now = *EDT;
                *EDT = R.undo;
                R.undo = now;           /* undo again: redo */
                if (R.eng_keep_ok) {    /* an engine changed in HARD: the other patterns' track too */
                    int k;
                    for (k = 0; k < ROMI_PATTERNS; k++)
                        if (&R.prj.pat[k] != EDT) {
                            romi_track_t x = R.prj.pat[k].tr[R.eng_keep_t];
                            R.prj.pat[k].tr[R.eng_keep_t] = R.eng_keep[k];
                            R.eng_keep[k] = x;
                        }
                }
                romi_message("UNDO", "");
                changed();
            }
        }
    }
    if (R.kick_roll) {                  /* C paused the kick: one time in three a new kick, everywhere */
        R.kick_roll = 0;
        if (urand(3) == 0)
            kick_change();
    }
    if (R.evolve) {                     /* EVOLVE came round: new variations of A */
        R.evolve = 0;
        if (!R.prj.mode) {
            new_seeds();
            R.base_changed = 1;
            R.unsaved = 1;
        }
    }
mixer_end:
    if (R.base_changed) {
        if (!R.prj.mode)
            derive_all();
        R.base_changed = 0;
        R.dirty |= STRIP_ALL;
    }
    if (!R.saver && (int32_t)(now_ms - R.touch_ms) >= (int32_t)ROMI_SAVER_MS) {   /* the screensaver begins */
        int t, k;
        R.saver = 1;
        R.saver_ms = now_ms;
        for (t = 0; t < ROMI_TRACKS; t++) {
            R.sv_hits[t] = R.hits[t];
            for (k = 0; k < 16; k++)
                R.sv_glow[t][k] = 0;
        }
        R.sv_env = 0;
        R.sv_mascot = urand(100) < 30u;
        R.sv_x = (int16_t)((110 + urand(20)) << 4);
        R.sv_y = (int16_t)((60 + urand(120)) << 4);
        R.sv_dx = (int16_t)(urand(2) ? 3 : -3);
        R.sv_dy = (int16_t)(urand(2) ? 7 : -7);
    }
    if (R.fade) {                       /* the fade after the show: 30 frames a second, then the pages alone */
        if (now_ms - R.fade_t >= (uint32_t)FADE_FRAMES * 33u) {
            R.fade = 0;
            R.dirty |= STRIP_ALL;
        } else if (now_ms - R.fade_ms >= 33u) {
            R.fade_ms = now_ms;
            R.dirty |= STRIP_ALL;
        }
    }
    if (R.saver) {                      /* 30 frames a second, the whole screen; nothing else is drawn */
        R.dirty = 0;
        if ((int32_t)(now_ms - R.saver_ms) >= 33) {
            R.saver_ms = now_ms;
            saver_frame();
            R.dirty = STRIP_ALL;
        }
    }
}

uint32_t romi_dirty(void)
{
    uint32_t d = R.dirty & STRIP_ALL;
    R.dirty = 0;
    R.shown += d != 0u;                 /* a picture went out: a show may step on (show_tick) */
    return d;
}

void romi_lights(uint32_t *buttons, uint32_t *keys, uint32_t *dim_buttons, uint32_t *dim_keys)
{
    static const uint8_t WK[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};
    static const uint8_t BK[11] = {1, 3, 5, 8, 10, 13, 15, 17, 20, 22, 25};
    static const uint8_t PAGE_BTN[ROMI_NPAGES] = {ROMI_B_HOME, ROMI_B_EDIT, ROMI_B_ENV, ROMI_B_FX, ROMI_B_GLO,
                                                  ROMI_B_SEQ, ROMI_B_FX, ROMI_B_SEQ, ROMI_B_SEQ, ROMI_B_LFO,
                                                  ROMI_B_LFO, ROMI_B_EDIT, ROMI_B_GLO, ROMI_B_LFO, ROMI_B_FX,
                                                  ROMI_B_HOME, ROMI_B_FX, ROMI_B_EDIT, ROMI_B_HOME, ROMI_B_SEQ};
    const romi_track_t *tr = &PAT->tr[R.track];
    uint32_t b = 1u << PAGE_BTN[R.page], k = 0, dk = 0;
    int i;
    if (R.playing)
        b |= 1u << ROMI_B_PLAY;
    if (R.keys_mode)
        b |= 1u << ROMI_B_REC;
    if (tr->mute || R.solo >= 0)
        b |= 1u << ROMI_B_SEL;
    if (R.unsaved)
        b |= 1u << ROMI_B_SAVE;
    if (R.mixer) {                      /* the mixer: ENV lit; black keys lit while their track plays, the group's key
                                         * (7) while it has tracks; white keys 1..6 lit for the group's tracks */
        b = (b & ~(1u << PAGE_BTN[R.page])) | 1u << ROMI_B_ENV;
        for (i = 0; i < ROMI_TRACKS; i++) {
            if (!PAT->tr[i].mute && (R.solo < 0 || R.solo == i))
                k |= 1u << BK[i];
            else
                dk |= 1u << BK[i];
            if (R.mx_grp >> i & 1u)
                k |= 1u << WK[i];
            else
                dk |= 1u << WK[i];
            R.flash[i] = 0;
        }
        if (R.mx_grp)
            k |= 1u << BK[6];
    } else if (R.pick) {                /* the genres: white keys 1..10, the cursor's bright */
        for (i = 0; i < NGENRE; i++)
            if (i == R.pick_cur)
                k |= 1u << WK[i];
            else
                dk |= 1u << WK[i];
    } else if (R.slot_show) {           /* the slots: used ones lit, the loaded one blinking with the beat */
        for (i = 0; i < ROMI_SLOTS; i++)
            if ((int)i == R.slot_cur)
                k |= 1u << WK[i];
            else if (R.slot_used >> i & 1u)
                dk |= 1u << WK[i];
    } else if (R.keys_mode) {
        k = R.keys;
    } else {
        for (i = 0; i < 16; i++) {
            if (i >= tr->len)
                continue;
            if (tr->step[i].flags & ROMI_ST_ON)
                k |= 1u << WK[i];
            else
                dk |= 1u << WK[i];      /* the loop's length shows as a glow */
            if (R.playing && R.pos[R.track] == i)
                k ^= 1u << WK[i];       /* the playhead inverts its step */
        }
        for (i = 0; i < ROMI_TRACKS; i++) {
            if (i == R.track || R.flash[i])
                k |= 1u << BK[i];
            else if (!PAT->tr[i].mute && R.solo < 0)
                dk |= 1u << BK[i];
            R.flash[i] = 0;
        }
    }
    *buttons = b;
    *keys = k;
    *dim_buttons = ~b & ((1u << ROMI_NB) - 1u);
    *dim_keys = dk & ~k;
}

int romi_state(int what)
{
    const romi_track_t *tr = &PAT->tr[R.track];
    int i, n = 0;
    switch (what) {
    case ROMI_Q_PLAYING: return R.playing;
    case ROMI_Q_TRACK: return R.track;
    case ROMI_Q_PAGE: return R.page;
    case ROMI_Q_BPM: return R.prj.bpm;
    case ROMI_Q_GSTEP: return (int)R.gstep;
    case ROMI_Q_PATTERN: return R.prj.cur_pat;
    case ROMI_Q_KEYS_MODE: return R.keys_mode;
    case ROMI_Q_LEN: return tr->len;
    case ROMI_Q_STEPS_ON:
        for (i = 0; i < ROMI_STEPS; i++)
            n += (tr->step[i].flags & ROMI_ST_ON) != 0;
        return n;
    case ROMI_Q_MUTE: return tr->mute;
    case ROMI_Q_UNSAVED: return R.unsaved;
    case ROMI_Q_POS: return R.pos[R.track];
    case ROMI_Q_SOLO: return R.solo;
    case ROMI_Q_CURSOR: return R.cursor;
    case ROMI_Q_DENSITY: return R.density;
    case ROMI_Q_KEY_STEP: return key_step();
    case ROMI_Q_SAVER: return R.saver;
    case ROMI_Q_UFO: return R.ufo;
    case ROMI_Q_SLOT: return R.slot_cur;
    case ROMI_Q_SLOTS: return R.slot_used;
    case ROMI_Q_SLOTSHOW: return R.slot_show;
    case ROMI_Q_MIXER: return R.mixer;
    case ROMI_Q_MASCOT: return R.saver && R.sv_mascot;
    case ROMI_Q_FILL: return R.fill;
    case ROMI_Q_LFO_PAGE: return R.page == ROMI_PG_LFO1 ? 1 : R.page == ROMI_PG_LFO2 ? 2 : 0;
    case ROMI_Q_HITS + 0: case ROMI_Q_HITS + 1: case ROMI_Q_HITS + 2: case ROMI_Q_HITS + 3: case ROMI_Q_HITS + 4:
    case ROMI_Q_HITS + 5: return (int)R.hits[what - ROMI_Q_HITS];
    case ROMI_Q_NOTE + 0: case ROMI_Q_NOTE + 1: case ROMI_Q_NOTE + 2: case ROMI_Q_NOTE + 3: case ROMI_Q_NOTE + 4:
    case ROMI_Q_NOTE + 5: return R.last_note[what - ROMI_Q_NOTE];
    case ROMI_Q_ACC + 0: case ROMI_Q_ACC + 1: case ROMI_Q_ACC + 2: case ROMI_Q_ACC + 3: case ROMI_Q_ACC + 4:
    case ROMI_Q_ACC + 5: return R.last_acc[what - ROMI_Q_ACC];
    case ROMI_Q_LFOPH + 0: case ROMI_Q_LFOPH + 1: case ROMI_Q_LFOPH + 2: case ROMI_Q_LFOPH + 3: case ROMI_Q_LFOPH + 4:
    case ROMI_Q_LFOPH + 5: {
        int t = what - ROMI_Q_LFOPH;
        const romi_lfo_t *l = &PAT->tr[t].lfo[0];
        float pos = PAT->tr[t].lfo_rst ? R.songpos - R.lfo_t0[t] : R.songpos, c;
        c = (pos < 0.0f ? 0.0f : pos) / (float)LFO_STEPS[l->rate > 8 ? 8 : l->rate];
        return (int)((c - (float)(uint32_t)c) * 1000.0f);
    }
    default: return -1;
    }
}
