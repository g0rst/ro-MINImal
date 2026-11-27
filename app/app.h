/* SPDX-License-Identifier: MIT
 * ro:MINImal on the M-VAVE FM-1: the app's half of the contract with fm1-base (base/device/unity.c on the FM-1,
 * base/host/plat_host.c in the host simulator). The instrument itself is core/romi.c. */
#pragma once
#include <stdint.h>
#include "plat.h"

#ifndef APP_NAME                        /* (app_suomi/app.h: the same firmware as suom1saundi) */
#define APP_NAME "ro:MINImal"
#define APP_TAGLINE "rominimal + microhouse"
#define APP_SPLASH_RGB RGB(255, 98, 44)
#endif
#define APP_BLOCK 256u                   /* frames per audio block: 5.8 ms */

/* the store: eight project slots (each the whole project in one object, at most 3840 bytes: core/romi.c
 * romi_blob_get) and the platform's panel calibration. OBJ_SETTINGS and OBJ_PAT_A..D are the layout before the slots
 * (the settings, each pattern on its own): read once at power-on when no slot holds anything yet, saved into slot 1,
 * never written again (their sectors are the slots' pool now). An object's number is in its record: keep them */
enum { OBJ_SETTINGS, OBJ_PANEL, OBJ_PAT_A, OBJ_PAT_B, OBJ_PAT_C, OBJ_PAT_D, OBJ_SLOT1, OBJ_SLOT2, OBJ_SLOT3, OBJ_SLOT4,
       OBJ_SLOT5, OBJ_SLOT6, OBJ_SLOT7, OBJ_SLOT8, OBJ_NOBJ };
/* Where they live: two 4 KiB sectors (A/B) each. ro:MINImal's own five objects sit in 0xB1000..0xBAFFF, a range
 * that is safe on both boards: on the FM-1 inside fm1-base's data area (0x97000..0xDFFFF, clear of the update's
 * staging at 0xE0000 and of Felucca's settings at 0xFC000), and on the SMK-37 inside the store window the porting
 * playbook gives a firmware's extra objects (genkigenki/fm1-to-smk37 AGENTS.md, step 3), clear of every range it
 * protects. app.c checks all of it at compile time (the flash map asserts); never move an object without them. */
#define ROMI_ADDR_SETTINGS 0xB1000u
#define ROMI_ADDR_PAT_A 0xB3000u
#define ROMI_ADDR_PAT_B 0xB5000u
#define ROMI_ADDR_PAT_C 0xB7000u
#define ROMI_ADDR_PAT_D 0xB9000u
#if defined BOARD_SMK37 && BOARD_SMK37
/* The panel calibration is the platform's object; on the SMK-37 the board layer decides its place (and reads the
 * factory calibration at 0xC1000 without ever writing it). Until that layer exists, no SMK-37 build. */
#error "ro:MINImal: no SMK-37 board layer yet: OBJ_PANEL's place on the SMK-37 is not decided (smk37-port.yaml)"
#endif
#define ROMI_ADDR_PANEL 0xDC000u        /* FM-1: the platform's panel calibration, where fm1-base's template has it */
#define APP_STORE_MAP {ROMI_ADDR_SETTINGS, ROMI_ADDR_PANEL, ROMI_ADDR_PAT_A, ROMI_ADDR_PAT_B, ROMI_ADDR_PAT_C, \
                       ROMI_ADDR_PAT_D, ROMI_ADDR_SETTINGS, ROMI_ADDR_SETTINGS, ROMI_ADDR_SETTINGS, ROMI_ADDR_SETTINGS, \
                       ROMI_ADDR_SETTINGS, ROMI_ADDR_SETTINGS, ROMI_ADDR_SETTINGS, ROMI_ADDR_SETTINGS}   /* (the slots: the
                                                                                     * pool's, these unused) */
/* The slots share the ten sectors 0xB1000..0xBAFFF (fm1-base's pool, base/device/storage.c): a sector a copy, the
 * newest copy of each slot current, a save into a free sector (eight slots, two spare: a save never overwrites a
 * slot's only copy). The same window as before, nothing outside it. The pool sees the old pairs' sectors as broken
 * (another object's record) and takes them first, after power-on has read them */
#define APP_STORE_POOL
#define APP_STORE_POOL_BASE ROMI_ADDR_SETTINGS
#define APP_STORE_POOL_N 10u
#define APP_STORE_POOL_OLD 10u          /* (nothing to move in: the old objects are not pooled, the app reads them) */
#define APP_STORE_POOL_OBJ0 OBJ_SLOT1
#define APP_STORE_POOL_OBJN 8u

/* backup and restore over USB (fm1.toml backup = true: base/device/backup.c, base/web/backup, base/tools/fm1_backup.py):
 * the eight slots, all or nothing; never the panel's calibration (the unit's own). The file: "RMBK", version 1 */
#define APP_BACKUP_OBJS {OBJ_SLOT1, OBJ_SLOT2, OBJ_SLOT3, OBJ_SLOT4, OBJ_SLOT5, OBJ_SLOT6, OBJ_SLOT7, OBJ_SLOT8}
#define APP_BACKUP_MAGIC 0x4B424D52u     /* "RMBK" */
#define APP_BACKUP_VERSION 1u
#define APP_BACKUP_WHAT "replaces all 8 projects"
#define APP_BACKUP_BUF romi_io_buf      /* app.c's slot buffer, lent to a restore */

/* the contract: the platform calls these */
void app_init(void);
void app_render(int32_t *lr, uint32_t n, uint32_t master_q12);
void app_panic(void);
void app_ui_init(void);
void app_frame(void);
void app_input_only(void);
void app_say(const char *a, const char *b);
int app_backup_playing(void);           /* backup and restore (base/device/backup.c) */
void app_backup_flush(void);
void app_backup_hold(int on);
void app_backup_restored(void);
extern uint8_t romi_io_buf[];           /* APP_BACKUP_BUF */

/* the host simulator's checks (app/tests/basic.txt) */
#define APP_HOST_EXPECT
int app_expect(const char *what, int *got);
