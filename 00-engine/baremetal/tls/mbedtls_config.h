/*
 * mbedtls_config.h - Freestanding bare-metal x86-64 TLS 1.2 + TLS 1.3 client
 * configuration for mbedTLS 3.6.8 LTS (Apache-2.0).
 *
 * Profile:
 *   - TLS client only (no server, no DTLS, no 0-RTT, no renegotiation)
 *   - TLS 1.2 and TLS 1.3 (prefer 1.3, fall back to 1.2)
 *   - Ciphers: AES-128/256-GCM, ChaCha20-Poly1305 (no 3DES/DES, no CBC, no DHE)
 *   - Key exchange: X25519, secp256r1 (P-256), secp384r1 (P-384)
 *   - Signatures: ECDSA (P-256/P-384), RSA PKCS#1 v1.5 and v2.1 (PSS)
 *   - Entropy: hardware-only via mbedtls_hardware_poll (RDRAND/RDSEED); no OS entropy
 *   - Time: UEFI GetTime via MBEDTLS_PLATFORM_TIME_ALT
 *   - Memory: fixed static arena via MBEDTLS_PLATFORM_MEMORY
 *   - Zero stdio / filesystem / POSIX socket dependencies
 */
#ifndef REMOTE_TLS_MBEDTLS_CONFIG_H
#define REMOTE_TLS_MBEDTLS_CONFIG_H

/* --- Platform / freestanding OS abstraction --- */
#define MBEDTLS_PLATFORM_C
#define MBEDTLS_PLATFORM_MEMORY
#define MBEDTLS_PLATFORM_NO_STD_FUNCTIONS
#define MBEDTLS_PLATFORM_ZEROIZE_ALT
#define MBEDTLS_PLATFORM_TIME_ALT
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#define MBEDTLS_PLATFORM_GMTIME_R_ALT
#define MBEDTLS_HAVE_ASM
#define MBEDTLS_PLATFORM_SNPRINTF_ALT
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE

/* Entropy: no /dev/urandom, no OS syscalls; strictly CPUID-verified RDRAND/RDSEED */
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C

/* --- PSA Crypto (required by mbedTLS 3.6 TLS 1.3) --- */
#define MBEDTLS_PSA_CRYPTO_C
#define MBEDTLS_PSA_CRYPTO_CLIENT
#define MBEDTLS_PSA_CRYPTO_CONFIG
#define MBEDTLS_USE_PSA_CRYPTO

/* --- TLS protocol versions & client role --- */
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_PROTO_TLS1_3
#define MBEDTLS_SSL_KEEP_PEER_CERTIFICATE
#define MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#define MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_ENCRYPT_THEN_MAC
#define MBEDTLS_SSL_ALPN
#define MBEDTLS_SSL_MAX_FRAGMENT_LENGTH

/* Record I/O buffer size: 16 KiB in, 4 KiB out (sufficient for HTTP POST) */
#define MBEDTLS_SSL_IN_CONTENT_LEN   16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN  4096

/* --- Key exchange & cipher suites (no DES/3DES, no DHE, no static RSA kex) --- */
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED

#define MBEDTLS_CIPHER_C
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C

/* --- Hashes & KDF --- */
#define MBEDTLS_MD_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_HKDF_C

/* --- Public-key crypto (X25519 + P-256 + P-384 + ECDSA + RSA verify) --- */
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_ECP_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_OID_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C

/* --- X.509 certificate verification (DER only; no PEM/Base64 needed) --- */
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C

/* --- Explicitly omit unused / unsafe / OS-dependent features --- */
/* No MBEDTLS_SSL_SRV_C (client only) */
/* No MBEDTLS_SSL_PROTO_DTLS */
/* No MBEDTLS_SSL_EARLY_DATA (no 0-RTT) */
/* No MBEDTLS_SSL_RENEGOTIATION */
/* No MBEDTLS_NET_C (no POSIX sockets) */
/* No MBEDTLS_FS_IO (no filesystem/stdio) */
/* No MBEDTLS_DES_C / MBEDTLS_3DES / MBEDTLS_DHM_C */
/* No MBEDTLS_DEBUG_C / MBEDTLS_ERROR_C (printf-free) */
/* No MBEDTLS_AESNI_C / MBEDTLS_AESCE_C (-mno-sse build) */

/* --- PSA Crypto algorithm configuration (mirrors above) --- */
#define PSA_WANT_ALG_SHA_256                    1
#define PSA_WANT_ALG_SHA_384                    1
#define PSA_WANT_ALG_SHA_512                    1
#define PSA_WANT_ALG_HMAC                       1
#define PSA_WANT_ALG_HKDF                       1
#define PSA_WANT_ALG_HKDF_EXTRACT               1
#define PSA_WANT_ALG_HKDF_EXPAND                1
#define PSA_WANT_ALG_TLS12_PRF                  1
#define PSA_WANT_ALG_TLS12_PSK_TO_MS            1
#define PSA_WANT_ALG_GCM                        1
#define PSA_WANT_ALG_CHACHA20_POLY1305          1
#define PSA_WANT_ALG_ECDH                       1
#define PSA_WANT_ALG_ECDSA                      1
#define PSA_WANT_ALG_RSA_PKCS1V15_SIGN          1
#define PSA_WANT_ALG_RSA_PSS                    1
#define PSA_WANT_KEY_TYPE_AES                   1
#define PSA_WANT_KEY_TYPE_CHACHA20              1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_BASIC    1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_IMPORT   1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_EXPORT   1
#define PSA_WANT_KEY_TYPE_ECC_KEY_PAIR_GENERATE 1
#define PSA_WANT_KEY_TYPE_ECC_PUBLIC_KEY        1
#define PSA_WANT_KEY_TYPE_RSA_PUBLIC_KEY        1
#define PSA_WANT_ECC_SECP_R1_256                1
#define PSA_WANT_ECC_SECP_R1_384                1
#define PSA_WANT_ECC_MONTGOMERY_255             1

#endif /* REMOTE_TLS_MBEDTLS_CONFIG_H */
