# Remote Chat Mode Walkthrough (`bmnet-remote`)

`bmnet-remote` runs the bare-metal x86-64 NASM UEFI network stack (`00-engine/baremetal/bmnet.asm`) with its embedded web chat UI and OpenAI-compatible HTTP API on port `8080`, forwarding chat completions over plain HTTP to a host-side LAN bridge (`tools/lan_bridge.py`). The bridge holds the upstream API key and speaks HTTPS to any OpenAI-compatible endpoint (such as muxrouter).

```text
Browser / curl
   │  HTTP (port 8080, Authorization: Bearer <boot-token>)
   ▼
Bare-metal UEFI guest (bmnet-remote, net/remote_engine.inc)
   │  HTTP (port 8124, default 10.0.2.2 in QEMU slirp)
   ▼
Host LAN bridge (tools/lan_bridge.py)
   │  HTTPS + upstream API key
   ▼
OpenAI-compatible endpoint (default: muxrouter / qwen4-35b-a3b)
```

---

## 1. Prerequisites

### Void Linux

```sh
sudo xbps-install -S nasm mtools xorriso dosfstools gptfdisk qemu ovmf python3
```

### Debian / Ubuntu

```sh
sudo apt-get install -y nasm mtools xorriso dosfstools gdisk qemu-system-x86 ovmf python3
```

`tests/net_qemu.py` automatically searches standard OVMF locations (`/usr/share/OVMF/`, `/usr/share/edk2/x64/`, `/usr/share/qemu/`, Homebrew). If your distribution places OVMF elsewhere, set `OVMF_CODE` and `OVMF_VARS` (or pass `--ovmf-code` and `--ovmf-vars`).

---

## 2. Launch the LAN Bridge

Export your upstream API key in the environment (never commit it or pass it on a shared command line) and start `tools/lan_bridge.py`:

```sh
export MUXROUTER_API_KEY="sk-..."   # or SUBOS_API_KEY / OPENAI_API_KEY
python3 tools/lan_bridge.py
```

Expected bridge output:

```text
bridge: listening on http://0.0.0.0:8124 -> https://muxrouter.arthurus36.cloud/v1 (model default=qwen4-35b-a3b, key len=...)
```

Quick liveness check from the host:

```sh
curl -s http://127.0.0.1:8124/health
# {"status":"ok"}
```

---

## 3. Build `bmnet-remote`

From `00-engine/baremetal/`:

```sh
cd 00-engine/baremetal
make bmnet-remote
```

This produces:

- `build/bmnet-remote/BOOTX64.EFI` — standalone UEFI application (`-DBMNET_REMOTE=1`)
- `build/bmnet-remote/boot.iso` — El Torito bootable ISO (primary QEMU test path)
- `build/bmnet-remote/boot.img` — 6 MiB GPT USB image

To verify the mock build still builds and passes unchanged:

```sh
make bmnet && make bmnet-test
```

---

## 4. Boot and Test in QEMU

### Automated check (`make bmnet-remote-test`)

With `tools/lan_bridge.py` running on port `8124`:

```sh
cd 00-engine/baremetal
make bmnet-remote-test
```

Or invoke `net_qemu.py` directly (note: `net_qemu.py` runs Q35 TCG by default, so KVM is not required; if using KVM on a host where `/dev/kvm` is group-gated, wrap with `sg kvm -c '...'`):

```sh
python3 tests/net_qemu.py build/bmnet-remote/boot.iso build/bmnet-remote/qemu.log \
    --nic e1000 --rom --fwd 18080 \
    --on "Serving on port 8080" \
    --run "python3 tests/bmnet_remote_check.py http://127.0.0.1:18080 --log build/bmnet-remote/qemu.log" \
    --send q --until "ResetSystem(cold)" --timeout 240
```

### Interactive browser session in QEMU

To keep the guest running and chat from your browser:

```sh
python3 tests/net_qemu.py build/bmnet-remote/boot.iso build/bmnet-remote/qemu.log \
    --nic e1000 --rom --fwd 18080 --timeout 3600
```

1. Read `NET: Bearer <32-hex>` from `build/bmnet-remote/qemu.log`.
2. Open `http://127.0.0.1:18080/` in your browser (or set the `Host: 10.0.2.15:8080` header if calling via `curl`).
3. Paste the boot token into the **Boot token (/net)** field in the top bar and send a message.

---

## 5. Expected Serial Output

A healthy `make bmnet-remote-test` run logs:

