#include "pssave.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "platform.h"
#include "savedb.h"
#include "saveowner.h"
#include "sync.h"
#include "util.h"

#define HEADER    0x8000
#define SFO_AT    20 /* in the header: "PS5PARAM", a version, the sfo's size, and this */
#define MAX_DEPTH 8 /* as deep as a zip of ours goes (bundle.c) */
#define MAX_PARTS 64
#define ABOUT_DIR "_rommps"

static uint32_t jget_u32(const cJSON *o, const char *key) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, key);
    return cJSON_IsNumber(v) && v->valuedouble >= 0 && v->valuedouble <= UINT32_MAX ? (uint32_t)v->valuedouble : 0;
}

/* One at a time: there's one mount point, and the rights are the process's. */
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_stuck; /* one that won't unmount: nothing more until the console restarts */

typedef struct {
    int ps5;
    char title[16], user[16];
    char folder[PATH_MAX_LEN], pictures[PATH_MAX_LEN], list[PATH_MAX_LEN], other_list[PATH_MAX_LEN];
    char mount[PATH_MAX_LEN];
} place;

/* Everything there is to know from ".../<user>/savedata[_prospero]/<title id>". */
static int place_of(const char *folder, place *p) {
    char kind[PATH_MAX_LEN], user[PATH_MAX_LEN];
    memset(p, 0, sizeof *p);
    const char *lists = plat_save_lists();
    if (!lists) return -1;
    str_copy(p->folder, sizeof p->folder, folder);
    str_copy(p->title, sizeof p->title, path_basename(folder));
    snprintf(kind, sizeof kind, "%.*s", (int)(strlen(folder) - strlen(path_basename(folder)) - 1), folder);
    snprintf(user, sizeof user, "%.*s", (int)(strlen(kind) - strlen(path_basename(kind)) - 1), kind);
    str_copy(p->user, sizeof p->user, path_basename(user));
    p->ps5 = !strcmp(path_basename(kind), "savedata_prospero");
    if ((!p->ps5 && strcmp(path_basename(kind), "savedata") != 0) || strlen(p->title) != 9 || strlen(p->user) != 8 ||
        strspn(p->user, "0123456789abcdefABCDEF") != 8)
        return -1;
    snprintf(p->pictures, sizeof p->pictures, "%s_meta/user/%s", kind, p->title);
    snprintf(p->list, sizeof p->list, "%s/%s/%s/db/user/savedata.db", lists, path_basename(kind), p->user);
    snprintf(p->other_list, sizeof p->other_list, "%s/%s/%s/db/user/savedata.db", lists, p->ps5 ? "savedata" : "savedata_prospero", p->user);
    snprintf(p->mount, sizeof p->mount, "%s/ps-saves/mnt", plat_data_dir());
    return 0;
}

/* ---- Files ---- */

/* Every file under a in b too, the same, folders included. Both ways round
 * it's a comparison. */
static int all_in(const char *a, const char *b, int depth) {
    DIR *d = depth < MAX_DEPTH ? opendir(a) : NULL;
    struct dirent *de;
    int ok = d != NULL;
    while (ok && (de = readdir(d))) {
        char x[PATH_MAX_LEN], y[PATH_MAX_LEN], hx[33], hy[33];
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        path_join(x, sizeof x, a, de->d_name);
        path_join(y, sizeof y, b, de->d_name);
        if (dir_exists(x)) ok = dir_exists(y) && all_in(x, y, depth + 1);
        else ok = file_exists(y) && md5_file_hex(x, hx) == 0 && md5_file_hex(y, hy) == 0 && !strcmp(hx, hy);
    }
    if (d) closedir(d);
    return ok;
}

