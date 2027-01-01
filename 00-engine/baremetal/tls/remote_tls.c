/*
 * remote_tls.c - Bare-metal TLS 1.2 / 1.3 client boundary implementation
 * backed by mbedTLS 3.6.8 LTS (Apache-2.0).
 *
 * Exposes a single narrow API (remote_tls.h):
 *   - tls_client_init_platform()
 *   - tls_client_open(host, port)
 *   - tls_client_write(handle, buf, len)
 *   - tls_client_read(handle, buf, len)
 *   - tls_client_close(handle)
 *   - tls_client_last_error(&mbedtls_err)
 *   - tls_client_run(plat)  [ELF entry point for flat blob loader]
 *
 * Transport I/O callbacks are injected by the caller; this module does NOT
 * touch net/tcp_client.inc directly.
 */

#include <stddef.h>
#include <stdint.h>

#define MBEDTLS_ALLOW_PRIVATE_ACCESS 1
#include "mbedtls/build_info.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_time.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

#include "remote_tls.h"
#include "remote_tls_ca.h"

/* Internal hooks provided by remote_tls_support.c */
extern void remote_tls_support_init_platform_hooks(void);
extern void remote_tls_support_set_time_source(void *efi_runtime_services,
                                               tls_unix_time_fn unix_time_cb);
extern mbedtls_time_t remote_tls_time(mbedtls_time_t *timer);

struct tls_client_ctx {
    int                      in_use;
    uint16_t                 port;
    mbedtls_ssl_context      ssl;
    mbedtls_ssl_config       conf;
    mbedtls_x509_crt         cacert;
    mbedtls_entropy_context  entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
};

static tls_client_platform_t g_plat;
static int                   g_plat_ready = 0;
static int                   g_psa_ready  = 0;
static struct tls_client_ctx g_ctx;
static int                   g_last_err         = TLS_OK;
static int                   g_last_mbedtls_err = 0;
static int                   g_last_alert_level = -1;
static int                   g_last_alert_desc  = -1;

/* If rc is a fatal-alert error, snapshot the alert level/description bytes
 * from the record that carried them (ssl->in_msg points at the 2-byte alert). */
static void note_alert(const mbedtls_ssl_context *ssl, int rc)
{
    if (rc == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE &&
        ssl->MBEDTLS_PRIVATE(in_msg) != NULL &&
        ssl->MBEDTLS_PRIVATE(in_msglen) >= 2) {
        g_last_alert_level = ssl->MBEDTLS_PRIVATE(in_msg)[0];
        g_last_alert_desc  = ssl->MBEDTLS_PRIVATE(in_msg)[1];
    }
}

static void set_error(int err, int mbed_err)
{
    g_last_err = err;
    g_last_mbedtls_err = mbed_err;
}

static int bio_send(void *ctx, const unsigned char *buf, size_t len)
{
    (void)ctx;
    if (g_plat.io_send == NULL) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    int rc = g_plat.io_send(g_plat.io_ctx, (const uint8_t *)buf, len);
    if (rc == TLS_ERR_WANT_WRITE) {
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    }
    if (rc < 0) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return rc;
}

static int bio_recv(void *ctx, unsigned char *buf, size_t len)
{
    (void)ctx;
    if (g_plat.io_recv == NULL) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    int rc = g_plat.io_recv(g_plat.io_ctx, (uint8_t *)buf, len);
    if (rc == TLS_ERR_WANT_READ) {
        return MBEDTLS_ERR_SSL_WANT_READ;
    }
    if (rc == 0) {
        return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    }
    if (rc < 0) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    return rc;
}

int tls_client_init_platform(const tls_client_platform_t *plat)
{
    if (plat == NULL || plat->io_send == NULL || plat->io_recv == NULL) {
        set_error(TLS_ERR_INVALID_ARG, 0);
        return TLS_ERR_INVALID_ARG;
    }

    remote_tls_support_init_platform_hooks();
    remote_tls_support_set_time_source(plat->efi_runtime_services,
                                       plat->unix_time_cb);
    (void)mbedtls_platform_set_time(remote_tls_time);

    g_plat = *plat;
    g_plat_ready = 1;
    set_error(TLS_OK, 0);
    return TLS_OK;
}