```text
llm.asm bare-metal LAN API (network slice, remote engine), UEFI boot services
No GPU access. q or Esc stops and resets.
ACPI PM timer port 0x0608
...
NET: DHCP 10.0.2.15/24 gw 10.0.2.2
NET: http://10.0.2.15:8080/
NET: Bearer <32-lowercase-hex-chars>
Serving on port 8080 (remote engine -> LAN bridge). q or Esc stops.

=== host: python3 tests/bmnet_remote_check.py http://127.0.0.1:18080 --log build/bmnet-remote/qemu.log
PASS GET /health: 200 {"status":"ok"}
PASS GET / serves UI: 200 5617 bytes
PASS POST chat returns upstream answer (not mock): 200 source=content content='pong'
=== host exit 0
Stopping: SNP Shutdown/Stop.
ResetSystem(cold).
```

---

## 6. Pointing at a Different OpenAI-Compatible Endpoint

### Different upstream API or model

No rebuild is required when changing the upstream provider or model — set environment variables for `tools/lan_bridge.py`:

```sh
export SUBOS_ENDPOINT="https://api.openai.com/v1"
export SUBOS_MODEL="gpt-4o-mini"
export SUBOS_API_KEY="sk-..."
python3 tools/lan_bridge.py
```

The bridge automatically replaces placeholder model IDs (`llm.asm`, `test-model`) with `SUBOS_MODEL`. Note that `net/remote_data.inc` sets `REMOTE_MODEL` to `qwen4-35b-a3b` by default; if your upstream rejects that model name, either change `REMOTE_MODEL` in `net/remote_data.inc` or add it to the bridge's substitution list.

### Different bridge IP or port (physical LAN deployment)

By default, `net/remote_engine.inc` connects to `10.0.2.2:8124` (QEMU user-mode slirp host alias). For bare-metal hardware on a real LAN, pack the bridge host's IPv4 address in little-endian hex (`A.B.C.D` -> `0xDDCCBBAA`) and pass `REMOTE_SRV_IP` / `REMOTE_SRV_PORT`:

```sh
# Example: bridge at 192.168.1.50:8124 -> 0x3201a8c0
make BMNET_DEFS="-DBMNET_REMOTE=1 -DREMOTE_SRV_IP=0x3201a8c0 -DREMOTE_SRV_PORT=8124" \
     BMNET_TAG=-remote build/bmnet-remote/boot.iso build/bmnet-remote/boot.img
```

Ensure the bridge host firewall permits inbound TCP on `REMOTE_SRV_PORT` from the bare-metal machine's LAN IP.

---

## 7. Troubleshooting

| Symptom | Likely cause | Fix |
| --- | --- | --- |
| `X64 Exception Type - 06 (#UD)` during `POST` | Corrupted buffer length or jump/return to invalid address | Confirm you are on a build with the `remote_engine.inc` length (`lea rax,[remote_req]; sub rdi,rax`) and chunked `tcpc_send` fixes; rebuild with `rm -rf build/bmnet-remote && make bmnet-remote`. |
| `Network unavailable; holding 60 s.` / no DHCP | Missing `--rom` on QEMU `e1000`, or NIC has no UEFI SNP driver | Pass `--nic e1000 --rom` to `net_qemu.py`, or supply `IPXE_EFI=/path/to/ipxe.efi` when building for physical NICs without firmware SNP. |
| `[error: upstream endpoint unavailable]` | Bridge not running, wrong port, or firewall blocking `8124` | Verify `curl http://127.0.0.1:8124/health` succeeds on the host and `LAN_HOST=0.0.0.0` is bound. Check bridge stdout for upstream HTTP error codes. |
| `HTTP 401` on `/v1/chat/completions` | Missing or mismatched Bearer token | Copy the exact 32-char hex string from `NET: Bearer ...` in the current boot's serial log; tokens change on every reboot. |
| `HTTP 400` or empty `content` from a reasoning model | `max_tokens` too small (reasoning consumed all tokens) | Use `max_tokens >= 512`. `remote_engine.inc` falls back to `reasoning_content` when `content` is `null` or `""`. |
| Watchdog resets the guest mid-request | Upstream took longer than `RM_DEADLINE_MS` (90 s) or hung | Check upstream latency in `lan_bridge.py` logs; `remote_post` re-arms the 60 s UEFI watchdog every 500 ms up to 90 s. |
| OVMF firmware not found | Non-standard distro OVMF path | Export `OVMF_CODE=/path/to/OVMF_CODE.fd` and `OVMF_VARS=/path/to/OVMF_VARS.fd`. |