/* All of it: files whose names start with a dot, and empty folders too. */
static int copy_all(const char *from, const char *to, int depth) {
    DIR *d = depth < MAX_DEPTH ? opendir(from) : NULL;
    struct dirent *de;
    int rc = d && mkdir_p(to) == 0 ? 0 : -1;
    while (!rc && (de = readdir(d))) {
        char x[PATH_MAX_LEN], y[PATH_MAX_LEN];
        struct stat st;
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        path_join(x, sizeof x, from, de->d_name);
        path_join(y, sizeof y, to, de->d_name);
        if (lstat(x, &st) != 0 || (!S_ISDIR(st.st_mode) && !S_ISREG(st.st_mode))) rc = -1;
        else rc = S_ISDIR(st.st_mode) ? copy_all(x, y, depth + 1) : copy_file(x, y);
        if (rc) LOGE("%s didn't copy: %s", path_basename(x), strerror(errno));
    }
    if (d) closedir(d);
    return rc;
}

/* The folders in from, by their path in it: a zip only keeps those with a file in them. */
static void list_folders(const char *from, const char *rel, cJSON *out, int depth) {
    struct dirent **names;
    char dir[PATH_MAX_LEN];
    path_join(dir, sizeof dir, from, rel);
    const int n = depth < MAX_DEPTH ? scandir(dir, &names, NULL, alphasort) : -1;
    for (int i = 0; i < n; i++) {
        char sub[PATH_MAX_LEN], full[PATH_MAX_LEN];
        if (strcmp(names[i]->d_name, ".") != 0 && strcmp(names[i]->d_name, "..") != 0) {
            snprintf(sub, sizeof sub, "%s%s%s", rel, *rel ? "/" : "", names[i]->d_name);
            path_join(full, sizeof full, from, sub);
            if (dir_exists(full)) {
                cJSON_AddItemToArray(out, cJSON_CreateString(sub));
                list_folders(from, sub, out, depth + 1);
            }
        }
        free(names[i]);
    }
    if (n >= 0) free(names);
}

static int make_folders(const char *in, const cJSON *folders) {
    const cJSON *f;
    cJSON_ArrayForEach(f, folders) {
        char path[PATH_MAX_LEN], rel[PATH_MAX_LEN], *save = NULL;
        if (!cJSON_IsString(f)) return -1;
        str_copy(rel, sizeof rel, f->valuestring);
        for (char *t = strtok_r(rel, "/", &save); t; t = strtok_r(NULL, "/", &save))
            if (!name_is_plain(t)) return -1;
        path_join(path, sizeof path, in, f->valuestring);
        if (f->valuestring[0] == '/' || mkdir_p(path) != 0) return -1;
    }
    return 0;
}

/* ---- One image, open ---- */

static int has_files(const char *on) {
    DIR *d = opendir(on);
    struct dirent *de;
    int n = 0;
    while (d && (de = readdir(d))) n += strcmp(de->d_name, ".") != 0 && strcmp(de->d_name, "..") != 0;
    if (d) closedir(d);
    return n > 0;
}

static int open_save(const place *p, const char *image, const char *key, int read_only) {
    if (g_stuck || mkdir_p(p->mount) != 0 || has_files(p->mount)) return -1;
    return plat_save_mount(image, p->ps5 ? NULL : key, p->mount, read_only);
}

static int close_save(const place *p) {
    if (plat_save_umount(p->mount) == 0) return 0;
    g_stuck = 1;
    LOGE("a save won't close: PS4 and PS5 saves wait until the console has restarted");
    return -1;
}

/* The size of the param.sfo in a PS5 image's header, 0 when there is none. */
static size_t sfo_in(const unsigned char *header) {
    if (memcmp(header, "PS5PARAM", 8) != 0 || header[16] != SFO_AT || header[17]) return 0;
    const size_t n = header[12] | (size_t)header[13] << 8 | (size_t)header[14] << 16 | (size_t)header[15] << 24;
    return n <= HEADER - SFO_AT ? n : 0;
}

/* ---- Taking one out ---- */

/* The owner blanked in the param.sfo at path: what it named, -1 when it
 * can't be. One that's no param.sfo only holds the place of the header's. */
static int blank_file(const char *path, save_owner *was) {
    size_t n = 0;
    unsigned char *sfo = (unsigned char *)read_file(path, &n);
    int named = sfo ? saveowner_read(sfo, n, was) : -1;
    if (named > 0 && (saveowner_clear(sfo, n) != named || write_file_atomic(path, sfo, n) != 0)) named = -2;
    free(sfo);
    return named == -1 ? 0 : named == -2 ? -1 : named;
}

