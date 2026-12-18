/* liuqin-dsu-fixlp.c — Tiny freestanding static ARM64 utility for first-stage /init.
 * Normalizes DSU LpMetadata partition names ending in "_a_gsi" or "_b_gsi"
 * (produced when installing A/B super/ROM zips via DSU Sideloader) to "*_gsi"
 * and recomputes LpMetadataHeader tables_checksum & header_checksum (SHA-256)
 * so Android init.real's TransformFstabForDsu() matches /system, /vendor, /odm, etc.
 *
 * Zero libc dependency: compiles cleanly with
 *   clang --target=aarch64-linux-gnu -nostdlib -static -Os -ffreestanding -fno-stack-protector
 */
#include <stdint.h>
#include <stddef.h>

/* Linux AArch64 syscall numbers */
#define SYS_openat      56
#define SYS_close       57
#define SYS_lseek       62
#define SYS_read        63
#define SYS_write       64
#define SYS_fsync       82
#define SYS_exit_group  94

#define AT_FDCWD        (-100)
#define O_RDWR          2
#define SEEK_SET        0
#define SEEK_END        2

static inline long sc6(long n, long a0, long a1, long a2, long a3, long a4, long a5) {
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a0;
    register long x1 __asm__("x1") = a1;
    register long x2 __asm__("x2") = a2;
    register long x3 __asm__("x3") = a3;
    register long x4 __asm__("x4") = a4;
    register long x5 __asm__("x5") = a5;
    __asm__ volatile("svc #0"
                     : "+r"(x0)
                     : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5)
                     : "memory", "cc");
    return x0;
}

static long sys_openat(int dfd, const char *path, int flags, int mode) {
    return sc6(SYS_openat, dfd, (long)path, flags, mode, 0, 0);
}
static long sys_close(int fd) { return sc6(SYS_close, fd, 0, 0, 0, 0, 0); }
static long sys_lseek(int fd, long off, int wh) { return sc6(SYS_lseek, fd, off, wh, 0, 0, 0); }
static long sys_read(int fd, void *buf, size_t len) { return sc6(SYS_read, fd, (long)buf, (long)len, 0, 0, 0); }
static long sys_write(int fd, const void *buf, size_t len) { return sc6(SYS_write, fd, (long)buf, (long)len, 0, 0, 0); }
static long sys_fsync(int fd) { return sc6(SYS_fsync, fd, 0, 0, 0, 0, 0); }
static void sys_exit(int code) { sc6(SYS_exit_group, code, 0, 0, 0, 0, 0); for (;;) {} }

void *memcpy(void *dst, const void *src, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) *d++ = *s++;
    return dst;
}
void *memset(void *dst, int c, size_t n) {
    uint8_t *d = (uint8_t *)dst;
    while (n--) *d++ = (uint8_t)c;
    return dst;
}
int memcmp(const void *a, const void *b, size_t n) {
    const uint8_t *x = (const uint8_t *)a, *y = (const uint8_t *)b;
    while (n--) { if (*x != *y) return (int)*x - (int)*y; x++; y++; }
    return 0;
}

/* Compact FIPS 180-4 SHA-256 */
static const uint32_t K[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};
static inline uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

