/* The console's save images (platform.h, plat_save_*), through
 * libSceFsInternalForVsh. The order of the calls was learned from
 * hzhreal/cecie-payload and c0w-ar/ps5-sd-tool; the code is our own. Checked
 * on firmware 14.23, with PS4 and PS5 saves. */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ps5/kernel.h>

#include "platform.h"
#include "util.h"

#define SAVE_AUTHID 0x4800000000000010UL /* what mounting one asks for */
#define PFS_MAGIC   20130315
#define PS4_BLOCK   0x8000
#define PS5_BLOCK   0x10000

/* A PS4 save's key: sealed in its .bin, opened (and made) by /dev/pfsmgr. */
#define SEALED_LEN   0x60
#define KEY_LEN      0x20
#define PFS_OPEN_KEY 0xC0845302UL
#define PFS_NEW_KEY  0x40845303UL
typedef struct {
    uint8_t sealed[SEALED_LEN], key[KEY_LEN];
    uint32_t result;
} key_request;
/* In place of a key: the console opens the one in a PS5 image itself. */
#define KEY_IN_IMAGE ((uint8_t *)(intptr_t)-2)

/* The library fills these in, and may write more than is known here. */
typedef union { uint8_t raw[512]; struct { uint8_t read_only; const char *budgetid; } o; } mount_opt;
typedef union { uint8_t raw[512]; } umount_opt;
typedef union { uint8_t raw[512]; uint32_t block; } create_opt;

int sceFsInitMountSaveDataOpt(mount_opt *opt);
int sceFsMountSaveData(mount_opt *opt, const char *image, const char *on, uint8_t *key);
int sceFsInitUmountSaveDataOpt(umount_opt *opt);
int sceFsUmountSaveData(umount_opt *opt, const char *on, int handle, int ignore_errors);
int sceFsUfsAllocateSaveData(int fd, uint64_t size, uint64_t flags, int ext);
int sceFsInitCreatePfsSaveDataOpt(create_opt *opt);
int sceFsCreatePfsSaveDataImage(create_opt *opt, const char *image, int unknown, uint64_t size, uint8_t *key);
int sceFsInitCreatePprPfsSaveDataOpt(create_opt *opt);
int sceFsCreatePprPfsSaveDataImage(create_opt *opt, const char *image, int unknown, uint64_t size);
int sceFsTransactionSaveDataReadParam(const char *image, void *out, uint32_t size);
int sceFsTransactionSaveDataWriteParam(const char *image, const void *in, uint32_t size);

const char *plat_save_lists(void) { return "/system_data"; }

int plat_save_rights(int take) {
    static uint64_t had;
    if (!take) return had ? kernel_set_ucred_authid(getpid(), had) : 0;
    had = kernel_get_ucred_authid(getpid());
    if (had && kernel_set_ucred_authid(getpid(), SAVE_AUTHID) == 0) return 0;
    LOGE("no rights to open the console's saves");
    return -1;
}

static int refused(const char *what, const char *image, int rc) {
    LOGE("the console didn't %s %s: 0x%08x", what, path_basename(image), (unsigned)rc);
    return -1;
}

static uint32_t le32(const uint8_t *p) { return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }

/* An image's version (1 a PS4 save, 2 a PS5 one; 0 for no save), its blocks
 * and, of a PS5 one, how many of those are the system's. */
static uint32_t image_kind(const char *image, uint32_t *blocks, uint32_t *system) {
    uint8_t h[0x36C];
    const int fd = open(image, O_RDONLY);
    const int ok = fd >= 0 && pread(fd, h, sizeof h, 0) == (ssize_t)sizeof h;
    if (fd >= 0) close(fd);
    if (!ok || le32(h + 8) != PFS_MAGIC || le32(h + 12) || le32(h + 4)) return 0;
    if (blocks) *blocks = le32(h + 0x38);
    if (system) *system = le32(h + 0x368);
    return le32(h);
}

static int open_key(const char *file, uint8_t key[KEY_LEN]) {
    static const uint8_t none[KEY_LEN];
    key_request req;
    memset(&req, 0, sizeof req);
    int fd = open(file, O_RDONLY);
    int rc = fd >= 0 && read(fd, req.sealed, SEALED_LEN) == SEALED_LEN && !memcmp(req.sealed, "pfsSKKey", 8) ? 0 : -1;
    if (fd >= 0) close(fd);
    if (rc == 0) {
        fd = open("/dev/pfsmgr", O_RDWR);
        rc = fd < 0 ? -1 : ioctl(fd, PFS_OPEN_KEY, &req);
        if (fd >= 0) close(fd);
    }
    if (rc == 0 && !memcmp(req.key, none, KEY_LEN)) rc = -1;
    if (rc == 0) memcpy(key, req.key, KEY_LEN);
    else refused("open the key", file, (int)req.result);
    memset(&req, 0, sizeof req);
    return rc == 0 ? 0 : -1;
}

/* A new key, sealed by this console, into file; the key itself into key. */
static int new_key(const char *file, uint8_t key[KEY_LEN]) {
    key_request req;
    memset(&req, 0, sizeof req);
    int fd = open("/dev/pfsmgr", O_RDWR);
    int rc = fd < 0 ? -1 : ioctl(fd, PFS_NEW_KEY, &req);
    if (fd >= 0) close(fd);
    if (rc != 0 || memcmp(req.sealed, "pfsSKKey", 8) != 0) {
        memset(&req, 0, sizeof req);
        return refused("make a key for", file, rc);
    }
    fd = open(file, O_WRONLY | O_CREAT | O_EXCL, 0600);
    rc = fd >= 0 && write(fd, req.sealed, SEALED_LEN) == SEALED_LEN && fsync(fd) == 0 ? 0 : -1;
    if (fd >= 0 && close(fd) != 0) rc = -1;
    memset(&req, 0, sizeof req);
    if (rc != 0) LOGE("%s can't be written: %s", path_basename(file), strerror(errno));
    return rc == 0 ? open_key(file, key) : -1;
}

