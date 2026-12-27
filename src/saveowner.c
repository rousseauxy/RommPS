#include "saveowner.h"

#include <string.h>

#define SFO_HEAD  20
#define SFO_ENTRY 16
#define USER_AT   4 /* in PARAMS */

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

static int is_sfo(const uint8_t *s, size_t n) { return n >= SFO_HEAD && !memcmp(s, "\0PSF", 4); }

/* Where the value called name is, when it's at least len bytes; 0 when not. */
static size_t value_at(const uint8_t *s, size_t n, const char *name, size_t len) {
    const size_t name_len = strlen(name) + 1;
    const uint64_t names = le32(s + 8), values = le32(s + 12), count = le32(s + 16);
    for (uint64_t i = 0; i < count && SFO_HEAD + SFO_ENTRY * (i + 1) <= n; i++) {
        const uint8_t *e = s + SFO_HEAD + SFO_ENTRY * i;
        const uint64_t name_at = names + (e[0] | (uint32_t)e[1] << 8), at = values + le32(e + 12);
        if (name_at + name_len > n || memcmp(s + name_at, name, name_len) != 0) continue;
        return le32(e + 4) >= len && at + len <= n ? (size_t)at : 0;
    }
    return 0;
}

static size_t account_at(const uint8_t *s, size_t n) { return value_at(s, n, "ACCOUNT_ID", 8); }
static size_t user_at(const uint8_t *s, size_t n) {
    const size_t at = value_at(s, n, "PARAMS", USER_AT + 4);
    return at ? at + USER_AT : 0;
}

static int blank(const uint8_t *p, size_t n) {
    while (n--) if (*p++) return 0;
    return 1;
}

int saveowner_read(const uint8_t *sfo, size_t n, save_owner *o) {
    memset(o, 0, sizeof *o);
    if (!is_sfo(sfo, n)) return -1;
    const size_t account = account_at(sfo, n), user = user_at(sfo, n);
    if (account) memcpy(o->account, sfo + account, sizeof o->account);
    if (user) memcpy(o->user, sfo + user, sizeof o->user);
    return (blank(o->account, sizeof o->account) ? 0 : OWNER_ACCOUNT) | (blank(o->user, sizeof o->user) ? 0 : OWNER_USER);
}

/* How often what is in it, at any offset; a blank one isn't looked for. */
static int times_in(const uint8_t *s, size_t n, const uint8_t *what, size_t len) {
    int times = 0;
    if (blank(what, len)) return 0;
    for (size_t i = 0; i + len <= n; i++) times += !memcmp(s + i, what, len);
    return times;
}

int saveowner_change(uint8_t *sfo, size_t n, const save_owner *from, const save_owner *to) {
    if (!is_sfo(sfo, n)) return -1;
    size_t account = account_at(sfo, n), user = user_at(sfo, n);
    if (account && (blank(from->account, sizeof from->account) || memcmp(sfo + account, from->account, sizeof from->account) != 0)) account = 0;
    if (user && (blank(from->user, sizeof from->user) || memcmp(sfo + user, from->user, sizeof from->user) != 0)) user = 0;
    if (times_in(sfo, n, from->account, sizeof from->account) != !!account || times_in(sfo, n, from->user, sizeof from->user) != !!user) return -1;
    if (account) memcpy(sfo + account, to->account, sizeof to->account);
    if (user) memcpy(sfo + user, to->user, sizeof to->user);
    return (account ? OWNER_ACCOUNT : 0) | (user ? OWNER_USER : 0);
}

int saveowner_clear(uint8_t *sfo, size_t n) {
    static const save_owner nobody;
    save_owner now;
    return saveowner_read(sfo, n, &now) < 0 ? -1 : saveowner_change(sfo, n, &now, &nobody);
}

int saveowner_fill(uint8_t *sfo, size_t n, const save_owner *to) {
    save_owner now;
    if (saveowner_read(sfo, n, &now) != 0) return -1;
    const size_t account = account_at(sfo, n), user = user_at(sfo, n);
    if (!account || !user) return -1;
    memcpy(sfo + account, to->account, sizeof to->account);
    memcpy(sfo + user, to->user, sizeof to->user);
    return 0;
}
