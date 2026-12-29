# llm.asm — TLS Phase Handoff (for a helper agent)

Date: 2026-12-29
Repo: fork of `alesha-pro/llm.asm` — **Splayer0/llm.asm only, never upstream**.
Branch to build on: `feat/remote-tls` (already exists locally on shaurxs's machine; make it from `feat/remote-chat` if missing: `git fetch && git checkout -b feat/remote-tls origin/feat/remote-chat`).

Goal: remove the LAN bridge so the bare-metal guest (`bmnet-remote`) speaks HTTPS directly to `https://muxrouter.arthurus36.cloud/v1/chat/completions` (TLS 1.2, BearSSL).

## Deliverables for the helper agent

1. **Build integration** — add to `00-engine/baremetal/Makefile`:
   - A target that compiles BearSSL (vendored tarball or submodule) with
     `-std=c11 -ffreestanding -fno-builtin -fno-stack-protector -fPIC -mno-sse -mno-red-zone -O2`
     (skip `src/rand/sysrng.c`; `-DBR_USE_UNIX_TIME=0`).
   - `-nostdlib -static -Wl,--emit-relocs` link with `br_tls_client_init` as entry → `build/remote-tls/bearssl.elf`.
   - A `brblob.py` packer (pattern: `m3/m3_blob.py`) producing a position-independent blob + relocation fixup list for the flat image.
2. **C shims** (`00-engine/baremetal/remote_tls_support.c`): freestanding `memcpy/memset/memmove/memcmp/strlen`, `br_prng_seeder_system` returning 0 (we inject entropy), nothing else.
3. **RTC time hook**: read UEFI RTC (`EFI_TIME` from `GetTime`), expose seconds-since-epoch for `br_x509_minimal_set_time()`.
4. **Entropy hook**: RDRAND loop (check CPUID bit; if absent, return error — do not fall back to weak/no entropy silently).
5. **CA anchor bundle**: pick a minimal CA set that covers `*.arthurus36.cloud` (probably ISRG Root X1 + Let's Encrypt intermediates, or the actual issuer found via `openssl s_client -connect muxrouter.arthurus36.cloud:443 -servername muxrouter.arthurus36.cloud`), convert to DER headers as a C array. No secrets.
6. **Docs**: `docs/remote-tls.md` — how to build, what the handshake flow is, known limitations (TLS 1.2 only, no renegotiation), security notes.

## NOT for the helper agent (shaurxs's agent does these)

- Wiring the TLS record layer to `net/tcp_client.inc` (the TCP state machine is delicate).
- The actual handshake test in QEMU/OVMF (`sg kvm -c 'python3 tests/net_qemu.py ...'`).
- Integrating `remote_engine.inc` to call `br_tls_connect()` instead of plain `10.0.2.2:8124` HTTP.
- CA validation failure handling and fallback UX.
- Review + merge + push of any bundle.

## Hard rules

- Never push to `alesha-pro/llm.asm`; fork only. shaurxs's machine applies, verifies, pushes.
- The API key must NEVER appear in any file, commit, or log — it lives in `MUXROUTER_API_KEY` env only.
- Do not touch the GPU TUI / `os/agent_harness.inc`.
- Keep the plain-HTTP path building (`make bmnet-remote` with `BMNET_REMOTE_TLS=0` or equivalent) until TLS is verified end-to-end.
- No new libc dependencies beyond the five shim functions.
- Everything must compile on Void Linux with gcc (no clang required).
- The blob/fixup tooling must refuse undefined symbols rather than silently produce a broken image.