tls_client_t *tls_client_open(const char *host, uint16_t port)
{
    if (!g_plat_ready || host == NULL || host[0] == '\0') {
        set_error(TLS_ERR_INVALID_ARG, 0);
        return NULL;
    }
    if (g_ctx.in_use) {
        set_error(TLS_ERR_BUSY, 0);
        return NULL;
    }

    /* Require valid wall-clock UTC time for X.509 certificate verification. */
    if (remote_tls_time(NULL) <= 0) {
        set_error(TLS_ERR_NO_TIME, 0);
        return NULL;
    }

    if (!g_psa_ready) {
        psa_status_t st = psa_crypto_init();
        if (st != PSA_SUCCESS) {
            set_error(TLS_ERR_CONFIG, (int)st);
            return NULL;
        }
        g_psa_ready = 1;
    }

    mbedtls_ssl_init(&g_ctx.ssl);
    mbedtls_ssl_config_init(&g_ctx.conf);
    mbedtls_x509_crt_init(&g_ctx.cacert);
    mbedtls_entropy_init(&g_ctx.entropy);
    mbedtls_ctr_drbg_init(&g_ctx.ctr_drbg);
    g_ctx.in_use = 1;
    g_ctx.port = port;
    g_last_alert_level = -1;
    g_last_alert_desc = -1;

    /* Seed CTR-DRBG strictly from hardware entropy (CPUID-verified RDSEED/RDRAND). */
    static const unsigned char pers[] = "llm.asm-remote-tls";
    int rc = mbedtls_ctr_drbg_seed(&g_ctx.ctr_drbg,
                                   mbedtls_entropy_func,
                                   &g_ctx.entropy,
                                   pers, sizeof(pers) - 1u);
    if (rc != 0) {
        set_error(TLS_ERR_NO_ENTROPY, rc);
        goto fail;
    }

    /* Parse embedded DER CA root anchors (public roots only). */
    for (size_t i = 0; i < remote_tls_ca_anchor_count; i++) {
        rc = mbedtls_x509_crt_parse_der_nocopy(&g_ctx.cacert,
                                               remote_tls_ca_anchors[i].der,
                                               remote_tls_ca_anchors[i].der_len);
        if (rc != 0) {
            set_error(TLS_ERR_CA_INIT, rc);
            goto fail;
        }
    }

    rc = mbedtls_ssl_config_defaults(&g_ctx.conf,
                                     MBEDTLS_SSL_IS_CLIENT,
                                     MBEDTLS_SSL_TRANSPORT_STREAM,
                                     MBEDTLS_SSL_PRESET_DEFAULT);
    if (rc != 0) {
        set_error(TLS_ERR_CONFIG, rc);
        goto fail;
    }

    /* Allow TLS 1.2 and TLS 1.3; mbedTLS prefers 1.3 when negotiated by peer. */
    mbedtls_ssl_conf_min_tls_version(&g_ctx.conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&g_ctx.conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_authmode(&g_ctx.conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&g_ctx.conf, &g_ctx.cacert, NULL);
    mbedtls_ssl_conf_rng(&g_ctx.conf, mbedtls_ctr_drbg_random, &g_ctx.ctr_drbg);

    rc = mbedtls_ssl_setup(&g_ctx.ssl, &g_ctx.conf);
    if (rc != 0) {
        set_error(TLS_ERR_CONFIG, rc);
        goto fail;
    }

    rc = mbedtls_ssl_set_hostname(&g_ctx.ssl, host);
    if (rc != 0) {
        set_error(TLS_ERR_CONFIG, rc);
        goto fail;
    }

    mbedtls_ssl_set_bio(&g_ctx.ssl, &g_ctx, bio_send, bio_recv, NULL);

    /* Drive TLS handshake to completion. */
    while ((rc = mbedtls_ssl_handshake(&g_ctx.ssl)) != 0) {
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        note_alert(&g_ctx.ssl, rc);
        if (rc == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            set_error(TLS_ERR_CERT_VERIFY, rc);
        } else {
            set_error(TLS_ERR_HANDSHAKE, rc);
        }
        goto fail;
    }

    uint32_t verify_flags = mbedtls_ssl_get_verify_result(&g_ctx.ssl);
    if (verify_flags != 0u) {
        set_error(TLS_ERR_CERT_VERIFY, (int)verify_flags);
        goto fail;
    }

    set_error(TLS_OK, 0);
    return &g_ctx;

fail:
    tls_client_close(&g_ctx);
    return NULL;
}

int tls_client_write(tls_client_t *handle, const void *buf, size_t len)
{
    if (handle != &g_ctx || !g_ctx.in_use || (buf == NULL && len > 0)) {
        set_error(TLS_ERR_INVALID_ARG, 0);
        return TLS_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return 0;
    }

    const unsigned char *p = (const unsigned char *)buf;
    size_t sent = 0;
    while (sent < len) {
        int rc = mbedtls_ssl_write(&g_ctx.ssl, p + sent, len - sent);
        if (rc > 0) {
            sent += (size_t)rc;
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            set_error(TLS_ERR_PEER_CLOSED, rc);
            return sent > 0 ? (int)sent : TLS_ERR_PEER_CLOSED;
        }
        note_alert(&g_ctx.ssl, rc);
        set_error(TLS_ERR_IO, rc);
        return TLS_ERR_IO;
    }
    set_error(TLS_OK, 0);
    return (int)sent;
}

int tls_client_read(tls_client_t *handle, void *buf, size_t len)
{
    if (handle != &g_ctx || !g_ctx.in_use || (buf == NULL && len > 0)) {
        set_error(TLS_ERR_INVALID_ARG, 0);
        return TLS_ERR_INVALID_ARG;
    }
    if (len == 0) {
        return 0;
    }

    for (;;) {
        int rc = mbedtls_ssl_read(&g_ctx.ssl, (unsigned char *)buf, len);
        if (rc > 0) {
            set_error(TLS_OK, 0);
            return rc;
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
            continue;
        }
        if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            set_error(TLS_OK, 0);
            return 0;
        }
        note_alert(&g_ctx.ssl, rc);
        set_error(TLS_ERR_IO, rc);
        return TLS_ERR_IO;
    }
}

