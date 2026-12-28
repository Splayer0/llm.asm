# Bare-Metal x86-64 TLS Feasibility Study

**Status:** Research only (no TLS code written)  
**Target:** `00-engine/baremetal/` (`bmnet-remote`, flat PE32+ UEFI x86-64 NASM application)  
**Upstream reference:** `muxrouter` (supports TLS 1.2 and TLS 1.3)

---

## 1. Problem Statement

Today, `bmnet-remote` speaks plain HTTP over its custom NASM TCP client (`net/tcp_client.inc`) to `tools/lan_bridge.py`, which handles TLS and holds the upstream API key on a host machine. Eliminating the LAN bridge would require an in-guest TLS client inside the bare-metal UEFI x86-64 image.

Any candidate TLS stack must operate under the constraints of `00-engine/baremetal/`:

1. **Flat PE32+ EFI binary assembled by NASM** (`-f bin`), currently ~38 KiB. There is no C runtime (`libc`), no dynamic linker, no POSIX sockets, and no heap allocator (`malloc`/`free`) unless we supply one.
2. **Custom single-connection polling TCP stack** (`tcpc_connect`, `tcpc_send` with 1460-byte chunks, `tcpc_pump` / `remote_consume` callbacks). The TLS layer must decouple I/O from sockets (memory/callback BIO or state-machine engine).
3. **Entropy source:** x86-64 `RDRAND`/`RDSEED` (with UEFI `EFI_RNG_PROTOCOL` fallback on older CPUs).
4. **Certificate validation & clock:** X.509 expiration checks require wall-clock UTC time (available from UEFI `RuntimeServices->GetTime` while in boot services) plus either a root CA trust store (~150–250 KiB compressed/DER) or explicit SPKI/leaf pinning.
5. **API key storage:** Removing the bridge means the bare-metal image (or interactive console/web UI) would need to hold or receive the upstream Bearer token, changing the threat model compared to keeping secrets off the appliance.

---

## 2. Candidate TLS Stacks

| Stack | Max TLS | Footprint (code + RAM per conn) | Heap (`malloc`) | I/O Model | Bare-Metal Feasibility |
| --- | --- | --- | --- | --- | --- |
| **BearSSL** | TLS 1.2 | ~40–65 KiB `.text` (ECDHE-ECDSA/RSA + AES-GCM/ChaCha20), ~35 KiB fixed I/O buffer | **Zero** (caller-supplied static structs) | Pure non-blocking state machine (`br_ssl_engine_*`) | **High** — best fit for bare-metal polling loop |
| **mbedTLS 3.x** | TLS 1.2 + 1.3 | ~150–250 KiB `.text` (minimal client config + PSA Crypto), ~40–64 KiB RAM | Uses `calloc`/`free` (pluggable static pool via `mbedtls_platform_set_calloc_free`) | Callback BIO (`mbedtls_ssl_set_bio`) | **Medium** — viable if TLS 1.3 is mandatory, heavier build/glue |
| **wolfSSL** | TLS 1.2 + 1.3 | ~60–110 KiB `.text` (stripped client), ~36 KiB RAM | Pluggable static memory (`WOLFSSL_STATIC_MEMORY`) | Callback BIO | **Medium** — GPLv2 / commercial licensing friction |
| **s2n-tls** | TLS 1.2 + 1.3 | Large (requires OpenSSL / AWS-LC libcrypto) | Heavy heap + POSIX/pthreads assumptions | POSIX fd / custom I/O | **Unsuitable** — far too tied to OS + libcrypto |
| **Pure NASM TLS 1.3** | TLS 1.3 | Smallest (~15–25 KiB) | Zero | Direct | **Low / High risk** — X25519 + ChaCha20-Poly1305 + SHA-256 + HKDF + X.509/ASN.1 + constant-time audit burden |

---

## 3. Deep Dive on Primary Candidates

### BearSSL (Best fit if TLS 1.2 is acceptable)

