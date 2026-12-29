/*
 * remote_tls_support.c - Freestanding runtime support for bare-metal mbedTLS:
 *   1. Minimal C string/memory shims (memcpy, memmove, memset, memcmp, strlen, ...)
 *   2. Fixed static arena calloc/free (wired via mbedtls_platform_set_calloc_free)
 *   3. Hardware entropy hook (mbedtls_hardware_poll) using CPUID-gated RDSEED/RDRAND
 *   4. Wall-clock time hook (UEFI EFI_RUNTIME_SERVICES->GetTime -> Unix time_t)
 *   5. printf-free platform stubs (mbedtls_platform_zeroize, snprintf stub)
 *
 * Zero libc dependencies, zero dynamic OS allocation, zero SSE instructions.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#include "mbedtls/build_info.h"
#include "mbedtls/entropy.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/platform_util.h"

#include "remote_tls.h"

/* ==========================================================================
 * 1. Freestanding memory and string shims
 * ========================================================================== */

void *memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    while (n--) {
        *d++ = *s++;
    }
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d == s || n == 0) {
        return dst;
    }
    if (d < s) {
        while (n--) {
            *d++ = *s++;
        }
    } else {
        d += n;
        s += n;
        while (n--) {
            *--d = *--s;
        }
    }
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint8_t v = (uint8_t)c;
    while (n--) {
        *d++ = v;
    }
    return dst;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *pa = (const uint8_t *)a;
    const uint8_t *pb = (const uint8_t *)b;
    while (n--) {
        if (*pa != *pb) {
            return (int)*pa - (int)*pb;
        }
        pa++;
        pb++;
    }
    return 0;
}

size_t strlen(const char *s)
{
    size_t n = 0;
    while (s[n] != '\0') {
        n++;
    }
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && (*a == *b)) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n-- > 0) {
        if (*a != *b || *a == '\0') {
            return (int)(unsigned char)*a - (int)(unsigned char)*b;
        }
        a++;
        b++;
    }
    return 0;
}

char *strchr(const char *s, int c)
{
    char target = (char)c;
    for (;;) {
        if (*s == target) {
            return (char *)s;
        }
        if (*s == '\0') {
            return NULL;
        }
        s++;
    }
}

char *strstr(const char *haystack, const char *needle)
{
    if (*needle == '\0') {
        return (char *)haystack;
    }
    for (; *haystack != '\0'; haystack++) {
        const char *h = haystack;
        const char *n = needle;
        while (*h != '\0' && *n != '\0' && *h == *n) {
            h++;
            n++;
        }
        if (*n == '\0') {
            return (char *)haystack;
        }
    }
    return NULL;
}

void mbedtls_platform_zeroize(void *buf, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len--) {
        *p++ = 0;
    }
}

/* Minimal printf-free snprintf stub (returns 0 and NUL-terminates). */
int remote_tls_snprintf(char *s, size_t n, const char *fmt, ...)
{
    (void)fmt;
    if (s != NULL && n > 0) {
        s[0] = '\0';
    }
    return 0;
}

/* ==========================================================================
 * 2. Fixed static arena allocator (MBEDTLS_PLATFORM_MEMORY)
 *
 * 256 KiB static arena in .bss with simple first-fit + coalescing free list.
 * Peak mbedTLS 3.6 TLS 1.3 client footprint with 16 KiB RX / 4 KiB TX buffers
 * and RSA-4096 + P-384 cert verification is ~80-120 KiB.
 * ========================================================================== */

#define TLS_ARENA_SIZE  (256u * 1024u)
#define TLS_ALLOC_ALIGN 16u

typedef struct tls_blk {
    size_t          size; /* payload bytes (excluding header) */
    uint32_t        used;
    uint32_t        pad;
    struct tls_blk *next;
} tls_blk_t;

static uint8_t g_tls_arena[TLS_ARENA_SIZE] __attribute__((aligned(16)));
static tls_blk_t *g_tls_head = NULL;

static void tls_arena_init(void)
{
    if (g_tls_head != NULL) {
        return;
    }
    g_tls_head = (tls_blk_t *)g_tls_arena;
    g_tls_head->size = TLS_ARENA_SIZE - sizeof(tls_blk_t);
    g_tls_head->used = 0;
    g_tls_head->pad  = 0;
    g_tls_head->next = NULL;
}

