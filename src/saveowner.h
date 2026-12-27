/* Whose a console save is. A PS4 or PS5 save names one console user in a
 * param.sfo: the account in ACCOUNT_ID, and the user's number inside PARAMS.
 * It opens for nobody else, so a save goes to RomM naming nobody, and is made
 * the player's own on its way back. Works on the bytes; opens no files. */
#ifndef ROMM_SAVEOWNER_H
#define ROMM_SAVEOWNER_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t account[8];
    uint8_t user[4];
} save_owner;

enum { OWNER_ACCOUNT = 1, OWNER_USER = 2 };

/* Reads who a param.sfo names into o. Returns what it names (OWNER_ bits), 0
 * for nobody: most PS5 games have one like that among the save's files, and
 * the one that counts in the image's header. -1 when it's no param.sfo. */
int saveowner_read(const uint8_t *sfo, size_t n, save_owner *o);

/* Writes to where from is named. Returns what it changed (OWNER_ bits), or -1
 * with sfo as it was: no param.sfo, or from is in it somewhere unknown too. */
int saveowner_change(uint8_t *sfo, size_t n, const save_owner *from, const save_owner *to);

/* For RomM: whoever sfo names, it names nobody after this. Returns as
 * saveowner_change does. */
int saveowner_clear(uint8_t *sfo, size_t n);

/* From RomM: makes to the owner of a param.sfo that names nobody. 0, or -1
 * with sfo as it was: no param.sfo, no room for both, or it names somebody. */
int saveowner_fill(uint8_t *sfo, size_t n, const save_owner *to);

#endif
