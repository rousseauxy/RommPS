#include "savedb.h"

#include <string.h>
#include <time.h>

#include "util.h"

#ifdef ROMM_SQLITE
#include <sqlite3.h>

/* What goes along to RomM. Not the rest: whose it is, when it was written
 * (that changes with nothing else changed), and the console's cloud. */
static const char *const ABOUT[] = {"main_title", "sub_title", "detail", "user_param", "blocks", "free_blocks", "size_kib", "system_blocks", "game_title_id"};
#define ABOUT_N (sizeof ABOUT / sizeof *ABOUT)

static sqlite3 *open_list(const char *list, int flags) {
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(list, &db, flags, NULL) == SQLITE_OK && sqlite3_busy_timeout(db, 3000) == SQLITE_OK) return db;
    LOGE("the console's list of saves can't be opened: %s", db ? sqlite3_errmsg(db) : "out of memory");
    sqlite3_close(db);
    return NULL;
}

static sqlite3_stmt *prepare(sqlite3 *db, const char *sql) {
    sqlite3_stmt *s = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &s, NULL) != SQLITE_OK) LOGE("the console's list of saves isn't as expected: %s", sqlite3_errmsg(db));
    return s;
}

int savedb_owner(const char *list, savedb_account *a) {
    memset(a, 0, sizeof *a);
    if (!file_exists(list)) return 1;
    sqlite3 *db = open_list(list, SQLITE_OPEN_READONLY);
    sqlite3_stmt *s = db ? prepare(db, "SELECT DISTINCT account_id, account_id_in_usb_path FROM savedata WHERE account_id <> 0") : NULL;
    int rows = 0, rc = SQLITE_ERROR;
    while (s && (rc = sqlite3_step(s)) == SQLITE_ROW) {
        const char *usb = (const char *)sqlite3_column_text(s, 1);
        a->id = sqlite3_column_int64(s, 0);
        str_copy(a->usb, sizeof a->usb, usb ? usb : "");
        rows++;
    }
    sqlite3_finalize(s);
    sqlite3_close(db);
    if (rc != SQLITE_DONE || rows > 1) return -1;
    return rows ? 0 : 1;
}

cJSON *savedb_get(const char *list, const char *title, const char *name) {
    sqlite3 *db = open_list(list, SQLITE_OPEN_READONLY);
    sqlite3_stmt *s = db ? prepare(db, "SELECT main_title, sub_title, detail, user_param, blocks, free_blocks, size_kib, system_blocks, game_title_id "
                                       "FROM savedata WHERE title_id = ? AND dir_name = ? AND is_broken = 0")
                         : NULL;
    cJSON *about = NULL;
    if (s) {
        sqlite3_bind_text(s, 1, title, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s, 2, name, -1, SQLITE_TRANSIENT);
        if (sqlite3_step(s) == SQLITE_ROW) {
            about = cJSON_CreateObject();
            for (int i = 0; i < (int)ABOUT_N; i++) {
                const char *text = (const char *)sqlite3_column_text(s, i);
                if (sqlite3_column_type(s, i) == SQLITE_INTEGER) cJSON_AddNumberToObject(about, ABOUT[i], (double)sqlite3_column_int64(s, i));
                else cJSON_AddStringToObject(about, ABOUT[i], text ? text : "");
            }
        }
    }
    sqlite3_finalize(s);
    sqlite3_close(db);
    return about;
}