/* Nothing is read, written or removed there before it's sure what's there is
 * the save: on this very folder, and read-only when that was asked. */
static int mounted_as(const char *on, int read_only) {
    struct statfs s;
    memset(&s, 0, sizeof s);
    return statfs(on, &s) == 0 && !strcmp(s.f_mntonname, on) && !(s.f_flags & MNT_RDONLY) == !read_only;
}

int plat_save_mount(const char *image, const char *key_file, const char *on, int read_only) {
    mount_opt opt;
    uint8_t key[KEY_LEN] = {0};
    if (image_kind(image, NULL, NULL) != (key_file ? 1U : 2U)) return refused("take for a save", image, 0);
    if (key_file && open_key(key_file, key) != 0) return -1;
    memset(&opt, 0, sizeof opt);
    sceFsInitMountSaveDataOpt(&opt);
    opt.o.budgetid = "system";
    opt.o.read_only = read_only ? 1 : 0;
    const int rc = sceFsMountSaveData(&opt, image, on, key_file ? key : KEY_IN_IMAGE);
    memset(key, 0, sizeof key);
    if (rc < 0) return refused("open", image, rc);
    if (mounted_as(on, read_only)) return 0;
    LOGE("%s opened, but not as asked", path_basename(image));
    return plat_save_umount(on) == 0 ? -1 : -2;
}

int plat_save_umount(const char *on) {
    for (int tries = 0; tries < 5; tries++) {
        umount_opt opt;
        struct statfs s;
        memset(&opt, 0, sizeof opt);
        sceFsInitUmountSaveDataOpt(&opt);
        const int rc = sceFsUmountSaveData(&opt, on, 0, 0);
        memset(&s, 0, sizeof s);
        if (rc >= 0 && statfs(on, &s) == 0 && strcmp(s.f_mntonname, on) != 0) return 0;
        LOGW("a save didn't close: 0x%08x", (unsigned)rc);
        sleep(1);
    }
    return -1;
}

int plat_save_header(const char *image, void *header, size_t n, int write) {
    const int rc = write ? sceFsTransactionSaveDataWriteParam(image, header, (uint32_t)n)
                         : sceFsTransactionSaveDataReadParam(image, header, (uint32_t)n);
    return rc == 0 ? 0 : write ? refused("write the header of", image, rc) : -1;
}

static int make_room(const char *image, uint64_t size, int flags) {
    const int fd = open(image, O_WRONLY | flags, 0600);
    int rc = fd < 0 ? -1 : sceFsUfsAllocateSaveData(fd, size, 0, 0);
    if (fd >= 0 && close(fd) != 0) rc = -1;
    return rc == 0 ? 0 : refused("make room for", image, rc);
}

/* sceFsPprSaveDataConvertSize gives a PS5 save its system blocks. The SDK's
 * stubs don't list it, so it's looked up here. */
static int add_system_blocks(const char *image, uint32_t system) {
    uint32_t lib = 0;
    int (*convert)(const char *image, uint32_t blocks, _Bool cow) = NULL;
    if (kernel_dynlib_handle(getpid(), "libSceFsInternalForVsh.sprx", &lib) == 0)
        *(intptr_t *)&convert = (intptr_t)kernel_dynlib_dlsym(getpid(), lib, "sceFsPprSaveDataConvertSize");
    const int rc = convert ? convert(image, system, 1) : -1;
    return rc == 0 ? 0 : refused("give system blocks to", image, rc);
}

int plat_save_make(const char *image, const char *key_file, uint32_t blocks, uint32_t system) {
    const int ps5 = !key_file;
    const uint32_t block = ps5 ? PS5_BLOCK : PS4_BLOCK;
    const uint64_t size = (uint64_t)blocks * block, first = system ? size / 2 : size;
    uint8_t key[KEY_LEN] = {0};
    create_opt opt;
    struct stat st;
    uint32_t has = 0, has_system = 0;
    if (!ps5 && new_key(key_file, key) != 0) return -1;
    int rc = make_room(image, first, O_CREAT | O_EXCL);
    memset(&opt, 0, sizeof opt);
    if (ps5) sceFsInitCreatePprPfsSaveDataOpt(&opt);
    else sceFsInitCreatePfsSaveDataOpt(&opt);
    if (rc == 0 && opt.block != block) rc = refused("know the block size of", image, (int)opt.block);
    if (rc == 0) {
        rc = ps5 ? sceFsCreatePprPfsSaveDataImage(&opt, image, 0, first) : sceFsCreatePfsSaveDataImage(&opt, image, 0, first, key);
        if (rc != 0) rc = refused("make", image, rc);
    }
    memset(key, 0, sizeof key);
    if (rc == 0 && system) rc = add_system_blocks(image, system) == 0 ? make_room(image, size, 0) : -1;
    if (rc != 0) return -1;
    if (image_kind(image, &has, &has_system) != (ps5 ? 2U : 1U) || stat(image, &st) != 0 || (uint64_t)st.st_size != size ||
        (ps5 && (has != blocks || has_system != system)))
        return refused("make as asked", image, 0);
    return 0;
}