static int has_bytes(const unsigned char *in, size_t n, const uint8_t what[8]) {
    const unsigned char *at = in;
    while (n >= 8 && (at = memchr(at, what[0], (size_t)(in + n - at) - 7))) {
        if (!memcmp(at, what, 8)) return 1;
        if (++at + 8 > in + n) break;
    }
    return 0;
}

/* Whether a file anywhere under dir has the account in it. */
static int names_account(const char *dir, const uint8_t account[8], int depth) {
    DIR *d = opendir(dir);
    struct dirent *de;
    int found = !d;
    while (!found && (de = readdir(d))) {
        char path[PATH_MAX_LEN];
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        path_join(path, sizeof path, dir, de->d_name);
        if (dir_exists(path)) {
            found = depth >= MAX_DEPTH || names_account(path, account, depth + 1);
            continue;
        }
        unsigned char *buf = malloc(1 << 16);
        FILE *f = fopen(path, "rb");
        size_t kept = 0, got;
        found = !buf || !f;
        while (!found && (got = fread(buf + kept, 1, (1 << 16) - kept, f)) > 0) {
            const size_t n = kept + got;
            found = has_bytes(buf, n, account);
            kept = n < 7 ? n : 7; /* one across two pieces counts too */
            memmove(buf, buf + n - kept, kept);
        }
        if (f) fclose(f);
        free(buf);
    }
    if (d) closedir(d);
    return found;
}

#define REFUSED (-3)

/* 0; -1 when it can't be read now; REFUSED when it isn't as expected, which
 * stays so until the game saves again. */
static int take_one(const place *p, const char *name, const char *to) {
    char image[PATH_MAX_LEN], key[PATH_MAX_LEN], files[PATH_MAX_LEN], path[PATH_MAX_LEN];
    snprintf(image, sizeof image, "%s/sdimg_%s", p->folder, name);
    snprintf(key, sizeof key, "%s/%s.bin", p->folder, name);
    path_join(files, sizeof files, to, name);
    remove_tree(files);
    cJSON *about = savedb_get(p->list, p->title, name);
    if (!about) {
        LOGW("%s: %s isn't in the console's list of saves", p->title, name);
        return -1;
    }
    unsigned char *header = calloc(1, HEADER);
    const size_t sfo = header && p->ps5 && plat_save_header(image, header, HEADER, 0) == 0 ? sfo_in(header) : 0;
    int rc = header ? open_save(p, image, key, 1) : -1;
    if (rc == 0) {
        rc = copy_all(p->mount, files, 0);
        if (close_save(p) != 0) rc = -1;
    }
    snprintf(path, sizeof path, "%s/sce_sys/param.sfo", files);
    static const save_owner nobody;
    save_owner was = {{0}, {0}};
    if (sfo) saveowner_read(header + SFO_AT, sfo, &was);
    save_owner in_file = was;
    const int named = rc == 0 ? blank_file(path, &in_file) : -1;
    if (!sfo) was = in_file;
    if (rc == 0 && (named < 0 || (sfo ? saveowner_clear(header + SFO_AT, sfo) <= 0 : named == 0))) {
        LOGE("%s: %s doesn't say whose it is where that's expected: left alone", p->title, name);
        rc = REFUSED;
    }
    if (rc == 0 && memcmp(was.account, nobody.account, 8) != 0 &&
        (names_account(files, was.account, 0) || (sfo && has_bytes(header, HEADER, was.account)))) {
        LOGE("%s: %s has the account number in the game's own files too: it stays on the console", p->title, name);
        rc = REFUSED;
    }
    memset(&was, 0, sizeof was);
    memset(&in_file, 0, sizeof in_file);
    snprintf(path, sizeof path, "%s/" ABOUT_DIR "/%s.header", to, name);
    unlink(path);
    if (rc == 0 && sfo) rc = mkdir_parent(path) == 0 && write_file_atomic(path, header, HEADER) == 0 ? 0 : -1;
    if (rc == 0) {
        cJSON_AddBoolToObject(about, "owner_in_file", named > 0);
        cJSON *folders = cJSON_AddArrayToObject(about, "folders");
        list_folders(files, "", folders, 0);
        char *text = cJSON_PrintUnformatted(about);
        snprintf(path, sizeof path, "%s/" ABOUT_DIR "/%s.json", to, name);
        rc = text && mkdir_parent(path) == 0 && write_file_atomic(path, text, strlen(text)) == 0 ? 0 : -1;
        free(text);
    }
    if (rc != 0) remove_tree(files);
    cJSON_Delete(about);
    free(header);
    return rc;
}

