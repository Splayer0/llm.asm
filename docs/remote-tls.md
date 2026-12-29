# Bare-Metal Remote TLS Client (`mbedTLS 3.6.8 LTS`)

This document describes the freestanding x86-64 TLS 1.2 / 1.3 client blob (`build/remote-tls/mbedtls.bin`) built for `00-engine/baremetal/` so `bmnet-remote` can speak HTTPS directly to `https://muxrouter.arthurus36.cloud/v1/chat/completions` without the host-side LAN bridge.

> **Scope note:** This layer provides the compiled freestanding mbedTLS blob, relocatable packer, C runtime shims, hardware entropy (`RDSEED`/`RDRAND`), UEFI RTC time hook (`GetTime`), embedded CA root anchors, and the narrow `remote_tls.h` boundary API. Wiring the record-layer I/O callbacks to `net/tcp_client.inc` and switching `net/remote_engine.inc` off plain HTTP are handled separately; `make bmnet-remote` continues to build the plain-HTTP path unchanged.

---

## 1. Pinned Upstream Version & License

- **Library:** Mbed TLS **3.6.8 LTS** (`mbedtls-3.6.8.tar.bz2`)
- **Upstream URL:** `https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2`
- **Pinned SHA-256:** `bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b`
- **License:** Dual-licensed `Apache-2.0 OR GPL-2.0-or-later`; used in this repository under **Apache-2.0** (`SPDX-License-Identifier: Apache-2.0`):
  > "Mbed TLS files are provided under a dual Apache-2.0 OR GPL-2.0-or-later license. This means that users may choose which of these licenses they take the code under."

---

## 2. Build Steps

### Prerequisites (Void Linux / Debian)

- `gcc`, `binutils` (`ld`, `objdump`, `readelf`), `make`, `python3`, `curl`, `tar`, `bzip2` (no `clang` required).

### Build the relocatable TLS blob

From `00-engine/baremetal/`:

```sh
make remote-tls
```

The target:
1. Downloads `build/remote-tls/mbedtls-3.6.8.tar.bz2` (unless already cached or `MBEDTLS_SRC=/path/to/mbedtls-3.6.8` is set) and verifies its SHA-256 digest.
2. Compiles mbedTLS `library/*.c`, `remote_tls_support.c`, `tls/remote_tls_ca.c`, and `tls/remote_tls.c` with:
   ```sh
   gcc -ffreestanding -fno-builtin -fno-stack-protector -fPIC -mno-sse -mno-red-zone -O2 \
       -ffunction-sections -fdata-sections -fno-asynchronous-unwind-tables -fno-unwind-tables \
       -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 \
       -DMBEDTLS_CONFIG_FILE='"tls/mbedtls_config.h"'
   ```
3. Links with `-nostdlib -static -Wl,--emit-relocs -Wl,--gc-sections -Wl,-e,tls_client_run -Wl,-z,noexecstack -Wl,-z,max-page-size=4096` into `build/remote-tls/mbedtls.elf`.
4. Packs `build/remote-tls/mbedtls.elf` via `tls/tls_blob.py` into `build/remote-tls/mbedtls.bin` (`BMTLS001` 64-byte header + loadable `PT_LOAD` image + `(offset, width)` fixup list). `tls/tls_blob.py` refuses any ELF with `PT_INTERP`, `PT_DYNAMIC`, unsupported relocations, or **any** undefined symbol (`SHN_UNDEF`).

To clean only the TLS objects and blob (keeping the cached tarball):

```sh
make remote-tls-clean
```

---

## 3. Boundary API (`00-engine/baremetal/remote_tls.h`)

All callers interact exclusively through `remote_tls.h` so swapping TLS libraries later requires no changes outside `tls/` and `remote_tls_support.c`:

```c
int           tls_client_init_platform(const tls_client_platform_t *plat);
tls_client_t *tls_client_open(const char *host, uint16_t port);
int           tls_client_write(tls_client_t *handle, const void *buf, size_t len);
int           tls_client_read(tls_client_t *handle, void *buf, size_t len);
void          tls_client_close(tls_client_t *handle);
int           tls_client_last_error(int *mbedtls_err_out);
```

When loaded as a flat relocatable binary (`build/remote-tls/mbedtls.bin`), the loader relocates the blob below 2 GiB (adding `load_addr - link_base` to each 4- or 8-byte fixup) and calls the entry point `tls_client_run(const tls_client_platform_t *plat)`, which initializes the static allocator/hooks and returns a pointer to the static `tls_client_api_t` vtable (`magic = 0x31534C54` `"TLS1"`, `version = 1`).

`tls_client_platform_t` injects:
- `efi_runtime_services`: `EFI_RUNTIME_SERVICES*` pointer (used to invoke `GetTime` at offset `24` via `__attribute__((ms_abi))`).
- `unix_time_cb`: optional SysV wall-clock override for host unit tests (set `NULL` on UEFI).
- `io_send` / `io_recv` / `io_ctx`: caller-supplied TCP transport callbacks (`net/tcp_client.inc` bridge).

---

## 4. Handshake & Verification Flow

