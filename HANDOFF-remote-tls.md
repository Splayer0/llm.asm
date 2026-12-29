# llm.asm — Remote TLS Phase (for helper agents)

Date: 2026-12-29 (updated after bundle verified & merged as b93917f)
Repo: fork of `alesha-pro/llm.asm` — **Splayer0/llm.asm only, never upstream**.
Branch: `feat/remote-tls` (pushed). Base: `feat/remote-chat`.

Goal (phase C): bare-metal guest speaks HTTPS directly to muxrouter — no LAN bridge.

## Done (verified on this host, commit b93917f)

- Freestanding mbedTLS 3.6.8 LTS (pinned, SHA-256 verified) compiled/linked `-nostdlib`.
- `tls/mbedtls_config.h`: TLS 1.2+1.3 client, ECDHE (X25519/P-256/P-384), AES-GCM/ChaCha20-Poly1305, CPUID-gated RDSEED/RDRAND entropy, UEFI RTC time, 256 KiB static arena, no stdio/sockets.
- `tls/tls_blob.py`: packs flat relocatable blob (refuses undefined syms).
- `remote_tls.h/c`: boundary API (`tls_client_init_platform/open/write/read/close/last_error`) + `tls_client_run` vtable entry for the flat loader.
- CA anchor bundle: GTS Root R1/R4, ISRG Root X1/X2 (public roots) — covers live chain arthurus36.cloud ← LE YE1 ← Root YE ← X2 ← X1.
- Verified: blob loads, 1071 fixups applied, ClientHello 312 B with SNI; **live handshake + CA verification against muxrouter PASS over real TCP**.
- Plain targets unaffected.

## NOT done (critical-path, owner: shaurxs's agent)

1. **Wire `io_send`/`io_recv` to `net/tcp_client.inc`** — bridge the mbedTLS BIO callbacks to the SNIP/net TCP client. mbedTLS is non-blocking; its `WANT_READ`/`WANT_WRITE` must map onto the existing TCP poll loop.
2. **Load the blob in the guest** — flat-image fixups applied by the UEFI loader (pattern in `m3/m3_blob.py` / `m5/m3_env.inc`), call `tls_client_run`.
3. **Switch `remote_engine.inc` off plain HTTP** — replace `10.0.2.2:8124` bridge path with `tls_client_*` against `muxrouter.arthurus36.cloud:443`, TLS 1.3 preferred.
4. **QEMU end-to-end** — `tests/net_qemu.py` + remote checker; POST `/v1/chat/completions` returns real muxrouter answer via guest-owned TLS.
5. **Security UX**: cert-verify failure surfaces in UI; keep plain-HTTP fallback until verified.

## Hard rules

- Never push to `alesha-pro/llm.asm`; fork only (`Splayer0/llm.asm`). Review + verify + push is shaurxs's gate; no bundle lands unverified.
- API key never in-tree; lives in `MUXROUTER_API_KEY` env only; bridge `SUBOS_API_KEY`.
- No libc deps beyond the five shims; no SSE in blob; void-gcc only.
- Keep plain-HTTP path building (`make bmnet-remote`) until guest TLS verified.
- Report real compile/link/test output; never claim "done" on build alone.