/* Not the console's own copies, nor what's left of one of ours (put_all, move_in). */
static int is_part(const char *file) {
    return !strncmp(file, "sdimg_", 6) && file[6] && strncmp(file + 6, "sce_bu_", 7) != 0 && !str_ends_with_ci(file, ".old") &&
           !str_ends_with_ci(file, ".new");
}

/* What's about to be replaced is written down first, a note for each game: a
 * line a file, "= <path>" for one that's there, which moves to <path>.old,
 * and "+ <path>" for one that's new. As long as that note is there the saves
 * go back to how they were, also when it's found at the next start: this
 * was cut short then, and an image without its own key opens for nobody. */
static void note_path(const place *p, char *out, size_t n) {
    snprintf(out, n, "%s/ps-saves/%s/%s.unfinished", plat_data_dir(), p->user, p->title);
}

static int put_back(const place *p) {
    char note[PATH_MAX_LEN], *save = NULL;
    note_path(p, note, sizeof note);
    char *text = read_file(note, NULL);
    int rc = 0;
    for (char *l = text ? strtok_r(text, "\n", &save) : NULL; l; l = strtok_r(NULL, "\n", &save)) {
        char old[PATH_MAX_LEN + 8];
        if (strlen(l) < 3) continue;
        snprintf(old, sizeof old, "%s.old", l + 2);
        if (*l == '=' ? file_exists(old) && rename(old, l + 2) != 0 : remove_file(l + 2) != 0) {
            LOGE("%s couldn't be put back: %s", l + 2, strerror(errno));
            rc = -1;
        }
    }
    if (text && !rc) LOGW("the console's save is as it was before RomM's");
    free(text);
    return rc ? rc : remove_file(note);
}

int pssave_copy_dir(const char *folder, char *out, size_t n) {
    place p;
    if (place_of(folder, &p) != 0) return -1;
    snprintf(out, n, "%s/ps-saves/%s/%s", plat_data_dir(), p.user, p.title);
    return 0;
}

static int owner_of(const place *p, savedb_account *a) {
    const int found = savedb_owner(p->list, a);
    return found == 1 ? savedb_owner(p->other_list, a) : found;
}

int pssave_known_user(const char *folder) {
    place p;
    savedb_account a;
    return place_of(folder, &p) == 0 && owner_of(&p, &a) == 0;
}

/* The newest of the images as they were when copied: "<size> <mtime>" each. */
static time_t newest_seen(const cJSON *seen) {
    time_t t = 0;
    const cJSON *s;
    cJSON_ArrayForEach(s, seen) {
        const char *at = cJSON_IsString(s) ? strchr(s->valuestring, ' ') : NULL;
        const time_t m = at ? (time_t)strtoll(at + 1, NULL, 10) : 0;
        if (m > t) t = m;
    }
    return t;
}

/* Said once for each time a broken save was written to. */
static void say_broken(const place *p, const char *name, const char *image, const char *stamp, int copied) {
    static cJSON *said; /* image -> as it was then */
    if (!said) said = cJSON_CreateObject();
    const cJSON *was = cJSON_GetObjectItemCaseSensitive(said, image);
    if (cJSON_IsString(was) && !strcmp(was->valuestring, stamp)) return;
    cJSON_DeleteItemFromObjectCaseSensitive(said, image);
    cJSON_AddStringToObject(said, image, stamp);
    LOGW("%s: the console calls %s broken: %s", p->title, name, copied ? "RomM keeps its last good copy" : "it doesn't sync");
}

