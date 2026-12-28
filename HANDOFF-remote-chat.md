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

## Verified working (93783ee + this bundle, pushed to fork)

The #UD crash is FIXED. Verified on this host with `make bmnet-remote` + QEMU/OVMF (KVM):
DHCP OK, banner "remote engine", `/health` 200, `/` 200 (5617 bytes),
POST `/v1/chat/completions` returns the muxrouter answer (`content='pong'`),
12 tok @ 0.0 tok/s, guest shuts down cleanly. Mock build also passes all 6 checks.

The fix chain: remote_data.inc moved to .data (strings were referenced from .text
before definition), role read after http_buf_puts clobber, 1460-byte MSS send chunks,
EMIT piece 512->128, reasoning_content fallback. Do not revert these.

## Remaining host gap (not code)

`boot.img` (USB GPT image) cannot be built on shaurxs's Void host: `sgdisk` is missing
(install `gptfdisk` if needed, or accept the ISO path). The ISO is the test path.

## Tasks for the handoff agent (safe, verifiable)

1. **Verify on real hardware** if available (ThinkPad / NVIDIA box). Success = `bmnet_remote_check.py` POSTs and gets a non-mock, non-empty answer.
2. **Done already**: README remote-engine section, `docs/remote-chat.md` walkthrough, web UI copy, test polish (reasoning_content fallback, max_tokens=512+), TLS feasibility study (`docs/baremetal-tls-feasibility.md`, research only, no TLS code).
3. **Open**: USB `boot.img` build needs `sgdisk`/`gptfdisk` on the host (ISO build/test path works — `make bmnet-remote-test`).
4. **Next candidate**: phase B (GPU TUI remote mode in `os/agent_harness.inc`) — out of scope until a GPU machine is available.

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
