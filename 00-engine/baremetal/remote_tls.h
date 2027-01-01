/*
 * remote_tls.h - Narrow boundary API for bare-metal TLS 1.2 / 1.3 client.
 *
 * Isolates the rest of 00-engine/baremetal/ from the underlying TLS library
 * (currently mbedTLS 3.6.8 LTS) so swapping stacks requires no caller changes.
 *
 * Transport wiring (connecting io_send / io_recv to net/tcp_client.inc) is
 * intentionally injected by the caller via tls_client_platform_t.
 */
#ifndef REMOTE_TLS_H
#define REMOTE_TLS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque TLS connection handle (single static slot in bare-metal mode). */
typedef struct tls_client_ctx tls_client_t;

/* Error codes returned by tls_client_* (negative values; 0 or >0 = success). */
enum {
    TLS_OK                  =  0,
    TLS_ERR_INVALID_ARG     = -1,
    TLS_ERR_BUSY            = -2,
    TLS_ERR_NO_ENTROPY      = -3,
    TLS_ERR_NO_TIME         = -4,
    TLS_ERR_CA_INIT         = -5,
    TLS_ERR_CONFIG          = -6,
    TLS_ERR_HANDSHAKE       = -7,
    TLS_ERR_CERT_VERIFY     = -8,
    TLS_ERR_IO              = -9,
    TLS_ERR_WANT_READ       = -10,
    TLS_ERR_WANT_WRITE      = -11,
    TLS_ERR_PEER_CLOSED     = -12,
    TLS_ERR_OOM             = -13,
};

/*
 * Caller-supplied TCP transport callbacks (SysV x86-64 ABI).
 *
 * Return value convention:
 *   > 0                 bytes sent or received
 *   0                   peer closed cleanly (EOF on recv)
 *   TLS_ERR_WANT_READ   non-blocking recv would block
 *   TLS_ERR_WANT_WRITE  non-blocking send would block
 *   < 0 (other)         fatal transport error
 */
typedef int (*tls_io_send_fn)(void *io_ctx, const uint8_t *buf, size_t len);
typedef int (*tls_io_recv_fn)(void *io_ctx, uint8_t *buf, size_t len);

/*
 * Optional SysV wall-clock callback returning UTC Unix seconds since 1970-01-01
 * (or 0 on failure). If NULL, the runtime calls efi_runtime_services->GetTime
 * (UEFI MS x64 ABI, offset 24 in EFI_RUNTIME_SERVICES).
 */
typedef int64_t (*tls_unix_time_fn)(void);

/*
 * Platform wiring provided once before tls_client_open().
 */
typedef struct {
    void            *efi_runtime_services; /* EFI_RUNTIME_SERVICES* (for GetTime) */
    tls_unix_time_fn unix_time_cb;         /* optional override for host/unit tests */
    tls_io_send_fn   io_send;              /* TCP send callback (required) */
    tls_io_recv_fn   io_recv;              /* TCP recv callback (required) */
    void            *io_ctx;               /* opaque context passed to io_send/io_recv */
} tls_client_platform_t;

/*
 * Configure platform hooks (UEFI RuntimeServices / time and TCP I/O callbacks).
 * Must be called before tls_client_open().
 */
int tls_client_init_platform(const tls_client_platform_t *plat);

/*
 * Open a TLS 1.2 / 1.3 client session over an already-connected TCP stream,
 * setting SNI to `host`, verifying the peer certificate chain against the
 * embedded CA anchors and UEFI RTC time, and completing the handshake.
 *
 * `port` is recorded for diagnostics / future hooks (TCP connect is owned by
 * the caller). Returns a non-NULL handle on success, or NULL on failure
 * (call tls_client_last_error() for the specific TLS_ERR_* / mbedTLS code).
 */
tls_client_t *tls_client_open(const char *host, uint16_t port);

/*
 * Write up to `len` plaintext bytes over the TLS session.
 * Returns bytes written (>0), or a negative TLS_ERR_* code.
 */
int tls_client_write(tls_client_t *handle, const void *buf, size_t len);

/*
 * Read up to `len` plaintext bytes from the TLS session.
 * Returns bytes read (>0), 0 on clean TLS close_notify / EOF, or negative TLS_ERR_*.
 */
int tls_client_read(tls_client_t *handle, void *buf, size_t len);

/*
 * Send TLS close_notify (best-effort) and release all session state.
 */
void tls_client_close(tls_client_t *handle);

/*
 * Return the last TLS_ERR_* status and raw mbedTLS error code (if non-NULL).
 */
int tls_client_last_error(int *mbedtls_err_out);

/* Return the description byte of the last fatal alert received (-1 if none);
 * *level_out receives the alert level byte (-1 if none). */
int tls_client_last_alert(int *level_out);

/*
 * Blob entry dispatch table returned by tls_client_run() when loaded as a
 * relocatable flat binary (build/remote-tls/mbedtls.bin).
 */
#define TLS_CLIENT_API_MAGIC   0x31534C54u /* "TLS1" */
#define TLS_CLIENT_API_VERSION 1u

typedef struct {
    uint32_t magic;
    uint32_t version;
    int            (*init_platform)(const tls_client_platform_t *plat);
    tls_client_t * (*open)(const char *host, uint16_t port);
    int            (*write)(tls_client_t *handle, const void *buf, size_t len);
    int            (*read)(tls_client_t *handle, void *buf, size_t len);
    void           (*close)(tls_client_t *handle);
    int            (*last_error)(int *mbedtls_err_out);
    int            (*last_alert)(int *level_out);   /* may be NULL on older blobs */
} tls_client_api_t;

/*
 * ELF entry point for build/remote-tls/mbedtls.elf / mbedtls.bin.
 * If `plat` is non-NULL, calls tls_client_init_platform(plat).
 * Returns a pointer to the static tls_client_api_t dispatch table.
 */
const tls_client_api_t *tls_client_run(const tls_client_platform_t *plat);

#ifdef __cplusplus
}
#endif

#endif /* REMOTE_TLS_H */