static void sha256_block(uint32_t st[8], const uint8_t b[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
        w[i] = ((uint32_t)b[4*i]<<24) | ((uint32_t)b[4*i+1]<<16) | ((uint32_t)b[4*i+2]<<8) | b[4*i+3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr(w[i-15], 7) ^ rotr(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr(w[i-2], 17) ^ rotr(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=st[0], c0=st[1], c=st[2], d=st[3], e=st[4], f=st[5], g=st[6], h=st[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + S1 + ch + K[i] + w[i];
        uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
        uint32_t maj = (a & c0) ^ (a & c) ^ (c0 & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = c0; c0 = a; a = t1 + t2;
    }
    st[0]+=a; st[1]+=c0; st[2]+=c; st[3]+=d; st[4]+=e; st[5]+=f; st[6]+=g; st[7]+=h;
}

static void sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    uint32_t st[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    size_t i = 0;
    while (i + 64 <= len) { sha256_block(st, data + i); i += 64; }
    uint8_t tail[128];
    memset(tail, 0, sizeof(tail));
    size_t rem = len - i;
    memcpy(tail, data + i, rem);
    tail[rem] = 0x80;
    size_t pad_len = (rem < 56) ? 64 : 128;
    uint64_t bits = (uint64_t)len * 8;
    for (int j = 0; j < 8; j++)
        tail[pad_len - 1 - j] = (uint8_t)(bits >> (8 * j));
    sha256_block(st, tail);
    if (pad_len == 128) sha256_block(st, tail + 64);
    for (int j = 0; j < 8; j++) {
        out[4*j]   = (uint8_t)(st[j] >> 24);
        out[4*j+1] = (uint8_t)(st[j] >> 16);
        out[4*j+2] = (uint8_t)(st[j] >> 8);
        out[4*j+3] = (uint8_t)(st[j]);
    }
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}

/* Max 1 MB lp_metadata buffer in static BSS (typical size ~44 KB) */
#define MAX_LP_SIZE (1024 * 1024)
static uint8_t buf[MAX_LP_SIZE];

static int process_file(const char *path) {
    long fd = sys_openat(AT_FDCWD, path, O_RDWR, 0);
    if (fd < 0) return 1;
    long sz = sys_lseek((int)fd, 0, SEEK_END);
    if (sz <= 4096 || sz > MAX_LP_SIZE) { sys_close((int)fd); return 1; }
    if (sys_lseek((int)fd, 0, SEEK_SET) != 0) { sys_close((int)fd); return 1; }
    long got = 0;
    while (got < sz) {
        long r = sys_read((int)fd, buf + got, (size_t)(sz - got));
        if (r <= 0) { sys_close((int)fd); return 1; }
        got += r;
    }

    int modified = 0;
    /* Scan 4-byte aligned LpMetadataHeader magic 0x414C5030 ("0PLA") */
    for (long ho = 0; ho + 128 <= sz; ho += 4) {
        if (rd32(buf + ho) != 0x414C5030u) continue;
        uint32_t hsz = rd32(buf + ho + 8);
        uint32_t tsz = rd32(buf + ho + 44);
        if (hsz < 128 || hsz > 512 || ho + (long)hsz + (long)tsz > sz) continue;

        /* Verify existing header & tables checksums before modifying */
        uint8_t chk[32], htmp[512];
        sha256(buf + ho + hsz, tsz, chk);
        if (memcmp(chk, buf + ho + 48, 32) != 0) continue;
        memcpy(htmp, buf + ho, hsz);
        memset(htmp + 12, 0, 32);
        sha256(htmp, hsz, chk);
        if (memcmp(chk, buf + ho + 12, 32) != 0) continue;

        uint32_t part_off = rd32(buf + ho + 80);
        uint32_t part_n   = rd32(buf + ho + 84);
        uint32_t part_sz  = rd32(buf + ho + 88);
        if (part_sz < 52 || (uint64_t)part_off + (uint64_t)part_n * part_sz > tsz) continue;

        int hdr_mod = 0;
        for (uint32_t i = 0; i < part_n; i++) {
            uint8_t *name = buf + ho + hsz + part_off + (size_t)i * part_sz;
            size_t nlen = 0;
            while (nlen < 36 && name[nlen] != 0) nlen++;
            if (nlen > 6 &&
                name[nlen-6] == '_' &&
                (name[nlen-5] == 'a' || name[nlen-5] == 'b') &&
                name[nlen-4] == '_' && name[nlen-3] == 'g' &&
                name[nlen-2] == 's' && name[nlen-1] == 'i') {
                /* Skip userdata_gsi / scratch_gsi (length/suffix already won't match _a_gsi) */
                name[nlen-6] = '_';
                name[nlen-5] = 'g';
                name[nlen-4] = 's';
                name[nlen-3] = 'i';
                memset(name + nlen - 2, 0, 36 - (nlen - 2));
                hdr_mod = 1;
            }
        }
        if (hdr_mod) {
            sha256(buf + ho + hsz, tsz, buf + ho + 48);
            memset(buf + ho + 12, 0, 32);
            sha256(buf + ho, hsz, buf + ho + 12);
            modified = 1;
        }
    }

    if (modified) {
        if (sys_lseek((int)fd, 0, SEEK_SET) != 0) { sys_close((int)fd); return 2; }
        long put = 0;
        while (put < sz) {
            long w = sys_write((int)fd, buf + put, (size_t)(sz - put));
            if (w <= 0) { sys_close((int)fd); return 2; }
            put += w;
        }
        sys_fsync((int)fd);
    }
    sys_close((int)fd);
    return 0;
}

__attribute__((naked)) void _start(void) {
    __asm__ volatile(
        "ldr x0, [sp]\n"        /* argc */
        "add x1, sp, #8\n"      /* argv */
        "bl c_main\n"
        "mov x8, #94\n"         /* SYS_exit_group */
        "svc #0\n"
    );
}

int c_main(int argc, char **argv) {
    if (argc < 2) return 0;
    return process_file(argv[1]);
}
