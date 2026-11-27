/* SPDX-License-Identifier: MIT
 * ro:MINImal on the M-VAVE FM-1: the glue between fm1-base's platform and the core (core/romi.c, built as a
 * separate -O2 unit: fm1.toml o2). Part of fm1-base's unity build, after the platform: lcd.c and gfx.c are in scope.
 *
 * NOT YET RUN ON AN FM-1. See README.md, "Stand".
 */
#include "core/romi.h"

/* the core names the panel's controls in plat.h's order */
_Static_assert((int)ROMI_B_FX == B_FX && (int)ROMI_B_SEL == B_SEL && (int)ROMI_B_ENV == B_ENV && (int)ROMI_B_LFO == B_LFO &&
               (int)ROMI_B_EDIT == B_EDIT && (int)ROMI_B_GLO == B_GLO && (int)ROMI_B_HOME == B_HOME && (int)ROMI_B_SAVE == B_SAVE &&
               (int)ROMI_B_ARP == B_ARP && (int)ROMI_B_SEQ == B_SEQ && (int)ROMI_B_PLAY == B_PLAY && (int)ROMI_B_REC == B_REC &&
               (int)ROMI_B_OCTDN == B_OCTDN && (int)ROMI_B_OCTUP == B_OCTUP && (int)ROMI_NB == NB, "buttons");
_Static_assert((int)ROMI_E_SELECT == EN_SELECT && (int)ROMI_E_ALGO == EN_ALGO && (int)ROMI_E_PRESET == EN_PRESET &&
               (int)ROMI_E_K1 == EN_K1 && (int)ROMI_E_K4 == EN_K4 && (int)ROMI_NE == NE, "encoders");
_Static_assert(ROMI_NKEYS == NKEYS, "keys");
_Static_assert(ROMI_OBJ_MAX <= PLAT_STORE_MAX, "a packed object fits a store object");
_Static_assert(ROMI_NOBJ == 5 && ROMI_PATTERNS == 4, "settings and four patterns: app.h's objects");
_Static_assert(ROMI_W * ROMI_STRIP_H <= CV_MAX, "a strip fits the canvas");

/* ---- the flash map: what the app may write, checked at compile time ----
 * Each object is a pair of 4 KiB sectors. The FM-1 rules come from fm1-base (plat.h: the data area; the update's
 * staging and its records from 0xE0000), the SMK-37 rules from the porting playbook (fm1-to-smk37 AGENTS.md, hard
 * rule 1 and step 3). These asserts are the allow-list; widen none of them to make something fit. */
#define ROMI_PAIR 0x2000u
#define ROMI_IN(a, lo, hi) ((a) >= (lo) && (a) + ROMI_PAIR <= (hi))
#define ROMI_OFF(a, lo, hi) ((a) + ROMI_PAIR <= (lo) || (a) >= (hi))
/* never written on either board: header and boot loader, Bluetooth pairing, the SMK's factory calibration, the
 * stock resources the SMK needs for a return to stock, key and MAC */
#define ROMI_SAFE(a) (ROMI_OFF(a, 0x00000u, 0x04000u) && ROMI_OFF(a, 0xC0000u, 0xC2000u) && \
                      ROMI_OFF(a, 0xF4000u, 0xFE000u) && ROMI_OFF(a, 0xFF000u, 0x100000u))
/* ro:MINImal's own objects: in fm1-base's data area (FM-1) and in the playbook's window for a firmware's extra
 * objects (SMK-37), which lies inside it */
#define ROMI_OWN(a) (ROMI_IN(a, 0x97000u, 0xE0000u) && ROMI_IN(a, 0xB1000u, 0xBB000u) && ROMI_SAFE(a))
_Static_assert(ROMI_OWN(ROMI_ADDR_SETTINGS) && ROMI_OWN(ROMI_ADDR_PAT_A) && ROMI_OWN(ROMI_ADDR_PAT_B) &&
               ROMI_OWN(ROMI_ADDR_PAT_C) && ROMI_OWN(ROMI_ADDR_PAT_D), "flash map: an object outside the allowed window");
_Static_assert(ROMI_IN(ROMI_ADDR_PANEL, 0x97000u, 0xE0000u) && ROMI_SAFE(ROMI_ADDR_PANEL),
               "flash map: the panel calibration outside the FM-1 data area");
_Static_assert((ROMI_ADDR_SETTINGS | ROMI_ADDR_PAT_A | ROMI_ADDR_PAT_B | ROMI_ADDR_PAT_C | ROMI_ADDR_PAT_D |
                ROMI_ADDR_PANEL) % 0x1000u == 0u, "flash map: an object not on a sector boundary");
_Static_assert(ROMI_ADDR_PAT_A >= ROMI_ADDR_SETTINGS + ROMI_PAIR && ROMI_ADDR_PAT_B >= ROMI_ADDR_PAT_A + ROMI_PAIR &&
               ROMI_ADDR_PAT_C >= ROMI_ADDR_PAT_B + ROMI_PAIR && ROMI_ADDR_PAT_D >= ROMI_ADDR_PAT_C + ROMI_PAIR &&
               (ROMI_ADDR_PANEL >= ROMI_ADDR_PAT_D + ROMI_PAIR || ROMI_ADDR_PANEL + ROMI_PAIR <= ROMI_ADDR_SETTINGS),
               "flash map: two objects overlap");
