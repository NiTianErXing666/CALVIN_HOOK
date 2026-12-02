#include <stdarg.h>
#include <stdint.h>

#include "sohook.h"

// ---------------------------------------------------------------------------
// Freestanding runtime for the handler blob. No libc, no TLS, no constructors.
// ---------------------------------------------------------------------------

// --- syscalls --------------------------------------------------------------

static long sys_call4(long nr, long a, long b, long c, long d) {
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x8 __asm__("x8") = nr;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x1), "r"(x2), "r"(x3), "r"(x8) : "memory", "cc");
    return x0;
}

static long sys_write(int fd, const void *buf, unsigned long n) {
    return sys_call4(64, fd, (long)buf, (long)n, 0);
}

static int sys_open(const char *path) {
    return (int)sys_call4(56, -100 /* AT_FDCWD */, (long)path, 0 /* O_RDONLY */, 0);
}

static long sys_read(int fd, void *buf, unsigned long n) {
    return sys_call4(63, fd, (long)buf, (long)n, 0);
}

static long sys_pread(int fd, void *buf, unsigned long n, int64_t off) {
    return sys_call4(67, fd, (long)buf, (long)n, (long)off);
}

static void sys_close(int fd) { sys_call4(57, fd, 0, 0, 0); }

// --- tiny libc -------------------------------------------------------------

static unsigned long cstrlen(const char *s) {
    unsigned long n = 0;
    while (s[n]) n++;
    return n;
}

static int cstrcmp(const char *a, const char *b) {
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (unsigned char)*a - (unsigned char)*b;
}

static int cmemcmp(const void *a, const void *b, unsigned long n) {
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    for (unsigned long i = 0; i < n; i++) {
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    }
    return 0;
}

static void cmemcpy(void *dst, const void *src, unsigned long n) {
    unsigned char *d = (unsigned char *)dst;
    const unsigned char *s = (const unsigned char *)src;
    while (n--) *d++ = *s++;
}