static size_t align_up(size_t n)
{
    return (n + (TLS_ALLOC_ALIGN - 1u)) & ~(size_t)(TLS_ALLOC_ALIGN - 1u);
}

static void *tls_arena_calloc(size_t nmemb, size_t size)
{
    tls_arena_init();

    if (nmemb == 0 || size == 0) {
        nmemb = 1;
        size = 1;
    }
    if (nmemb > (SIZE_MAX / size)) {
        return NULL;
    }
    size_t total = nmemb * size;
    size_t need = align_up(total);
    if (need < total) {
        return NULL;
    }

    for (tls_blk_t *b = g_tls_head; b != NULL; b = b->next) {
        if (b->used || b->size < need) {
            continue;
        }
        /* Split block if remainder can hold a header + at least 16 bytes. */
        if (b->size >= need + sizeof(tls_blk_t) + TLS_ALLOC_ALIGN) {
            uint8_t *raw = (uint8_t *)(b + 1) + need;
            tls_blk_t *rem = (tls_blk_t *)raw;
            rem->size = b->size - need - sizeof(tls_blk_t);
            rem->used = 0;
            rem->pad  = 0;
            rem->next = b->next;
            b->size = need;
            b->next = rem;
        }
        b->used = 1;
        void *ptr = (void *)(b + 1);
        memset(ptr, 0, total);
        return ptr;
    }
    return NULL;
}

static void tls_arena_free(void *ptr)
{
    if (ptr == NULL || g_tls_head == NULL) {
        return;
    }
    uintptr_t p = (uintptr_t)ptr;
    uintptr_t lo = (uintptr_t)g_tls_arena + sizeof(tls_blk_t);
    uintptr_t hi = (uintptr_t)g_tls_arena + TLS_ARENA_SIZE;
    if (p < lo || p >= hi) {
        return;
    }
    tls_blk_t *b = ((tls_blk_t *)ptr) - 1;
    b->used = 0;

    /* Coalesce adjacent free blocks. */
    for (tls_blk_t *cur = g_tls_head; cur != NULL; cur = cur->next) {
        while (!cur->used && cur->next != NULL && !cur->next->used) {
            cur->size += sizeof(tls_blk_t) + cur->next->size;
            cur->next = cur->next->next;
        }
    }
}

void remote_tls_support_init_platform_hooks(void)
{
    tls_arena_init();
    (void)mbedtls_platform_set_calloc_free(tls_arena_calloc, tls_arena_free);
    (void)mbedtls_platform_set_snprintf(remote_tls_snprintf);
}

/* ==========================================================================
 * 3. Hardware entropy hook: CPUID-gated RDSEED / RDRAND
 *
 * Checks:
 *   - CPUID leaf 1 ECX bit 30 (RDRAND)
 *   - CPUID leaf 7 subleaf 0 EBX bit 18 (RDSEED)
 * If neither instruction is present (or hardware retries fail), returns
 * MBEDTLS_ERR_ENTROPY_SOURCE_FAILED — never falls back to weak entropy.
 * ========================================================================== */

static void cpuid_query(uint32_t leaf, uint32_t subleaf,
                        uint32_t *eax, uint32_t *ebx,
                        uint32_t *ecx, uint32_t *edx)
{
    __asm__ __volatile__(
        "cpuid"
        : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
        : "a"(leaf), "c"(subleaf)
    );
}

static int cpu_rng_caps(int *has_rdrand, int *has_rdseed)
{
    uint32_t a, b, c, d;
    cpuid_query(0, 0, &a, &b, &c, &d);
    uint32_t max_leaf = a;

    *has_rdrand = 0;
    *has_rdseed = 0;

    if (max_leaf >= 1u) {
        cpuid_query(1, 0, &a, &b, &c, &d);
        if ((c & (1u << 30)) != 0u) {
            *has_rdrand = 1;
        }
    }
    if (max_leaf >= 7u) {
        cpuid_query(7, 0, &a, &b, &c, &d);
        if ((b & (1u << 18)) != 0u) {
            *has_rdseed = 1;
        }
    }
    return (*has_rdrand || *has_rdseed) ? 1 : 0;
}

static int rdseed64(uint64_t *out)
{
    for (int i = 0; i < 32; i++) {
        uint64_t v = 0;
        unsigned char ok = 0;
        /* rdseed rax; setc ok */
        __asm__ __volatile__(
            ".byte 0x48, 0x0f, 0xc7, 0xf8\n\t"
            "setc %1"
            : "=a"(v), "=qm"(ok)
            :
            : "cc"
        );
        if (ok) {
            *out = v;
            return 1;
        }
    }
    return 0;
}