_Static_assert(OBJ_NOBJ == 14 && APP_STORE_POOL_OBJ0 == OBJ_SLOT1 && APP_STORE_POOL_OBJN == ROMI_SLOTS,
               "flash map: a new object needs its place above and its asserts");
_Static_assert(APP_STORE_POOL_BASE == 0xB1000u && APP_STORE_POOL_BASE + APP_STORE_POOL_N * 0x1000u == 0xBB000u &&
               APP_STORE_POOL_N >= ROMI_SLOTS + 2u, "flash map: the slots' pool is ro:MINImal's window, no more, two spare");
_Static_assert(ROMI_BLOB_MAX <= PLAT_STORE_MAX, "a slot fits a store object");

uint8_t romi_io_buf[ROMI_BLOB_MAX] __attribute__((aligned(4)));   /* a slot's bytes (main loop only; a restore
                                                                   * borrows it: APP_BACKUP_BUF) */
#define prj_buf romi_io_buf
static uint32_t slot_gen;                           /* the newest save's count (in its slot's header) */
static int slot_cur = -1;                           /* the slot loaded, -1 none yet */
static int save_held;                               /* a backup streams: no saving meanwhile */
/* the core's objects (0 the settings, 1..4 patterns A..D) as the platform's */
static const uint8_t PLAT_OBJ[ROMI_NOBJ] = {OBJ_SETTINGS, OBJ_PAT_A, OBJ_PAT_B, OBJ_PAT_C, OBJ_PAT_D};

/* ------------------------------------------------------------------ audio --- */
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12)
{
    uint32_t pkt;
    int port, b;
    while (plat_midi_in(&pkt, &port)) {
        uint32_t st = (pkt >> 8) & 0xFFu, d1 = (pkt >> 16) & 0x7Fu, d2 = (pkt >> 24) & 0x7Fu;
        if ((st & 0xF0u) == 0x90u && d2)
            romi_midi_note(st & 15u, d1, d2);
        else if (st == 0xFAu)
            romi_midi_transport(1);
        else if (st == 0xFCu)
            romi_midi_transport(0);
    }
    romi_render(lr, n, master_q12);
    while ((b = romi_midi_rt_pop()) >= 0)            /* MIDI clock, start and stop: single-byte packets (CIN 0xF) */
        plat_midi_send((uint32_t)b << 8 | 0x0Fu, TO_USB);
    while (romi_midi_out_pop(&pkt))                  /* the tracks' notes, channels 1 to 6 (MIDI OUT +NOTES) */
        plat_midi_send(pkt, TO_USB);
}

void app_panic(void) { romi_panic(); }

/* ------------------------------------------------------------------- boot --- */
/* the project into slot n: 0 = written */
static int slot_save(int n)
{
    uint32_t len = romi_blob_get(prj_buf, sizeof prj_buf, slot_gen + 1u), k;
    if (!len || plat_store_save(OBJ_SLOT1 + (uint32_t)n, prj_buf, len) != 0)
        return -1;
    slot_gen++;
    for (k = 0; k < ROMI_NOBJ; k++)
        romi_store_saved((int)k);
    romi_slot_info(n, romi_project()->style, romi_project()->bpm);
    return 0;
}

/* power-on, and after a restore: the slots as the flash holds them, the newest loaded */
static void slots_load(void)
{
    int n, k, best = -1;
    uint32_t used = 0, gen, st, bpm, best_gen = 0;
    slot_cur = -1;
    for (k = 0; k < ROMI_SLOTS; k++) {              /* the slots: which hold a project, the newest */
        n = plat_store_load(OBJ_SLOT1 + (uint32_t)k, prj_buf, sizeof prj_buf);
        if (n <= 0 || romi_blob_head(prj_buf, (uint32_t)n, &gen, &st, &bpm))
            continue;
        used |= 1u << k;
        romi_slot_info(k, st, bpm);
        if (best < 0 || gen > best_gen)
            best = k, best_gen = gen;
    }
    slot_gen = best_gen;
    if (best >= 0) {
        n = plat_store_load(OBJ_SLOT1 + (uint32_t)best, prj_buf, sizeof prj_buf);
        if (n > 0)
            (void)romi_blob_set(prj_buf, (uint32_t)n);
        slot_cur = best;
    } else {                                        /* none yet: the layout before, object by object, into slot 1 */
        int any = 0;
        for (k = 0; k < ROMI_NOBJ; k++) {           /* each on its own: a damaged pattern leaves the others */
            n = plat_store_load(PLAT_OBJ[k], prj_buf, sizeof prj_buf);
            if (n > 0 && romi_store_set(k, prj_buf, (uint32_t)n) == 0)
                any = 1;
        }
        if (any && slot_save(0) == 0) {
            slot_cur = 0;
            used |= 1u;
        }
    }
    romi_slots(used, slot_cur);
}