int pssave_take(const char *folder, const char *copy, int as_is, time_t *mtime, int *broken) {
    place p;
    char seen_path[PATH_MAX_LEN];
    *mtime = 0;
    *broken = 0;
    if (place_of(folder, &p) != 0) return -1;
    pthread_mutex_lock(&g_lock);
    snprintf(seen_path, sizeof seen_path, "%s.json", copy); /* the images as they were when copied */
    char *text = read_file(seen_path, NULL);
    cJSON *seen = text ? cJSON_Parse(text) : NULL, *now = cJSON_CreateObject();
    free(text);
    static cJSON *refused; /* image -> as it was then: not opened again until it's written to */
    if (!refused) refused = cJSON_CreateObject();
    int rc = 0, opened = 0;
    if (as_is) {
        *mtime = newest_seen(seen);
        cJSON_Delete(seen);
        cJSON_Delete(now);
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    if (put_back(&p) != 0) rc = -1; /* one that was cut short */
    DIR *d = opendir(folder);
    if (!d && errno != ENOENT) rc = -1;
    struct dirent *de;
    while (!rc && d && (de = readdir(d))) {
        char image[PATH_MAX_LEN], files[PATH_MAX_LEN], stamp[64];
        struct stat st;
        path_join(image, sizeof image, folder, de->d_name);
        if (!is_part(de->d_name) || stat(image, &st) != 0) continue;
        const char *name = de->d_name + 6;
        snprintf(stamp, sizeof stamp, "%lld %lld", (long long)st.st_size, (long long)st.st_mtime);
        path_join(files, sizeof files, copy, name);
        const cJSON *was = cJSON_GetObjectItemCaseSensitive(seen, name);
        if (!dir_exists(files) || !cJSON_IsString(was) || strcmp(was->valuestring, stamp) != 0) {
            const cJSON *no = cJSON_GetObjectItemCaseSensitive(refused, image);
            if (cJSON_IsString(no) && !strcmp(no->valuestring, stamp)) {
                rc = REFUSED;
                break;
            }
            cJSON_DeleteItemFromObjectCaseSensitive(refused, image);
            if (savedb_broken(p.list, p.title, name)) {
                const int copied = dir_exists(files) && cJSON_IsString(was);
                say_broken(&p, name, image, stamp, copied);
                if (copied) cJSON_AddStringToObject(now, name, was->valuestring);
                else remove_tree(files); /* half a copy, if anything */
                ++*broken;
                continue;
            }
            if (!opened++ && plat_save_rights(1) != 0) rc = -1;
            if (!rc) rc = take_one(&p, name, copy);
            if (rc == REFUSED) cJSON_AddStringToObject(refused, image, stamp);
        }
        if (!rc) cJSON_AddStringToObject(now, name, stamp);
    }
    if (d) closedir(d);
    if (opened) plat_save_rights(0);
    if (!rc && *broken && !now->child) rc = -1; /* not the same as having no saves: RomM's would come down */
    *mtime = newest_seen(now);
    /* Saves that are gone, gone here too. */
    const cJSON *s;
    cJSON_ArrayForEach(s, seen) {
        char path[PATH_MAX_LEN];
        if (rc || !name_is_plain(s->string) || cJSON_GetObjectItemCaseSensitive(now, s->string)) continue;
        path_join(path, sizeof path, copy, s->string);
        remove_tree(path);
        snprintf(path, sizeof path, "%s/" ABOUT_DIR "/%s.json", copy, s->string);
        unlink(path);
        snprintf(path, sizeof path, "%s/" ABOUT_DIR "/%s.header", copy, s->string);
        unlink(path);
    }
    text = cJSON_PrintUnformatted(now);
    if (!rc && (opened || seen) && (mkdir_parent(seen_path) != 0 || write_file_atomic(seen_path, text, strlen(text)) != 0)) rc = -1;
    free(text);
    cJSON_Delete(seen);
    cJSON_Delete(now);
    if (rc == -1) LOGE("%s: its saves couldn't be read, so they don't sync now", p.title);
    pthread_mutex_unlock(&g_lock);
    return rc ? -1 : 0;
}

/* ---- Making one ---- */

typedef struct {
    char name[64];
    char made[PATH_MAX_LEN], made_key[PATH_MAX_LEN]; /* the new one, until it's in place */
    char image[PATH_MAX_LEN], key[PATH_MAX_LEN];     /* where it goes */
    cJSON *about;                                    /* its line in the list */
} part;

/* Fills in the owner of files/sce_sys/param.sfo. */
static int own_file(const char *files, const save_owner *who) {
    char path[PATH_MAX_LEN];
    size_t n = 0;
    snprintf(path, sizeof path, "%s/sce_sys/param.sfo", files);
    unsigned char *sfo = (unsigned char *)read_file(path, &n);
    const int rc = sfo && saveowner_fill(sfo, n, who) == 0 && write_file_atomic(path, sfo, n) == 0 ? 0 : -1;
    free(sfo);
    return rc;
}

/* A new save out of the files, opened again and compared. */
static int make_one(const place *p, const char *from, part *t, const save_owner *who) {
    char files[PATH_MAX_LEN], path[PATH_MAX_LEN];
    const uint32_t blocks = jget_u32(t->about, "blocks"), system = jget_u32(t->about, "system_blocks");
    size_t n = 0;
    path_join(files, sizeof files, from, t->name);
    snprintf(path, sizeof path, "%s/" ABOUT_DIR "/%s.header", from, t->name);
    unsigned char *header = p->ps5 ? (unsigned char *)read_file(path, &n) : NULL, *again = header ? calloc(1, HEADER) : NULL;
    const int in_file = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(t->about, "owner_in_file"));
    const size_t sfo = header && n == HEADER ? sfo_in(header) : 0;
    /* It has to be somebody's: in one of the two, or both. */
    int rc = (header ? sfo && again && saveowner_fill(header + SFO_AT, sfo, who) == 0 : in_file) ? 0 : -1;
    if (rc == 0 && in_file) rc = own_file(files, who);
    if (rc != 0) LOGE("%s: %s can't be made this user's", p->title, t->name);
    unlink(t->made);
    unlink(t->made_key);
    if (rc == 0 && (rc = make_folders(files, cJSON_GetObjectItemCaseSensitive(t->about, "folders"))) == 0)
        rc = plat_save_make(t->made, p->ps5 ? NULL : t->made_key, blocks, system);
    if (rc == 0 && header) rc = plat_save_header(t->made, header, HEADER, 1);
    if (rc == 0 && (rc = open_save(p, t->made, t->made_key, 0)) == 0) {
        rc = has_files(p->mount) ? -1 : copy_all(files, p->mount, 0); /* a new one is empty */
        if (close_save(p) != 0) rc = -1;
    }
    if (rc == 0 && header) rc = plat_save_header(t->made, again, HEADER, 0) == 0 && !memcmp(header, again, HEADER) ? 0 : -1;
    if (rc == 0 && (rc = open_save(p, t->made, t->made_key, 1)) == 0) {
        rc = all_in(files, p->mount, 0) && all_in(p->mount, files, 0) ? 0 : -1;
        if (close_save(p) != 0) rc = -1;
    }
    if (rc != 0) LOGE("%s: a new save for %s couldn't be made; the one there stays", p->title, t->name);
    free(header);
    free(again);
    return rc;
}