static int rdrand64(uint64_t *out)
{
    for (int i = 0; i < 16; i++) {
        uint64_t v = 0;
        unsigned char ok = 0;
        /* rdrand rax; setc ok */
        __asm__ __volatile__(
            ".byte 0x48, 0x0f, 0xc7, 0xf0\n\t"
            "setc %1"
            : "=a"(v), "=qm"(ok)
            :
            : "cc"
        );
        if (ok) {
            *out = v;
            return 1;
        }
    }
    return 0;
}

int mbedtls_hardware_poll(void *data, unsigned char *output,
                          size_t len, size_t *olen)
{
    (void)data;
    if (output == NULL || olen == NULL) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    *olen = 0;

    int has_rdrand = 0;
    int has_rdseed = 0;
    if (!cpu_rng_caps(&has_rdrand, &has_rdseed)) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }

    size_t pos = 0;
    while (pos < len) {
        uint64_t word = 0;
        int ok = 0;
        if (has_rdseed) {
            ok = rdseed64(&word);
        }
        if (!ok && has_rdrand) {
            ok = rdrand64(&word);
        }
        if (!ok) {
            mbedtls_platform_zeroize(output, pos);
            *olen = 0;
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        size_t chunk = len - pos;
        if (chunk > sizeof(word)) {
            chunk = sizeof(word);
        }
        memcpy(output + pos, &word, chunk);
        pos += chunk;
    }

    *olen = pos;
    return 0;
}

/* ==========================================================================
 * 4. Wall-clock time hook: UEFI EFI_RUNTIME_SERVICES->GetTime -> Unix time_t
 * ========================================================================== */

typedef struct {
    uint16_t Year;       /* 1900..9999 */
    uint8_t  Month;      /* 1..12 */
    uint8_t  Day;        /* 1..31 */
    uint8_t  Hour;       /* 0..23 */
    uint8_t  Minute;     /* 0..59 */
    uint8_t  Second;     /* 0..59 */
    uint8_t  Pad1;
    uint32_t Nanosecond;
    int16_t  TimeZone;   /* -1440..1440 or 2047 (EFI_UNSPECIFIED_TIMEZONE) */
    uint8_t  Daylight;
    uint8_t  Pad2;
} efi_time_t;

/* EFI_RUNTIME_SERVICES->GetTime sits right after 24-byte EFI_TABLE_HEADER. */
#define EFI_RT_GET_TIME_OFFSET 24u
#define EFI_UNSPECIFIED_TZ     2047

typedef uint64_t (__attribute__((ms_abi)) *efi_get_time_fn)(efi_time_t *time, void *caps);

static void *g_efi_rt = NULL;
static tls_unix_time_fn g_unix_time_cb = NULL;

void remote_tls_support_set_time_source(void *efi_runtime_services,
                                        tls_unix_time_fn unix_time_cb)
{
    g_efi_rt = efi_runtime_services;
    g_unix_time_cb = unix_time_cb;
}

/*
 * Convert Gregorian civil date/time to Unix seconds since 1970-01-01 00:00:00 UTC.
 * Algorithm: Howard Hinnant's days_from_civil (exact leap-year handling).
 */
static int64_t efi_time_to_unix(const efi_time_t *t)
{
    if (t->Year < 1970u || t->Year > 9999u ||
        t->Month < 1u || t->Month > 12u ||
        t->Day < 1u || t->Day > 31u ||
        t->Hour > 23u || t->Minute > 59u || t->Second > 59u) {
        return 0;
    }

    int64_t y = (int64_t)t->Year - (t->Month <= 2u ? 1 : 0);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    int64_t yoe = y - era * 400;
    int64_t m = (int64_t)t->Month;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + (int64_t)t->Day - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = era * 146097 + doe - 719468;

    int64_t sec = days * 86400 +
                  (int64_t)t->Hour * 3600 +
                  (int64_t)t->Minute * 60 +
                  (int64_t)t->Second;

    /* UEFI spec: LocalTime = UTC - TimeZone -> UTC = LocalTime + TimeZone * 60 */
    if (t->TimeZone != EFI_UNSPECIFIED_TZ &&
        t->TimeZone >= -1440 && t->TimeZone <= 1440) {
        sec += (int64_t)t->TimeZone * 60;
    }
    return sec;
}

