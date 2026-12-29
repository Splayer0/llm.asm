# llm.asm — TLS Phase Handoff (for a helper agent)

Date: 2026-12-29 (updated: BearSSL -> mbedTLS)
Repo: fork of `alesha-pro/llm.asm` — **Splayer0/llm.asm only, never upstream**.
Branch to build on: `feat/remote-tls` (already exists on the fork; make it from `feat/remote-chat` if missing: `git fetch && git checkout -b feat/remote-tls origin/feat/remote-chat`).

Goal: remove the LAN bridge so the bare-metal guest (`bmnet-remote`) speaks HTTPS directly to `https://muxrouter.arthurus36.cloud/v1/chat/completions` (TLS 1.2 **and/or** TLS 1.3 — mbedTLS supports both; prefer 1.3 where the server negotiates it, fall back to 1.2).

Why mbedTLS: BearSSL has no TLS 1.3 and RFC 8446 work on BearSSL is "planned" with serious blockers (PSS, X.509 validation engine). mbedTLS is the standard embedded TLS 1.2+1.3 stack.

## Deliverables for the helper agent

1. **Build integration** — add to `00-engine/baremetal/Makefile`:
   - A target that compiles mbedTLS (vendored tarball/submodule, pinned version, e.g. 3.x LTS) with a **custom `mbedtls_config.h`** freestanding configuration:
     - TLS client only: no server code, no 3DES/DES, no DHE-RSA (keep ECDHE-ECDSA/RSA + ECDHE-RSA suites as needed by the target endpoint — check what muxrouter actually negotiates with `openssl s_client -connect muxrouter.arthurus36.cloud:443 -servername muxrouter.arthurus36.cloud`).
     - TLS 1.2 and TLS 1.3 enabled; no 0-RTT; no DTLS.
     - Public key crypto: ECDH(P-256, X25519) + ECDSA verify + RSA verify/decrypt as required by the endpoint's cert chain.
     - `MBEDTLS_NO_PLATFORM_ENTROPY` equivalent: no `/dev/urandom`, no syscall entropy; entropy injected by the caller.
     - No stdio/filesystem for the runtime path (file-based cert loading is fine for a *host-side* config tool only, not the guest).
     - `-ffreestanding -fno-builtin -fno-stack-protector -fPIC -mno-sse -mno-red-zone -O2`, gcc on Void.
   - `-nostdlib -static -Wl,--emit-relocs` link, entry e.g. `tls_client_run` → `build/remote-tls/mbedtls.elf`.
   - A `blob.py` packer (pattern: `m3/m3_blob.py`) producing a relocatable blob + fixup list for the flat image. Must refuse any undefined symbols it cannot satisfy.
2. **C shims** (`00-engine/baremetal/remote_tls_support.c`): freestanding `memcpy/memset/memmove/memcmp/strlen` and whatever mbedTLS needs for `MBEDTLS_PLATFORM_MEMORY` or platform hooks (e.g. `printf`-free asserts). Keep it minimal.
3. **Entropy hook**: RDRAND loop (check CPUID leaf 1 ECX bit 30 and leaf 7 EBX bit 18 for RDRAND/RDSEED; if absent, return an error — never silently feed weak entropy). Exposed as an mbedTLS entropy source registered on `mbedtls_entropy_context`, or via `MBEDTLS_ENTROPY_HARDWARE_ALT` with a `mbedtls_hardware_poll()` implementation.
4. **Time hook**: read UEFI RTC (`EFI_TIME` via `GetTime`), convert to seconds-since-epoch, expose as `time_t` (if `MBEDTLS_PLATFORM_TIME_ALT`) or via `mbedtls_x509_time_is_past`/`..._is_future` handling. Certificates must be validated against RTC time, not libc `time()`.
5. **CA anchor bundle**: minimal DER set covering the issuer/chain of `*.arthurus36.cloud` (run `openssl s_client -showcerts` to identify root + intermediates; typically ISRG Root X1 for Let's Encrypt or the actual commercial CA). Convert to C DER arrays; embed as static data. No secrets. Include a short doc comment listing each anchor and which host part it anchors.
6. **Config doc** (`docs/remote-tls.md`): build steps, handshake flow, known limitations (TLS 1.2/1.3 only, no renegotiation, no 0-RTT, limited cipher set), memory caps, security notes (LAN plaintext for the UI on 8080, key never in guest, CA bundle staleness).
7. **Boundary API** (single narrow surface, so a future library swap is cheap):
   - `tls_client_open(host, port) -> handle`
   - `tls_client_write/read`
   - `tls_client_close`
   - documented in `docs/remote-tls.md` and `remote_tls.h`.

## NOT for the helper agent (shaurxs's agent does these)

- Wiring the TLS record layer I/O callbacks to `net/tcp_client.inc` (the TCP state machine is delicate).
- The actual handshake test in QEMU/OVMF (`sg kvm -c 'python3 tests/net_qemu.py ...'`).
- Integrating `remote_engine.inc` to call the `tls_client_*` boundary instead of plain `10.0.2.2:8124` HTTP.
- CA validation failure handling and fallback UX in the web UI.
- Review + merge + push of any bundle.

## Hard rules

- Never push to `alesha-pro/llm.asm`; fork only. Bundle the work as a zip/patch; shaurxs's machine applies, verifies, merges, pushes.
- The API key must NEVER appear in any file, commit, or log — it lives in `MUXROUTER_API_KEY` env only.
- Do not touch the GPU TUI / `os/agent_harness.inc`.
- Keep the plain-HTTP path building (`make bmnet-remote` with `BMNET_REMOTE_TLS=0` or equivalent) until TLS is verified end-to-end.
- No new libc dependencies beyond the shim functions; no dynamic memory from libc (use static arenas or `mbedtls_platform_set_calloc_free` with a fixed arena).
- Everything must compile on Void Linux with gcc (no clang required).
- The blob/fixup tooling must refuse undefined symbols rather than silently produce a broken image.
- Pin the mbedTLS version and quote the license (Apache-2.0) in `docs/remote-tls.md`.
- Report actual compile/link output in the handoff back; do not claim "it builds" without showing it.