/* Across drives too, whole or not at all. */
static int move_in(const char *from, const char *to) {
    char next[PATH_MAX_LEN + 8];
    if (rename(from, to) == 0) return 0;
    snprintf(next, sizeof next, "%s.new", to);
    if (copy_file(from, next) == 0 && chmod(next, 0600) == 0 && rename(next, to) == 0) return unlink(from), 0;
    LOGE("%s can't be put in place: %s", path_basename(to), strerror(errno));
    unlink(next);
    return -1;
}

static int note_file(char **note, const char *path) {
    char old[PATH_MAX_LEN + 8];
    snprintf(old, sizeof old, "%s.old", path);
    if (remove_file(old) != 0) return -1; /* left by one that did finish */
    const size_t had = *note ? strlen(*note) : 0, n = had + strlen(path) + 4;
    char *grown = realloc(*note, n);
    if (!grown) return -1;
    snprintf(grown + had, n - had, "%c %s\n", file_exists(path) ? '=' : '+', path);
    *note = grown;
    return 0;
}

static int replace(const char *made, const char *path) {
    char old[PATH_MAX_LEN + 8];
    snprintf(old, sizeof old, "%s.old", path);
    if (file_exists(path) && rename(path, old) != 0) return -1;
    return move_in(made, path) == 0 && chmod(path, 0600) == 0 ? 0 : -1;
}

