/* A console save's owner, on made-up param.sfo files: no real save here. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "saveowner.h"

static int g_failed;
#define CHECK(what, ok) do { if (!(ok)) { g_failed++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static const save_owner ANN = {{0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88}, {0xa1, 0xa2, 0xa3, 0xa4}};
static const save_owner BOB = {{0x91, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98}, {0xb1, 0xb2, 0xb3, 0xb4}};

static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> 8 * i); }

enum { NAMES = 20 + 3 * 16, VALUES = NAMES + 32, ACCOUNT = VALUES, PARAMS = VALUES + 8, TITLE = PARAMS + 64, SIZE = TITLE + 16 };

/* ACCOUNT_ID, PARAMS and TITLE, as the console orders them. */
static void make(uint8_t s[SIZE], const save_owner *o) {
    static const struct { const char *name; uint32_t len, at; } E[] = {{"ACCOUNT_ID", 8, 0}, {"PARAMS", 64, 8}, {"TITLE", 16, 72}};
    size_t name = 0;
    memset(s, 0, SIZE);
    memcpy(s, "\0PSF\1\1\0\0", 8);
    put32(s + 8, NAMES);
    put32(s + 12, VALUES);
    put32(s + 16, 3);
    for (int i = 0; i < 3; i++) {
        uint8_t *e = s + 20 + 16 * i;
        e[0] = (uint8_t)name;
        put32(e + 4, E[i].len);
        put32(e + 8, E[i].len);
        put32(e + 12, E[i].at);
        strcpy((char *)s + NAMES + name, E[i].name);
        name += strlen(E[i].name) + 1;
    }
    memcpy(s + TITLE, "A game", 7);
    if (o) {
        memcpy(s + ACCOUNT, o->account, 8);
        memcpy(s + PARAMS + 4, o->user, 4);
    }
}

int main(void) {
    uint8_t s[SIZE], want[SIZE], was[SIZE];
    save_owner o;

    make(s, &ANN);
    CHECK("both are read", saveowner_read(s, SIZE, &o) == (OWNER_ACCOUNT | OWNER_USER) && !memcmp(&o, &ANN, sizeof o));
    make(want, &BOB);
    CHECK("both change", saveowner_change(s, SIZE, &ANN, &BOB) == (OWNER_ACCOUNT | OWNER_USER));
    CHECK("and nothing else does", !memcmp(s, want, SIZE));
    CHECK("somebody else's stays", saveowner_change(s, SIZE, &ANN, &BOB) == 0 && !memcmp(s, want, SIZE));
    CHECK("one's own stays one's own", saveowner_change(s, SIZE, &BOB, &BOB) == (OWNER_ACCOUNT | OWNER_USER) && !memcmp(s, want, SIZE));

    make(s, NULL);
    memcpy(was, s, SIZE);
    CHECK("nobody is named", saveowner_read(s, SIZE, &o) == 0);
    CHECK("nobody stays nobody", saveowner_change(s, SIZE, &ANN, &BOB) == 0 && !memcmp(s, was, SIZE));
    const save_owner none = {{0}, {0}};
    CHECK("nobody doesn't become somebody", saveowner_change(s, SIZE, &none, &BOB) == 0 && !memcmp(s, was, SIZE));

    make(s, &ANN);
    memcpy(s + PARAMS + 41, ANN.user, 4);
    memcpy(was, s, SIZE);
    CHECK("the user somewhere unknown: refused, untouched", saveowner_change(s, SIZE, &ANN, &BOB) == -1 && !memcmp(s, was, SIZE));
    make(s, &ANN);
    memcpy(s + PARAMS + 21, ANN.account, 8);
    memcpy(was, s, SIZE);
    CHECK("the account somewhere unknown: refused, untouched", saveowner_change(s, SIZE, &ANN, &BOB) == -1 && !memcmp(s, was, SIZE));

    /* To RomM and back: Ann's save, then Bob's. */
    make(s, &ANN);
    make(want, NULL);
    CHECK("for RomM it names nobody", saveowner_clear(s, SIZE) == (OWNER_ACCOUNT | OWNER_USER) && !memcmp(s, want, SIZE));
    CHECK("clearing it again is fine", saveowner_clear(s, SIZE) == 0 && !memcmp(s, want, SIZE));
    make(want, &BOB);
    CHECK("back from RomM it's the player's", saveowner_fill(s, SIZE, &BOB) == 0 && !memcmp(s, want, SIZE));
    CHECK("somebody's save isn't filled in", saveowner_fill(s, SIZE, &ANN) == -1 && !memcmp(s, want, SIZE));
    make(s, &ANN);
    memcpy(s + PARAMS + 41, ANN.user, 4);
    memcpy(was, s, SIZE);
    CHECK("an owner that can't be cleared whole: refused", saveowner_clear(s, SIZE) == -1 && !memcmp(s, was, SIZE));

    CHECK("no param.sfo", saveowner_read((const uint8_t *)"not one, but long enough", 24, &o) == -1);
    CHECK("no param.sfo to change", saveowner_change(was, 19, &ANN, &BOB) == -1);
    /* Cut short at every length, and with every byte of its tables wrong: never read outside it. */
    make(want, &ANN);
    for (size_t n = 0; n <= SIZE; n++) {
        uint8_t *cut = malloc(n ? n : 1);
        memcpy(cut, want, n);
        saveowner_read(cut, n, &o);
        saveowner_change(cut, n, &ANN, &BOB);
        saveowner_clear(cut, n);
        saveowner_fill(cut, n, &BOB);
        free(cut);
    }
    for (size_t i = 4; i < VALUES; i++) {
        uint8_t *bad = malloc(SIZE);
        memcpy(bad, want, SIZE);
        bad[i] = 0xff;
        saveowner_read(bad, SIZE, &o);
        saveowner_change(bad, SIZE, &ANN, &BOB);
        saveowner_clear(bad, SIZE);
        saveowner_fill(bad, SIZE, &BOB);
        free(bad);
    }
    puts(g_failed ? "saveowner: FAILED" : "saveowner: ok");
    return g_failed != 0;
}