1. **Platform setup (`tls_client_init_platform`):** Registers the 256 KiB static `.bss` arena allocator (`mbedtls_platform_set_calloc_free`), the `printf`-free `snprintf` stub, and the UEFI RTC wall-clock hook (`mbedtls_platform_set_time`).
2. **Clock check (`tls_client_open`):** Reads UTC Unix time from UEFI `GetTime` (applying `EFI_TIME.TimeZone` when specified). Fails closed (`TLS_ERR_NO_TIME`) if RTC time is unavailable or `<= 0`.
3. **Hardware entropy (`mbedtls_hardware_poll`):** Queries CPUID leaf 1 ECX bit 30 (`RDRAND`) and leaf 7 subleaf 0 EBX bit 18 (`RDSEED`). Prefers `RDSEED`, falls back to `RDRAND`, and fails closed (`MBEDTLS_ERR_ENTROPY_SOURCE_FAILED` -> `TLS_ERR_NO_ENTROPY`) if neither instruction is present or retries fail — never feeds weak entropy.
4. **CA anchor loading:** Parses the 4 embedded DER root certificates (`tls/remote_tls_ca.c`) with `mbedtls_x509_crt_parse_der_nocopy` (zero copy).
5. **TLS 1.3 / 1.2 handshake:** Configures `MBEDTLS_SSL_VERSION_TLS1_2`..`MBEDTLS_SSL_VERSION_TLS1_3` (preferring TLS 1.3), `MBEDTLS_SSL_VERIFY_REQUIRED`, and SNI (`mbedtls_ssl_set_hostname(host)`), then drives `mbedtls_ssl_handshake()` over `io_send` / `io_recv`. Rejects the connection on any non-zero X.509 verification flag (`TLS_ERR_CERT_VERIFY`).

---

## 5. Embedded CA Anchor Bundle (`tls/remote_tls_ca.c`)

Public Certificate Transparency logs for `*.arthurus36.cloud` show active wildcard certificates issued by Google Trust Services (`CN=WE1`) and Let's Encrypt (`CN=YE1` / `CN=YE2`). Embedding the 4 long-lived root CAs (3,830 bytes total DER, public certificates only, zero secrets) covers both issuers across 90-day leaf/intermediate renewals:

| Symbol | Subject CN | Key / Sig | Valid Until | Role for `*.arthurus36.cloud` |
| --- | --- | --- | --- | --- |
| `ca_gts_root_r4_der` | `GTS Root R4` | ECDSA P-384 / SHA-384 | 2036-06-22 | Anchors Google Trust Services `WE1` ECDSA chain |
| `ca_gts_root_r1_der` | `GTS Root R1` | RSA-4096 / SHA-384 | 2036-06-22 | Anchors Google Trust Services `WR*` RSA backup chain |
| `ca_isrg_root_x1_der` | `ISRG Root X1` | RSA-4096 / SHA-256 | 2035-06-04 | Anchors Let's Encrypt `YE1`/`YE2`/`R*` chains |
| `ca_isrg_root_x2_der` | `ISRG Root X2` | ECDSA P-384 / SHA-384 | 2040-09-17 | Anchors Let's Encrypt `YE1`/`YE2`/`E*` ECDSA chains |

---

## 6. Memory Caps & Footprint

Measured on GCC 12.2 (`-O2 -mno-sse -mno-red-zone -fPIC -ffunction-sections -fdata-sections -Wl,--gc-sections`):

| Metric | Value |
| --- | --- |
| Loadable image (`file_end`) | ~332 KiB |
| Total runtime memory (`mem_end`, incl. `.bss`) | ~610 KiB |
| Packed blob file (`build/remote-tls/mbedtls.bin`) | ~349 KiB |
| Static heap arena (`TLS_ARENA_SIZE` in `.bss`) | 256 KiB |
| TLS record content limits (`IN` / `OUT`) | 16 KiB / 4 KiB |
| Embedded DER CA bundle | 3,830 bytes (4 roots) |
| Concurrent TLS sessions | 1 (`g_ctx` static slot) |

---

## 7. Known Limitations

- **Protocol scope:** Client-only TLS 1.2 and TLS 1.3. No TLS 1.0/1.1, no DTLS, no 0-RTT early data, no TLS 1.2 renegotiation, no session ticket resumption.
- **Cipher & curve scope:** AEAD only (`AES-128-GCM`, `AES-256-GCM`, `ChaCha20-Poly1305`) with `ECDHE` (`X25519`, `secp256r1`, `secp384r1`) and `ECDSA` / `RSA` (PKCS#1 v1.5 + PSS) signatures. No DES/3DES, no CBC, no finite-field DHE.
- **Single-threaded / single slot:** One active `tls_client_t` at a time (`TLS_ERR_BUSY` if re-entered).
- **No CRL / OCSP:** Revocation checking is not performed in the bare-metal guest.

---

## 8. Security Notes

- **UI listener remains plaintext HTTP:** The browser-facing web UI on port `8080` is still unencrypted HTTP authenticated by the per-boot Bearer token (`NET: Bearer <hex>`). Keep port `8080` on a trusted private LAN or localhost QEMU port-forward.
- **API key hygiene:** The upstream `MUXROUTER_API_KEY` must never be compiled into the EFI image, CA bundle, git commits, or serial logs.
- **Hardware RNG requirement:** Systems without CPUID `RDRAND` or `RDSEED` will fail closed (`TLS_ERR_NO_ENTROPY`) rather than degrade to predictable entropy.
- **CA bundle staleness:** The embedded roots are valid until 2035–2040, but if `arthurus36.cloud` migrates to a different CA (e.g., DigiCert or Sectigo), regenerate `tls/remote_tls_ca.c` and rebuild `make remote-tls`.