/* The new saves in the place of the old, and in the console's list. */
static int put_all(const place *p, part *parts, int n, const savedb_account *a) {
    char note[PATH_MAX_LEN], *text = NULL;
    savedb_line lines[MAX_PARTS];
    int rc = 0;
    /* Held first: in place without its line for as long as that takes, the
     * new save would look like one the game just wrote. */
    savedb *db = savedb_hold(p->list);
    if (!db) return -1;
    /* Making them took a while, and the game may have been opened since. */
    if (sync_console_game_open(p->title)) {
        savedb_close(db, 0);
        return -4;
    }
    note_path(p, note, sizeof note);
    for (int i = 0; i < n && !rc; i++) {
        lines[i] = (savedb_line){parts[i].name, parts[i].about};
        rc = note_file(&text, parts[i].image);
        if (!rc && !p->ps5) rc = note_file(&text, parts[i].key);
    }
    if (!rc) rc = mkdir_parent(note) != 0 ? -1 : write_file_atomic(note, text, strlen(text));
    if (rc) {
        LOGE("%s: can't note down what's to be replaced, so nothing is", p->title);
        savedb_close(db, 0);
        free(text);
        return -1;
    }
    for (int i = 0; i < n && !rc; i++) {
        rc = replace(parts[i].made, parts[i].image);
        if (!rc && !p->ps5) rc = replace(parts[i].made_key, parts[i].key);
    }
    sync(); /* on the drive before the list says they're there */
    if (!rc) rc = savedb_put(db, p->title, lines, n, (uint32_t)strtoul(p->user, NULL, 16), a);
    if (savedb_close(db, !rc) != 0) rc = -1;
    if (!rc) rc = remove_file(note);
    if (rc) put_back(p);
    for (int i = 0; i < n && !rc; i++) {
        char old[PATH_MAX_LEN + 8];
        snprintf(old, sizeof old, "%s.old", parts[i].image);
        unlink(old);
        snprintf(old, sizeof old, "%s.old", parts[i].key);
        unlink(old);
    }
    free(text);
    return rc ? -1 : 0;
}

/* The picture the console shows for it, from the save itself; it isn't worth failing over. */
static void put_picture(const place *p, const char *from, const part *t) {
    char in[PATH_MAX_LEN], to[PATH_MAX_LEN];
    snprintf(in, sizeof in, "%s/%s/sce_sys/icon0.png", from, t->name);
    snprintf(to, sizeof to, "%s/%s_icon0.png", p->pictures, t->name);
    if (!file_exists(in)) return;
    const int made = !dir_exists(p->pictures);
    if (mkdir_p(p->pictures) != 0 || copy_file(in, to) != 0 || chmod(to, 0700) != 0) LOGW("%s: no picture for %s", p->title, t->name);
    if (made) chmod(p->pictures, 0775);
}