void app_init(void)
{
    romi_init(plat_ticks24() ^ 0x524F4D49u);
    slots_load();
}

/* backup and restore (base/device/backup.c) */
int app_backup_playing(void) { return romi_state(ROMI_Q_PLAYING); }
void app_backup_flush(void)                         /* a backup starts: what is not saved yet, saved */
{
    if (romi_state(ROMI_Q_UNSAVED) || slot_cur < 0) {
        if (slot_cur < 0)
            slot_cur = 0;
        if (slot_save(slot_cur) == 0)
            romi_slots(romi_slots_used(), slot_cur);
    }
}
void app_backup_hold(int on) { save_held = on; }
void app_backup_restored(void)                      /* everything from the flash again, as at power-on */
{
    romi_init(plat_ticks24() ^ 0x524F4D49u);
    slots_load();
    romi_message("RESTORED", "8 PROJECTS");
}

/* --------------------------------------------------------------------- UI --- */
static void input(void)
{
    int32_t enc[ROMI_NE];
    uint32_t i, b, k, db, dk;
    for (i = 0; i < ROMI_NE; i++)
        enc[i] = plat_enc((int)i);
    romi_input(plat_buttons(), plat_keys(), enc, plat_ms());
    romi_lights(&b, &k, &db, &dk);
    plat_lights(b, k, db, dk, 1);
}

void app_input_only(void) { input(); }

void app_say(const char *a, const char *b) { romi_message(a, b); }

static uint32_t strip_sum[ROMI_STRIPS], strip_ok;   /* what each strip on the panel shows, as a hash */

void app_ui_init(void)
{
    lcd_fill(0, 0, 240, 240, C_BLACK);
    strip_ok = 0;
}

void app_frame(void)
{
    uint32_t dirty, s, mask;
    int failed = 0;
    input();
    mask = save_held ? 0u : romi_save_wanted();      /* something changed: the project into its slot (one write;
                                                      * it holds the sound for a moment; not while a backup streams) */
    if (mask) {
        if (slot_cur < 0)
            slot_cur = 0;
        failed = slot_save(slot_cur) != 0;
        if (!failed)
            romi_slots(romi_slots_used(), slot_cur);
    }
    if (failed)
        romi_message("SAVE", "FAILED");
    {                                                /* SAVE held + a white key: another slot */
        int want = save_held ? -1 : romi_slot_want();
        if (want >= 0) {
            int n = want & 0xFF, ok;
            if (want & 0x100) {                      /* an empty one: the project saved into it, on in it */
                ok = slot_save(n) == 0;
                if (ok)
                    slot_cur = n;
                romi_slot_done(n, ok, 0);
            } else {
                int len = plat_store_load(OBJ_SLOT1 + (uint32_t)n, prj_buf, sizeof prj_buf);
                uint32_t f = plat_lock();            /* (the audio waits: the project changes all at once) */
                ok = len > 0 && romi_blob_set(prj_buf, (uint32_t)len) == 0;
                plat_unlock(f);
                if (ok)
                    slot_cur = n;
                romi_slot_done(n, ok, 1);
            }
        }
    }
    dirty = romi_dirty();
    for (s = 0; s < ROMI_STRIPS; s++)
        if (dirty >> s & 1u) {
            cv_begin(ROMI_W, ROMI_STRIP_H, C_BLACK);
            uint32_t i, h = 2166136261u;
            romi_draw(cv_px, (int)s);
            for (i = 0; i < ROMI_W * ROMI_STRIP_H; i++) {   /* the canvas holds pixels in the panel's byte order */
                cv_px[i] = swap16(cv_px[i]);
                h = (h ^ cv_px[i]) * 16777619u;
            }
            if (strip_ok >> s & 1u && strip_sum[s] == h)
                continue;               /* the same picture as on the panel: not sent again (the SPI is the slow
                                         * part; in the shows most strips stay as they were from frame to frame) */
            strip_sum[s] = h;
            strip_ok |= 1u << s;
            cv_blit(0, s * ROMI_STRIP_H);
        }
}

#ifdef PLAT_HOST
int app_expect(const char *what, int *got)
{
    static const struct { const char *name; int q; } Q[] = {
        {"playing", ROMI_Q_PLAYING}, {"track", ROMI_Q_TRACK}, {"page", ROMI_Q_PAGE}, {"bpm", ROMI_Q_BPM},
        {"pattern", ROMI_Q_PATTERN}, {"keys_mode", ROMI_Q_KEYS_MODE}, {"len", ROMI_Q_LEN},
        {"steps", ROMI_Q_STEPS_ON}, {"mute", ROMI_Q_MUTE}, {"unsaved", ROMI_Q_UNSAVED}, {"ufo", ROMI_Q_UFO},
        {"slot", ROMI_Q_SLOT}, {"slots", ROMI_Q_SLOTS}, {"slotpage", ROMI_Q_SLOTSHOW},
    };
    uint32_t i;
    for (i = 0; i < sizeof Q / sizeof Q[0]; i++)
        if (!strcmp(what, Q[i].name)) {
            *got = romi_state(Q[i].q);
            return 1;
        }
    return 0;
}
#endif