static uint16_t le16(const unsigned char *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t le32(const unsigned char *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t le64(const unsigned char *p) {
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

// --- /proc/self/maps + ELF symbol lookup -----------------------------------

static char g_maps[32768];
static char g_strtab[32768];

static int hexval(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static const char *parse_hex(const char *p, unsigned long *out) {
    unsigned long v = 0;
    int any = 0;
    int h;
    while ((h = hexval(*p)) >= 0) {
        v = v * 16 + (unsigned long)h;
        p++;
        any = 1;
    }
    if (!any) return 0;
    *out = v;
    return p;
}

static const char *skip_spaces(const char *p) {
    while (*p == ' ' || *p == '\t') p++;
    return p;
}

static unsigned long read_maps(void) {
    int fd = sys_open("/proc/self/maps");
    if (fd < 0) return 0;
    unsigned long total = 0;
    while (total + 1 < sizeof(g_maps)) {
        long n = sys_read(fd, g_maps + total, sizeof(g_maps) - 1 - total);
        if (n <= 0) break;
        total += (unsigned long)n;
    }
    g_maps[total] = 0;
    sys_close(fd);
    return total;
}

// Find the lowest mapping whose basename is `module`. Returns the load bias and
// copies the path. A mapping with file offset 0 starts at the bias itself.
static int find_module(const char *module, unsigned long *bias, char *path,
                       unsigned long path_cap) {
    unsigned long mlen = cstrlen(module);
    unsigned long best_start = ~0UL, best_offset = 0;
    int found = 0;
    const char *p = g_maps;
    while (*p) {
        const char *line = p;
        while (*p && *p != '\n') p++;
        const char *next = (*p == '\n') ? p + 1 : p;

        unsigned long start = 0, end = 0, offset = 0;
        const char *q = parse_hex(line, &start);
        if (q && *q == '-') {
            q = parse_hex(q + 1, &end);
            q = skip_spaces(q);
            q += 4;  // perms
            q = skip_spaces(q);
            q = parse_hex(q, &offset);
            q = skip_spaces(q);
            while (*q && *q != ' ' && *q != '\n') q++;  // dev
            q = skip_spaces(q);
            while (*q && *q != ' ' && *q != '\n') q++;  // inode
            q = skip_spaces(q);
            const char *path_begin = q;
            while (*q && *q != '\n') q++;
            unsigned long plen = (unsigned long)(q - path_begin);
            while (plen && (path_begin[plen - 1] == ' ' || path_begin[plen - 1] == '\r')) plen--;
            // Strip " (deleted)".
            const char *deleted = 0;
            for (unsigned long i = 0; i + 10 <= plen; i++) {
                if (path_begin[i] == ' ' && path_begin[i + 1] == '(') {
                    deleted = path_begin + i;
                    break;
                }
            }
            if (deleted) plen = (unsigned long)(deleted - path_begin);

            if (plen > mlen && path_begin[plen - mlen - 1] == '/' &&
                cmemcmp(path_begin + plen - mlen, module, mlen) == 0) {
                if (start < best_start) {
                    best_start = start;
                    best_offset = offset;
                    unsigned long n = plen < path_cap - 1 ? plen : path_cap - 1;
                    cmemcpy(path, path_begin, n);
                    path[n] = 0;
                    found = 1;
                }
            }
        }
        p = next;
    }
    if (!found) return 0;
    *bias = best_offset == 0 ? best_start : best_start - best_offset;
    return 1;
}

static int vaddr_to_off(const unsigned char *ph, int phnum, uint64_t vaddr, uint64_t *off) {
    for (int i = 0; i < phnum; i++) {
        const unsigned char *p = ph + (unsigned long)i * 56;
        if (le32(p + 0) != 1) continue;  // PT_LOAD
        uint64_t p_offset = le64(p + 8);
        uint64_t p_vaddr = le64(p + 16);
        uint64_t p_filesz = le64(p + 32);
        if (vaddr >= p_vaddr && vaddr < p_vaddr + p_filesz) {
            *off = p_offset + (vaddr - p_vaddr);
            return 1;
        }
    }
    return 0;
}

static uint32_t gnu_hash(const char *s) {
    uint32_t h = 5381;
    while (*s) h = h * 33 + (unsigned char)*s++;
    return h;
}

typedef int (*log_write_t)(int prio, const char *tag, const char *text);
static log_write_t g_log_write;
static int g_log_tried;

static void *resolve_in_file(const char *path, unsigned long base, const char *symbol) {
    int fd = sys_open(path);
    if (fd < 0) return 0;

    unsigned char ehdr[64];
    if (sys_pread(fd, ehdr, sizeof(ehdr), 0) != (long)sizeof(ehdr)) {
        sys_close(fd);
        return 0;
    }
    if (ehdr[0] != 0x7f || ehdr[1] != 'E' || ehdr[2] != 'L' || ehdr[3] != 'F' ||
        ehdr[4] != 2 /* ELFCLASS64 */ || ehdr[5] != 1 /* little endian */) {
        sys_close(fd);
        return 0;
    }
    uint64_t phoff = le64(ehdr + 0x20);
    uint16_t phentsize = le16(ehdr + 0x36);
    uint16_t phnum = le16(ehdr + 0x38);
    if (phentsize != 56 || phnum == 0 || phnum > 64) {
        sys_close(fd);
        return 0;
    }
    unsigned char ph[64 * 56];
    if (sys_pread(fd, ph, (unsigned long)phnum * 56, (int64_t)phoff) != (long)phnum * 56) {
        sys_close(fd);
        return 0;
    }

    uint64_t dyn_off = 0, dyn_size = 0;
    for (int i = 0; i < phnum; i++) {
        const unsigned char *p = ph + (unsigned long)i * 56;
        if (le32(p + 0) == 2) {  // PT_DYNAMIC
            dyn_off = le64(p + 8);
            dyn_size = le64(p + 32);
            break;
        }
    }
    if (!dyn_off || !dyn_size || dyn_size > 8192) {
        sys_close(fd);
        return 0;
    }
    unsigned char dyn[8192];
    if (sys_pread(fd, dyn, (unsigned long)dyn_size, (int64_t)dyn_off) != (long)dyn_size) {
        sys_close(fd);
        return 0;
    }

    uint64_t dt_strtab = 0, dt_symtab = 0, dt_strsz = 0, dt_hash = 0, dt_gnu_hash = 0;
    for (uint64_t i = 0; i + 16 <= dyn_size; i += 16) {
        uint64_t tag = le64(dyn + i);
        uint64_t val = le64(dyn + i + 8);
        if (tag == 0) break;
        if (tag == 5) dt_strtab = val;
        else if (tag == 6) dt_symtab = val;
        else if (tag == 10) dt_strsz = val;
        else if (tag == 4) dt_hash = val;
        else if (tag == 0x6ffffef5) dt_gnu_hash = val;
    }
    if (!dt_strtab || !dt_symtab) {
        sys_close(fd);
        return 0;
    }
    uint64_t strtab_off = 0, symtab_off = 0;
    if (!vaddr_to_off(ph, phnum, dt_strtab, &strtab_off) ||
        !vaddr_to_off(ph, phnum, dt_symtab, &symtab_off)) {
        sys_close(fd);
        return 0;
    }
    unsigned long strsz = dt_strsz < sizeof(g_strtab) - 1 ? (unsigned long)dt_strsz
                                                          : sizeof(g_strtab) - 1;
    if (sys_pread(fd, g_strtab, strsz, (int64_t)strtab_off) != (long)strsz) {
        sys_close(fd);
        return 0;
    }
    g_strtab[strsz] = 0;

    void *result = 0;

    // Preferred: GNU hash lookup.
    if (dt_gnu_hash) {
        uint64_t gh_off = 0;
        if (vaddr_to_off(ph, phnum, dt_gnu_hash, &gh_off)) {
            unsigned char hdr[16];
            if (sys_pread(fd, hdr, sizeof(hdr), (int64_t)gh_off) == (long)sizeof(hdr)) {
                uint32_t nbuckets = le32(hdr + 0);
                uint32_t symoffset = le32(hdr + 4);
                uint32_t bloom_size = le32(hdr + 8);
                if (nbuckets > 0 && nbuckets < 0x100000 && bloom_size < 0x100000) {
                    uint64_t buckets_off = gh_off + 16 + (uint64_t)bloom_size * 8;
                    uint64_t chains_off = buckets_off + (uint64_t)nbuckets * 4;
                    uint32_t hash = gnu_hash(symbol);
                    unsigned char bucket_buf[4];
                    if (sys_pread(fd, bucket_buf, 4,
                                  (int64_t)(buckets_off + (hash % nbuckets) * 4)) == 4) {
                        uint32_t bucket = le32(bucket_buf);
                        if (bucket >= symoffset) {
                            uint32_t idx = bucket;
                            for (int guard = 0; guard < 100000; guard++, idx++) {
                                unsigned char chain_buf[4];
                                if (sys_pread(fd, chain_buf, 4,
                                              (int64_t)(chains_off + (idx - symoffset) * 4)) != 4) {
                                    break;
                                }
                                uint32_t chain = le32(chain_buf);
                                if ((chain | 1u) == (hash | 1u)) {
                                    unsigned char sym[24];
                                    if (sys_pread(fd, sym, 24,
                                                  (int64_t)(symtab_off + (uint64_t)idx * 24)) == 24) {
                                        uint32_t st_name = le32(sym + 0);
                                        uint16_t st_shndx = le16(sym + 6);
                                        uint64_t st_value = le64(sym + 8);
                                        if (st_shndx != 0 && st_name < strsz &&
                                            cstrcmp(g_strtab + st_name, symbol) == 0) {
                                            result = (void *)(base + st_value);
                                            break;
                                        }
                                    }
                                }
                                if (chain & 1u) break;
                            }
                        }
                    }
                }
            }
        }
    }

    // Fallback: DT_HASH linear scan.
    if (!result && dt_hash) {
        uint64_t hh_off = 0;
        if (vaddr_to_off(ph, phnum, dt_hash, &hh_off)) {
            unsigned char hh[8];
            if (sys_pread(fd, hh, 8, (int64_t)hh_off) == 8) {
                uint32_t nchain = le32(hh + 4);
                if (nchain > 0 && nchain < 1000000) {
                    for (uint32_t i = 0; i < nchain; i++) {
                        unsigned char sym[24];
                        if (sys_pread(fd, sym, 24,
                                      (int64_t)(symtab_off + (uint64_t)i * 24)) != 24) {
                            break;
                        }
                        uint32_t st_name = le32(sym + 0);
                        uint16_t st_shndx = le16(sym + 6);
                        uint64_t st_value = le64(sym + 8);
                        if (st_shndx != 0 && st_name < strsz &&
                            cstrcmp(g_strtab + st_name, symbol) == 0) {
                            result = (void *)(base + st_value);
                            break;
                        }
                    }
                }
            }
        }
    }

    sys_close(fd);
    return result;
}

void *sohook_resolve(const char *module, const char *symbol) {
    if (!module || !symbol || !*module || !*symbol) return 0;
    if (!read_maps()) return 0;
    unsigned long base = 0;
    char path[512];
    if (!find_module(module, &base, path, sizeof(path))) return 0;
    return resolve_in_file(path, base, symbol);
}

// --- logging ---------------------------------------------------------------

typedef struct {
    char *p;
    char *end;
} Out;

static void put(Out *o, char c) {
    if (o->p < o->end) *o->p++ = c;
}

static void puts_(Out *o, const char *s) {
    while (*s) put(o, *s++);
}

static void putnum(Out *o, unsigned long long v, unsigned base, int upper, int neg, int zero_pad,
                   int width) {
    char tmp[32];
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v) {
        unsigned d = (unsigned)(v % base);
        tmp[n++] = (char)(d < 10 ? '0' + d : (upper ? 'A' : 'a') + d - 10);
        v /= base;
    }
    if (neg) put(o, '-');
    while (n < width) {
        put(o, zero_pad ? '0' : ' ');
        width--;
    }
    while (n) put(o, tmp[--n]);
}

void sohook_log(const char *fmt, ...) {
    char buf[512];
    Out o = {buf, buf + sizeof(buf) - 1};
    puts_(&o, "sohook: ");

    va_list ap;
    va_start(ap, fmt);
    for (const char *s = fmt; *s; s++) {
        if (*s != '%') {
            put(&o, *s);
            continue;
        }
        s++;
        if (*s == '%') {
            put(&o, '%');
            continue;
        }
        int zero_pad = 0, width = 0;
        while (*s == '0') {
            zero_pad = 1;
            s++;
        }
        while (*s >= '0' && *s <= '9') {
            width = width * 10 + (*s - '0');
            s++;
        }
        int longs = 0;
        while (*s == 'l') {
            longs++;
            s++;
        }
        int neg = 0;
        unsigned long long v = 0;
        switch (*s) {
            case 'd':
            case 'i': {
                long long sv = longs >= 2 ? va_arg(ap, long long)
                            : longs == 1 ? (long long)va_arg(ap, long)
                                         : (long long)va_arg(ap, int);
                if (sv < 0) {
                    neg = 1;
                    v = (unsigned long long)(-(sv + 1)) + 1;
                } else {
                    v = (unsigned long long)sv;
                }
                putnum(&o, v, 10, 0, neg, zero_pad, width);
                break;
            }
            case 'u': {
                v = longs >= 2 ? va_arg(ap, unsigned long long)
                    : longs == 1 ? (unsigned long long)va_arg(ap, unsigned long)
                                 : (unsigned long long)va_arg(ap, unsigned int);
                putnum(&o, v, 10, 0, 0, zero_pad, width);
                break;
            }
            case 'x':
                v = longs >= 2 ? va_arg(ap, unsigned long long)
                    : longs == 1 ? (unsigned long long)va_arg(ap, unsigned long)
                                 : (unsigned long long)va_arg(ap, unsigned int);
                putnum(&o, v, 16, 0, 0, zero_pad, width);
                break;
            case 'X':
                v = longs >= 2 ? va_arg(ap, unsigned long long)
                    : longs == 1 ? (unsigned long long)va_arg(ap, unsigned long)
                                 : (unsigned long long)va_arg(ap, unsigned int);
                putnum(&o, v, 16, 1, 0, zero_pad, width);
                break;
            case 'p': {
                void *pv = va_arg(ap, void *);
                puts_(&o, "0x");
                putnum(&o, (unsigned long long)(uintptr_t)pv, 16, 0, 0, 0, 0);
                break;
            }
            case 's': {
                const char *pv = va_arg(ap, const char *);
                puts_(&o, pv ? pv : "(null)");
                break;
            }
            case 'c':
                put(&o, (char)va_arg(ap, int));
                break;
            case '\0':
                s--;
                break;
            default:
                put(&o, '%');
                put(&o, *s);
                break;
        }
    }
    va_end(ap);
    *o.p = 0;

    if (!g_log_tried) {
        g_log_tried = 1;
        g_log_write = (log_write_t)sohook_resolve("liblog.so", "__android_log_write");
    }
    if (g_log_write) {
        g_log_write(4 /* INFO */, "sohook", buf);
        return;
    }

    put(&o, '\n');
    unsigned long len = (unsigned long)(o.p - buf);
    unsigned long done = 0;
    while (done < len) {
        long n = sys_write(2, buf + done, len - done);
        if (n <= 0) break;
        done += (unsigned long)n;
    }
}

// sohook_self is the first byte of the blob's .text (runtime address via ADR).
// Its link-time address cannot come from a symbol: ADRP/ADD or ADR of a symbol
// yields the runtime address too, so the difference would always be zero. The
// patcher therefore stamps the link-time value into this .data slot after
// linking. The non-zero initial value keeps it out of .bss and lets the
// runtime tell an unstamped blob apart.
extern char sohook_self[] __attribute__((visibility("hidden")));
__attribute__((visibility("hidden"), used)) uint64_t sohook_text_base_slot = 0x534f484f4bull;

uintptr_t sohook_base(void) {
    return (uintptr_t)sohook_self - (uintptr_t)sohook_text_base_slot;
}
