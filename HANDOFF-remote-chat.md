# llm.asm — Remote Chat Mode Handoff

Date: 2026-12-27

## Setup (do this first)

1. Clone the fork (NOT upstream):
   `git clone https://github.com/Splayer0/llm.asm.git && cd llm.asm`
2. Check out the branch with the remote-chat work:
   `git checkout feat/remote-chat`
   (everything — remote engine, docs handoff, tests — is committed and pushed)
3. Do not `git push` without shaurxs's go-ahead.

Repo: fork of `alesha-pro/llm.asm` — **never push to upstream**; fork only: `Splayer0/llm.asm`.
Branch: `feat/remote-chat` (committed and pushed to the fork)
Base: `feat/baremetal-tcp` (fork, already pushed) — carries `tools/lan_bridge.py` and the nettest work.

## Goal
Bare-metal chat against an OpenAI-compatible HTTPS endpoint (muxrouter, model `qwen4-35b-a3b`) with a UI.

Architecture (phase A — web UI, chosen; phase B — GPU TUI, deferred to real hardware):

```
browser -> POST /v1/chat/completions -> bare-metal web server (bmnet)
                                       -> remote engine (net/remote_engine.inc)
                                       -> plain HTTP (slirp 10.0.2.2)
                                       -> LAN bridge (tools/lan_bridge.py, HTTPS + API key)
                                       -> muxrouter
```

SSE/non-stream responses flow back out through the existing `HREQ_STREAM_CB` so the embedded web UI works unchanged.

## What exists today (committed on `feat/remote-chat`, pushed to fork)

- `00-engine/baremetal/net/remote_engine.inc` — the remote engine (request builder, HTTP POST to bridge, response parser, SSE emission). **Contains a bug (see below).**
- `00-engine/baremetal/net/remote_data.inc` — strings; `net/remote_bss.inc` — buffers + tcpc_* client state.
- `00-engine/baremetal/bmnet.asm` — `%ifdef BMNET_REMOTE` wires `NET_TCP_CLIENT`, includes, `remote_generate_fn` (replacing mock), `k_serving` banner.
- `00-engine/baremetal/Makefile` — `make bmnet-remote` / `bmnet-remote-test` targets.
- `00-engine/baremetal/tests/bmnet_remote_check.py` — host-side checker (health/UI/chat 400 vs upstream answer).
- `tools/lan_bridge.py` — LAN bridge; patched to substitute `llm.asm`/`test-model` placeholder model with `SUBOS_MODEL` (muxrouter rejects unknown ids like `llm.asm`). Bridge listens on `0.0.0.0:8124`, expects env `MUXROUTER_API_KEY`.
- `boot.iso`/`esp.img` built (`build/bmnet-remote/`); `boot.img` GPT is FAILED/empty, ignore it (ISO path is the test path).

## Current bug — #UD (invalid opcode) during POST

QEMU (OVMF, e1000 ROMs) boots fine: DHCP OK (10.0.2.15), `/health` 200, `/` serves UI, `http_reqs` increments.
On `POST /v1/chat/completions` the guest dies:

```
!!!! X64 Exception Type - 06(#UD - Invalid Opcode) ...
RIP  - 000000007FB8A0EF  (ImageBase 0x7FB79000 -> offset 0x170EF, beyond any section/file)
```

RIP beyond the image ⇒ jumped/returned to garbage (uninitialized pointer or corrupted stack), not a bad instruction byte.
`http_handle_chat` → `remote_generate_fn` → `remote_post` → `tcpc_connect`/`tcpc_send`/`tcpc_pump`/`remote_emit_answer` path is the suspect chain.
Note: the "stale ISO" theory was disproved — the ISO contains the current code. Debug, don't rebuild.