mbedtls_time_t remote_tls_time(mbedtls_time_t *timer)
{
    int64_t now = 0;

    if (g_unix_time_cb != NULL) {
        now = g_unix_time_cb();
    } else if (g_efi_rt != NULL) {
        const uint8_t *rt_bytes = (const uint8_t *)g_efi_rt;
        efi_get_time_fn get_time = *(const efi_get_time_fn *)(rt_bytes + EFI_RT_GET_TIME_OFFSET);
        if (get_time != NULL) {
            efi_time_t t;
            memset(&t, 0, sizeof(t));
            if (get_time(&t, NULL) == 0u) {
                now = efi_time_to_unix(&t);
            }
        }
    }

    if (timer != NULL) {
        *timer = (mbedtls_time_t)now;
    }
    return (mbedtls_time_t)now;
}

/*
 * mbedTLS X.509 time validation uses mbedtls_platform_gmtime_r() when
 * MBEDTLS_HAVE_TIME_DATE is enabled. Provide a freestanding gmtime_r
 * implementation (Howard Hinnant's civil_from_days) so libc gmtime_r is never needed.
 */
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *tt, struct tm *tm_buf)
{
    if (tt == NULL || tm_buf == NULL) {
        return NULL;
    }
    int64_t sec = (int64_t)*tt;
    if (sec <= 0) {
        return NULL;
    }

    int64_t days = sec / 86400;
    int64_t rem  = sec % 86400;
    if (rem < 0) {
        rem += 86400;
        days -= 1;
    }

    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1;
    int64_t m = mp + (mp < 10 ? 3 : -9);
    y += (m <= 2);

    memset(tm_buf, 0, sizeof(*tm_buf));
    tm_buf->tm_year = (int)(y - 1900);
    tm_buf->tm_mon  = (int)(m - 1);
    tm_buf->tm_mday = (int)d;
    tm_buf->tm_hour = (int)(rem / 3600);
    tm_buf->tm_min  = (int)((rem % 3600) / 60);
    tm_buf->tm_sec  = (int)(rem % 60);
    tm_buf->tm_wday = (int)((days + 4) % 7);
    if (tm_buf->tm_wday < 0) {
        tm_buf->tm_wday += 7;
    }
    tm_buf->tm_yday = (int)doy;
    return tm_buf;
}

mbedtls_ms_time_t mbedtls_ms_time(void)
{
    mbedtls_time_t s = remote_tls_time(NULL);
    return (s > 0) ? ((mbedtls_ms_time_t)s * (mbedtls_ms_time_t)1000) : 0;
}

/* Bare-metal has no fork(); psa_crypto_random.c checks getpid() for fork detection. */
int getpid(void)
{
    return 1;
}

/* Minimal freestanding inet_pton (AF_INET = 2) for X.509 IP-SAN parsing. */
int inet_pton(int af, const char *src, void *dst)
{
    if (af != 2 || src == NULL || dst == NULL) {
        return 0;
    }
    uint8_t out[4];
    const char *p = src;
    for (int i = 0; i < 4; i++) {
        if (*p < '0' || *p > '9') {
            return 0;
        }
        unsigned int val = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9') {
            if (digits > 0 && val == 0) {
                return 0; /* reject leading zeros */
            }
            val = val * 10u + (unsigned int)(*p - '0');
            if (val > 255u) {
                return 0;
            }
            p++;
            digits++;
        }
        out[i] = (uint8_t)val;
        if (i < 3) {
            if (*p != '.') {
                return 0;
            }
            p++;
        }
    }
    if (*p != '\0') {
        return 0;
    }
    memcpy(dst, out, 4);
    return 1;
}

/* Freestanding 128-bit unsigned division for GCC -nostdlib (bignum.c). */
unsigned __int128 __udivti3(unsigned __int128 n, unsigned __int128 d)
{
    if (d == 0) {
        return 0;
    }
    if (n < d) {
        return 0;
    }
    if (d == 1) {
        return n;
    }
    unsigned __int128 q = 0;
    unsigned __int128 r = 0;
    for (int i = 127; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1u);
        if (r >= d) {
            r -= d;
            q |= ((unsigned __int128)1u << i);
        }
    }
    return q;
}