- **Protocol support:** TLS 1.0–1.2 (no TLS 1.3). Confirmed compatible with `muxrouter`, which negotiates both TLS 1.2 and TLS 1.3.
- **Zero-allocation design:** Every context (`br_ssl_client_context`, `br_x509_minimal_context`, I/O buffer `BR_SSL_BUFSIZE_BIDI` = ~33 KiB, or mono-directional ~17 KiB for request-then-response HTTP) lives directly in `.bss`.
- **State-machine engine:** `br_ssl_engine_current_state()` tells our polling loop whether to feed RX bytes from `remote_consume`, drain TX bytes into `tcpc_send`, or read decrypted application data — matching `tcpc_pump` with zero threading or blocking assumptions.
- **Constant-time crypto:** Built-in constant-time AES (`aes_ct64`), ChaCha20-Poly1305, P-256/Curve25519, RSA, and SHA-256/384 with zero `libc` dependencies (only `memcpy`/`memmove`/`memset`/`strlen`, which are ~40 lines of NASM).
- **Main trade-off:** No TLS 1.3 (if an upstream ever drops TLS 1.2, BearSSL cannot connect), and BearSSL upstream development has been quiet since 2021.

### mbedTLS 3.x (Best fit if TLS 1.3 is required)

- **Protocol support:** Full TLS 1.2 and TLS 1.3 (via PSA Crypto).
- **Bare-metal path:** Supports `MBEDTLS_NO_PLATFORM_ENTROPY` + custom `mbedtls_hardware_poll` (`RDRAND`), `MBEDTLS_PLATFORM_MEMORY` (static arena allocator), and custom send/recv callbacks.
- **Main trade-off:** Noticeably larger binary (150–250 KiB even heavily pruned), more complex CMake/header configuration, and requires a real (even if arena-backed) `calloc`/`free` shim.

### s2n-tls (Unsuitable)

- Depends on an external libcrypto (`AWS-LC`, `OpenSSL`, or `BoringSSL`), POSIX file descriptors/locking, `mlock`/`madvise` assumptions, and dynamic allocation. Porting it to a no-libc UEFI NASM environment is impractical.

---

## 4. Integration Mechanics with `bmnet.asm`

Because `bmnet.asm` is assembled directly to a flat PE32+ binary (`nasm -f bin`), linking C code (BearSSL or mbedTLS) requires changing the build pipeline slightly:

1. **Object linking:** Switch `bmnet` from `-f bin` to ELF64 (`nasm -f elf64`) or COFF/PE (`nasm -f win64`) + `lld-link` / `x86_64-w64-mingw32-ld` producing a PE32+ EFI subsystem-10 binary, **or** compile BearSSL as a freestanding position-independent flat blob with a small jump table. Using `clang -target x86_64-unknown-windows -ffreestanding -fno-stack-protector` + `lld-link /subsystem:efi_application` is the cleanest path.
2. **ABI boundary:** UEFI and `-target x86_64-unknown-windows` use the MS x64 ABI (`rcx, rdx, r8, r9`, 32-byte shadow space); `bmnet.asm` internal helpers use SysV (`rdi, rsi, rdx, rcx`). A thin wrapper (mirroring `efi_call`) bridges the two.
3. **Trust anchors:** Embedding Mozilla's full CA bundle adds ~200 KiB. For a single configured upstream (`muxrouter`), embedding 1–2 pinned root/intermediate CA certificates (or SPKI hashes) keeps the trust store under 2 KiB and avoids ASN.1 trust-store bloat.

---

## 5. Recommendation

1. **Short term (current):** Keep `tools/lan_bridge.py`. It keeps the bare-metal image pure NASM (~38 KiB), supports TLS 1.3 via Python/OpenSSL with OS CA rotation, and keeps the upstream API key completely off the bare-metal machine.
2. **If on-box TLS becomes a hard requirement:** Integrate **BearSSL** (TLS 1.2, static `.bss` buffers, pinned root CA, `RDRAND` + UEFI `GetTime`) via a freestanding Clang + `lld-link` PE32+ build target (`bmnet-tls`), keeping `bmnet` and `bmnet-remote` pure `-f bin` NASM. Revisit **mbedTLS 3.x** only if the target upstream disables TLS 1.2.