void tls_client_close(tls_client_t *handle)
{
    if (handle != &g_ctx || !g_ctx.in_use) {
        return;
    }
    (void)mbedtls_ssl_close_notify(&g_ctx.ssl);
    mbedtls_ssl_free(&g_ctx.ssl);
    mbedtls_ssl_config_free(&g_ctx.conf);
    mbedtls_x509_crt_free(&g_ctx.cacert);
    mbedtls_ctr_drbg_free(&g_ctx.ctr_drbg);
    mbedtls_entropy_free(&g_ctx.entropy);
    g_ctx.in_use = 0;
}

int tls_client_last_alert(int *level_out)
{
    if (level_out != NULL) {
        *level_out = g_last_alert_level;
    }
    return g_last_alert_desc;
}

int tls_client_last_error(int *mbedtls_err_out)
{
    if (mbedtls_err_out != NULL) {
        *mbedtls_err_out = g_last_mbedtls_err;
    }
    return g_last_err;
}

static const tls_client_api_t g_tls_api = {
    TLS_CLIENT_API_MAGIC,
    TLS_CLIENT_API_VERSION,
    tls_client_init_platform,
    tls_client_open,
    tls_client_write,
    tls_client_read,
    tls_client_close,
    tls_client_last_error,
    tls_client_last_alert,
};

const tls_client_api_t *tls_client_run(const tls_client_platform_t *plat)
{
    remote_tls_support_init_platform_hooks();
    if (plat != NULL) {
        if (tls_client_init_platform(plat) != TLS_OK) {
            return NULL;
        }
    }
    return &g_tls_api;
}