/* The saves in from: how many, or -2 when it's something else. */
static int parts_in(const place *p, const char *from, part *parts) {
    DIR *d = opendir(from);
    struct dirent *de;
    int n = 0, bad = !d;
    while (!bad && (de = readdir(d))) {
        char path[PATH_MAX_LEN];
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..") || !strcmp(de->d_name, ABOUT_DIR)) continue;
        part *t = &parts[n];
        path_join(path, sizeof path, from, de->d_name);
        bad = n >= MAX_PARTS || !dir_exists(path) || strlen(de->d_name) >= 32;
        if (bad) break;
        n++;
        str_copy(t->name, sizeof t->name, de->d_name);
        snprintf(path, sizeof path, "%s/" ABOUT_DIR "/%s.json", from, t->name);
        char *text = read_file(path, NULL);
        t->about = text ? cJSON_Parse(text) : NULL;
        free(text);
        const uint32_t blocks = jget_u32(t->about, "blocks"), system = jget_u32(t->about, "system_blocks");
        /* As the console makes them: system blocks are half of all, and only PS5 saves have them. */
        bad = !blocks || blocks > 0x10000 || (system && (!p->ps5 || system != blocks / 2 || blocks % 2));
        snprintf(t->image, sizeof t->image, "%s/sdimg_%s", p->folder, t->name);
        snprintf(t->key, sizeof t->key, "%s/%s.bin", p->folder, t->name);
        snprintf(t->made, sizeof t->made, "%s/ps-saves/new-%d.img", plat_data_dir(), n);
        snprintf(t->made_key, sizeof t->made_key, "%s/ps-saves/new-%d.bin", plat_data_dir(), n);
    }
    if (d) closedir(d);
    return bad || !n ? -2 : n;
}

int pssave_put(const char *from, const char *folder) {
    place p;
    savedb_account a;
    save_owner who;
    part *parts = calloc(MAX_PARTS + 1, sizeof *parts);
    if (!parts || place_of(folder, &p) != 0) return free(parts), -1;
    pthread_mutex_lock(&g_lock);
    int n = put_back(&p) == 0 ? parts_in(&p, from, parts) : -1, rc = n < 0 ? n : 0;
    if (rc == -2) LOGE("%s: these aren't save files RommPS took out of the console's saves", p.title);
    if (rc == 0) {
        if (owner_of(&p, &a) != 0) {
            LOGE("%s: the console doesn't say which account %s has: save once in any game, then try again", p.title, p.user);
            rc = -1;
        }
        const uint32_t user = (uint32_t)strtoul(p.user, NULL, 16);
        for (int i = 0; i < 8; i++) who.account[i] = (uint8_t)((uint64_t)a.id >> 8 * i);
        for (int i = 0; i < 4; i++) who.user[i] = (uint8_t)(user >> 8 * i);
    }
    if (rc == 0 && plat_save_rights(1) != 0) rc = -1;
    else if (rc == 0) {
        for (int i = 0; i < n && !rc; i++) rc = make_one(&p, from, &parts[i], &who);
        plat_save_rights(0);
        const int made = !dir_exists(folder);
        if (!rc && (mkdir_p(folder) != 0 || (made && chmod(folder, 0700) != 0))) rc = -1;
        for (int i = 0; i < n && !rc; i++) {
            cJSON *there = file_exists(parts[i].image) ? savedb_get(p.list, p.title, parts[i].name) : NULL;
            if (file_exists(parts[i].image) && !there && !savedb_broken(p.list, p.title, parts[i].name)) {
                LOGE("%s: the console's list doesn't know the %s that's there: left alone", p.title, parts[i].name);
                rc = -1;
            }
            cJSON_Delete(there);
        }
        if (!rc) rc = put_all(&p, parts, n, &a);
        for (int i = 0; i < n && !rc; i++) put_picture(&p, from, &parts[i]);
        if (rc && made) rmdir(folder); /* only when nothing's in it */
        if (!rc) LOGI("%s: %d save%s made for %s from RomM's files", p.title, n, n == 1 ? "" : "s", p.user);
    }
    for (int i = 0; i < MAX_PARTS; i++) {
        if (parts[i].made[0]) unlink(parts[i].made);
        if (parts[i].made_key[0]) unlink(parts[i].made_key);
        cJSON_Delete(parts[i].about);
    }
    free(parts);
    memset(&who, 0, sizeof who);
    pthread_mutex_unlock(&g_lock);
    return rc;
}