Debug plan:
1. Add serial prints (`say` / `emit`) at each stage of `remote_generate_fn`/`remote_post` to find the crashing call.
2. Verify `tcpc_connect` is called with consumer in `rdx` and `tcpc_place`/`tcpc_skip` set correctly (remote_place expects `rdi=stream offset, rsi=data, edx=len`).
3. Check `utf8_fit_prefix` is only called on valid pointers; check callback `r12` (HREQ_STREAM_CB fn) setup.
4. If stuck: fall back to building a **minimal remote engine** (blocking, non-stream upstream, single fixed emission path) and grow from there.

Run the test:
```
cd ~/Projects/llm.asm/00-engine/baremetal
python3 tests/net_qemu.py build/bmnet-remote/boot.iso build/bmnet-remote/qemu.log \
    --nic e1000 --rom --fwd 18080 --on "Serving on port 8080" \
    --run "python3 tests/bmnet_remote_check.py http://127.0.0.1:18080 --log build/bmnet-remote/qemu.log" \
    --send q --until "ResetSystem(cold)" --timeout 240
```
(needs KVM: `sg kvm -c '...'`)

## Tasks for the handoff agent (safe, verifiable)

1. **Debug the #UD** (see plan above). Success = `bmnet_remote_check.py` POSTs and gets a non-mock, non-empty answer.
2. **Rewrite the README** (`00-engine/baremetal/README.md`) — add/update the remote-engine section: what it is (LAN-bridge architecture), bridge setup (`SUBOS_ENDPOINT`, `SUBOS_MODEL`, `SUBOS_API_KEY`/`MUXROUTER_API_KEY` env vars), build flag (`make bmnet-remote`), boot behavior, `NET: Bearer <hex>` from the boot log, firewall (host port 8124 open to the bare-metal host; 8080 plaintext HTTP on the LAN), security warnings (API key never leaves the host; plaintext HTTP only on a trusted LAN; change/rotate the boot token), and known limitations (synchronous inference, caps, interrupts).
3. **Docs**: `docs/remote-chat.md` (create it) — full walkthrough: prerequisites (Void packages mtools/xorriso/OVMF), bridge launch, QEMU boot test commands, expected serial output, troubleshooting (#UD, no DHCP, connection refused), and how to point it at a different OpenAI-compatible endpoint (change SUBOS_ENDPOINT/SUBOS_MODEL).
4. **Web UI copy**: embedded UI (net/web_ui.inc) says "Ask bare-metal llm.asm on RTX 3090..." — wrong for remote mode; make the string mode-aware or generic.
5. **Test polish**: `bmnet_remote_check.py` — increase POST timeout handling, accept `reasoning_content` fallback as pass.
6. **TLS writeup (research only)**: survey TLS 1.2/1.3-capable stacks for bare-metal x86-64 NASM (BearSSL — TLS 1.2 max, small footprint; mbedTLS — bigger; s2n unsuitable). muxrouter supports TLS 1.2 + 1.3. Deliver a short feasibility doc in this repo or scratch. **Do not write TLS code yet.**

## Hard rules

- Never push to `alesha-pro/llm.asm`. Fork is `Splayer0/llm.asm`. Never commit secrets — the API key lives in the environment only (`MUXROUTER_API_KEY`), redact it everywhere.
- The GPU TUI path (`os/agent_harness.inc`) is **out of scope** — no GPU here to test it.
- Keep the mock engine working: `make bmnet` (no remote flag) must still build and pass `tests/bmnet_check.py`.
- 64 KB HTTP_GEN_BUF_CAP; 32 KB RM_BODY_CAP — big upstream answers are truncated by design for now.
- The upstream endpoint is a reasoning model: with small `max_tokens`, `content` can be null (reasoning eats the budget); engine falls back to `reasoning_content`, tests should use `max_tokens >= 512`.

## Open decisions / known risks

- remote engine runs synchronously inside the HTTP rx poll loop — a slow upstream blocks the guest (watchdog re-armed every 500 ms, deadline 90 s). Acceptable for now.
- `boot.img` (USB GPT image) is unfinished; boot via ISO only.
- bmnet serves plaintext HTTP on 8080; access control = bearer token from `/net` (check the boot log for `NET: Bearer <hex>`).