int savedb_broken(const char *list, const char *title, const char *name) {
    sqlite3 *db = open_list(list, SQLITE_OPEN_READONLY);
    sqlite3_stmt *s = db ? prepare(db, "SELECT 1 FROM savedata WHERE title_id = ? AND dir_name = ? AND is_broken <> 0") : NULL;
    int broken = 0;
    if (s) {
        sqlite3_bind_text(s, 1, title, -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(s, 2, name, -1, SQLITE_TRANSIENT);
        broken = sqlite3_step(s) == SQLITE_ROW;
    }
    sqlite3_finalize(s);
    sqlite3_close(db);
    return broken;
}

static void bind_about(sqlite3_stmt *s, const cJSON *about) {
    for (int i = 0; i < (int)ABOUT_N; i++) {
        const cJSON *v = cJSON_GetObjectItemCaseSensitive(about, ABOUT[i]);
        if (cJSON_IsNumber(v)) sqlite3_bind_int64(s, i + 1, (sqlite3_int64)v->valuedouble);
        else sqlite3_bind_text(s, i + 1, cJSON_IsString(v) ? v->valuestring : "", -1, SQLITE_TRANSIENT);
    }
}

/* The statement run with the save's values: how many rows it changed, or -1. */
static int run(sqlite3 *db, const char *sql, const char *title, const char *name, const cJSON *about, uint32_t user, const savedb_account *a) {
    sqlite3_stmt *s = prepare(db, sql);
    char now[40];
    const time_t t = time(NULL);
    struct tm tm;
    gmtime_r(&t, &tm);
    strftime(now, sizeof now, "%Y-%m-%dT%H:%M:%S.00Z", &tm); /* as the console writes it */
    if (!s) return -1;
    bind_about(s, about);
    sqlite3_bind_text(s, 10, now, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 11, title, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(s, 12, name, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(s, 13, user);
    sqlite3_bind_int64(s, 14, a->id);
    sqlite3_bind_text(s, 15, a->usb, -1, SQLITE_TRANSIENT);
    const int rc = sqlite3_step(s);
    if (rc != SQLITE_DONE) LOGE("the console's list of saves wasn't changed: %s", sqlite3_errmsg(db));
    sqlite3_finalize(s);
    return rc == SQLITE_DONE ? sqlite3_changes(db) : -1;
}

static int put_line(sqlite3 *db, const char *title, const savedb_line *l, uint32_t user, const savedb_account *a) {
    const int there = run(db, "UPDATE savedata SET main_title = ?1, sub_title = ?2, detail = ?3, user_param = ?4, blocks = ?5, free_blocks = ?6, "
                              "size_kib = ?7, system_blocks = ?8, game_title_id = ?9, mtime = ?10, user_id = ?13, account_id = ?14, "
                              "account_id_in_usb_path = ?15, is_broken = 0 WHERE title_id = ?11 AND dir_name = ?12",
                          title, l->name, l->about, user, a);
    if (there) return there == 1 ? 0 : -1;
    return run(db, "INSERT INTO savedata (main_title, sub_title, detail, user_param, blocks, free_blocks, size_kib, system_blocks, "
                   "game_title_id, mtime, title_id, dir_name, user_id, account_id, account_id_in_usb_path, tmp_dir_name, is_broken, "
                   "fake_broken, faked_owner, cloud_icon_url, cloud_revision, convert_performance) "
                   "VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, ?14, ?15, '', 0, 0, 0, '', 0, 0)",
               title, l->name, l->about, user, a) == 1 ? 0 : -1;
}

savedb *savedb_hold(const char *list) {
    sqlite3 *db = open_list(list, SQLITE_OPEN_READWRITE);
    if (!db || sqlite3_exec(db, "BEGIN IMMEDIATE", NULL, NULL, NULL) == SQLITE_OK) return db;
    LOGW("the console's list of saves can't be changed now: %s", sqlite3_errmsg(db));
    sqlite3_close(db);
    return NULL;
}

int savedb_put(savedb *db, const char *title, const savedb_line *lines, int n, uint32_t user, const savedb_account *a) {
    for (int i = 0; i < n; i++)
        if (put_line(db, title, &lines[i], user, a) != 0) {
            LOGE("%s: %s didn't get into the console's list: %s", title, lines[i].name, sqlite3_errmsg(db));
            return -1;
        }
    return 0;
}

int savedb_close(savedb *db, int keep) {
    const int kept = keep && sqlite3_exec(db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK;
    if (keep && !kept) LOGE("the console's list of saves wasn't written: %s", sqlite3_errmsg(db));
    if (!kept) sqlite3_exec(db, "ROLLBACK", NULL, NULL, NULL);
    sqlite3_close(db);
    return kept ? 0 : -1;
}

#else /* no console saves here */

int savedb_owner(const char *list, savedb_account *a) { return (void)list, memset(a, 0, sizeof *a), -1; }
cJSON *savedb_get(const char *list, const char *title, const char *name) { return (void)list, (void)title, (void)name, NULL; }
int savedb_broken(const char *list, const char *title, const char *name) { return (void)list, (void)title, (void)name, 0; }
savedb *savedb_hold(const char *list) { return (void)list, NULL; }
int savedb_put(savedb *db, const char *title, const savedb_line *lines, int n, uint32_t user, const savedb_account *a) {
    return (void)db, (void)title, (void)lines, (void)n, (void)user, (void)a, -1;
}
int savedb_close(savedb *db, int keep) { return (void)db, (void)keep, -1; }

#endif
