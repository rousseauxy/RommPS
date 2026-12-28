/* The console's own list of saves (savedata.db, SQLite): a save that isn't in
 * it isn't there, as far as the console and its games go. One row a save. */
#ifndef ROMM_SAVEDB_H
#define ROMM_SAVEDB_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

typedef struct {
    int64_t id;
    char usb[64]; /* as the list spells it for USB storage */
} savedb_account;

/* The account a list's saves are of. 0; 1 when it has none; -1 when it can't
 * be read, or has saves of more than one. */
int savedb_owner(const char *list, savedb_account *a);

/* What the list says about a save, without whose it is. NULL when it isn't in it, or is broken. */
cJSON *savedb_get(const char *list, const char *title, const char *name);

/* Whether the list calls a save broken: the console opens it for nobody. */
int savedb_broken(const char *list, const char *title, const char *name);

typedef struct {
    const char *name;
    const cJSON *about; /* as savedb_get gives it */
} savedb_line;

/* A list held to change it: nobody else writes to it until savedb_close,
 * which keeps what was put in it, or leaves the list as it was. NULL when the
 * console holds it now; 0 once it's kept. */
typedef struct sqlite3 savedb;
savedb *savedb_hold(const char *list);
int savedb_close(savedb *db, int keep);

/* Puts a game's saves in the list, or what about says of them over what's
 * there. 0 or -1. */
int savedb_put(savedb *db, const char *title, const savedb_line *lines, int n, uint32_t user, const savedb_account *a);

#endif
