# Bare-metal GPU OS and R610 firmware builders

The RTX 3090 path boots from UEFI, starts the signed GA10x GSP-RM firmware, creates Ampere compute and DMA channels, and submits SM86 kernels for Qwen3.5 and Qwen4 inference. `make qwen35-efi` builds `build/BOOTX64_QWEN35.EFI`. The root README records the hardware configurations, GGUF media commands and measured decode rates. [Hardware results and media instructions](../../README.md)

## LAN console and API

Connect to the IPv4 address and port printed by `/net`. Use the boot token in the built-in chat page at `/` or pass it in an `Authorization: Bearer <token>` header to `/v1/models`, `/v1/chat/completions`, `/apps/<name>` and `/preview` (`POST /v1/chat/completions` requires `Content-Type: application/json`; pass `NASMFLAGS=-DCORS_ALLOW_ANY` at build time if cross-origin browser access is needed). The HTTP Host must be `<appliance-ip>:8080`. `GET /health` returns `{"status":"ok"}`. Writable HTML, including the `patch_web_ui` preview, is sandboxed. The credential-entry page comes from the EFI image.

Only the local keyboard or serial console can enable remote tools with `/httptools on`. The local `/tools` permission must also be on. `/httptools off` or `/reset` disables remote tools again. The listener uses plaintext HTTP. [Security and disclosure policy](../../SECURITY.md)

## Remote chat engine (LAN bridge mode)

`bmnet-remote` builds the bare-metal UEFI network slice (`bmnet.asm` with `-DBMNET_REMOTE=1`) using `net/remote_engine.inc` instead of the local mock engine. The bare-metal host serves the embedded web UI and OpenAI-compatible HTTP API on port `8080` and forwards inference over plain HTTP to a host-side LAN bridge (`tools/lan_bridge.py`), which terminates HTTPS and injects the upstream API key:

```text
browser -> POST /v1/chat/completions -> bmnet (port 8080, plain HTTP)
                                     -> net/remote_engine.inc (TCP client)
                                     -> tools/lan_bridge.py (port 8124, plain HTTP)
                                     -> upstream OpenAI-compatible HTTPS API (e.g. muxrouter)
```

For the complete setup, QEMU test walkthrough, and troubleshooting guide, see [`docs/remote-chat.md`](../../docs/remote-chat.md).

### Bridge setup

Start `tools/lan_bridge.py` on the host machine before sending chat requests. The bridge reads its configuration from environment variables:

| Variable | Default | Purpose |
| --- | --- | --- |
| `SUBOS_ENDPOINT` | `https://muxrouter.arthurus36.cloud/v1` | Upstream OpenAI-compatible base URL |
| `SUBOS_MODEL` | `qwen4-35b-a3b` | Model ID substituted for placeholder names (`llm.asm`, `test-model`) |
| `SUBOS_API_KEY` | *(required; falls back to `MUXROUTER_API_KEY`, then `OPENAI_API_KEY`)* | Upstream Bearer token (never sent to the bare-metal host) |
| `LAN_HOST` | `0.0.0.0` | Bridge bind address |
| `LAN_PORT` | `8124` | Bridge listen port |
| `LAN_MAX_BODY` | `8192` | Maximum proxied request body size in bytes |

### Build and boot

```sh
make bmnet-remote
make bmnet-remote-test
```

`make bmnet-remote` compiles `build/bmnet-remote/BOOTX64.EFI` and packages `build/bmnet-remote/boot.iso` (El Torito) and `build/bmnet-remote/boot.img` (GPT USB). To target a bridge IP or port other than QEMU slirp's `10.0.2.2:8124`, override `REMOTE_SRV_IP` (little-endian packed IPv4 hex) and `REMOTE_SRV_PORT` in `BMNET_DEFS` (for example, `192.168.1.10` is `0x0a01a8c0`).

On boot, `bmnet-remote` initializes the UEFI SNP NIC, obtains a DHCP lease, prints `NET: http://<ip>:8080/` and `NET: Bearer <32-hex-token>` to the console/serial log, and enters the polling loop (`Serving on port 8080 (remote engine -> LAN bridge). q or Esc stops.`). Pressing `q` or `Esc` shuts down SNP cleanly and calls `ResetSystem(cold)`. The mock build (`make bmnet` / `make bmnet-test`) remains unchanged.

### Firewall and security

- **Firewall**: Allow inbound TCP `8124` on the bridge host from the bare-metal machine's LAN IP (or QEMU slirp `10.0.2.2`). Allow TCP `8080` from your browser workstation to the bare-metal machine.
- **API key isolation**: `SUBOS_API_KEY` / `MUXROUTER_API_KEY` stays strictly in the bridge host's environment; the bare-metal image never sees the key or TLS credentials. Never commit keys to the repository or logs.
- **Plaintext HTTP on LAN**: Both port `8080` (browser <-> bare-metal) and port `8124` (bare-metal <-> bridge) are unencrypted HTTP. Run only on a trusted private LAN or localhost QEMU port-forward — never expose either port to the public internet.
- **Boot token rotation**: `bmnet` generates a fresh 128-bit Bearer token (`NET: Bearer <hex>`) on every boot. Rebooting the appliance rotates the token; treat serial/console logs containing the token as sensitive while the session is active.

### Known limitations

- **Synchronous inference**: `remote_engine.inc` runs synchronously inside the HTTP RX poll loop. While an upstream request is in flight (up to the 90 s `RM_DEADLINE_MS` deadline, with the 60 s UEFI watchdog re-armed every 500 ms), other HTTP clients and console input are blocked until the response completes or times out.
- **Fixed buffer caps**: `RM_REQ_CAP` is 32 KiB, `RM_TX_CAP` is 40 KiB, `RM_BODY_CAP` is 32 KiB (raw upstream HTTP response including headers), `RM_ANSWER_CAP` is 16 KiB, and `HTTP_GEN_BUF_CAP` is 64 KiB. Oversized upstream responses are truncated by design.
- **Reasoning models**: The upstream request is non-streaming (`"stream": false`) and then re-emitted locally through `HREQ_STREAM_CB` (supporting both SSE and JSON clients). With small `max_tokens`, reasoning models can spend the budget before emitting `content`, returning `content: null` or `""`; the engine falls back to `reasoning_content`, and callers should pass `max_tokens >= 512`.
- **Single-core polling**: Runs in UEFI boot services with no hardware interrupts or concurrent request handling.

## Historical M0 firmware tests

M0 boots a hand-built AMD64 PE32+ EFI application, loads the Qwen3 ASML v2 model and the GA10x R610 ELF from the boot volume, exits firmware boot services and accepts commands over COM1. Both the El Torito DVD and GPT USB images passed on Q35/KVM with OVMF, 4 GiB of guest RAM and standard VGA. The guest and native test executable run the same NASM firmware-data and page-table code.

| Verified item | Result |
| --- | --- |
| EFI executable | 32,256 bytes, subsystem 10, three sections, DIR64 relocation, empty import directory |
| `MODEL.DAT` | 643,469,504 bytes, ASML v2, CRC32 `2e1495b4` |
| `GSP.DAT` | 84,277,400 bytes, RISC-V ELF64, release `610.43.02`, CRC32 `0def2d78` |
| CPU mappings | 32 GiB synthetic UC aperture, USB controller BAR at `0x800000000`, high virtual alias of the live GOP framebuffer |
| Guest firmware rehearsal | 20,563 allocated frames, 41 leaf tables, one middle and one root. The guest compared all 84,226,048 firmware image bytes after walking the tables. |
| Shutdown and restart | ACPI S5 on both media. Keyboard-controller reset followed by a second complete USB boot. |
| Rejection case | A one-byte model change produced CRC32 `5e65dfb5`. The loader halted before handoff. |

These M0 transcripts cover Q35/OVMF and the native firmware-data tests. The VBIOS fixture uses a synthetic chained ROM and the R610 driver’s FRTS declarations.

## Build and reproduce

Run these commands in this directory on x86-64 Linux. The EFI build uses NASM's flat binary output. Host tools are Python 3.10+, GNU binutils, dosfstools, mtools, gdisk, xorriso, QEMU/KVM, OVMF and Clang. The media build requires about 4 GiB of temporary disk space, plus space for the NVIDIA reference checkout. QEMU uses one vCPU and a private copy of the 4 MiB VARS file for each boot.

```sh
make boot
make verify NVIDIA=/path/to/open-gpu-kernel-modules-610.43.02
```

Set `MODEL=/path/to/qwen3-0.6b-q8_0-fp16s.asmbin` and `FIRMWARE=/path/to/gsp_ga10x.bin` on the make command line if needed. The Makefile defaults match the verification machine. The manifest generator checks pinned SHA-256 digests before calculating CRC32. The FAT alias names in the table identify the original files on both media. The large El Torito FAT image contains the EFI executable and both payloads.

For the ABI oracle, use the official source release below. The repository's generated headers are part of the reference input. `make verify` builds a native NASM executable, a shared library from the same objects, and host-only Clang references. The test programs read local files and operate on ordinary memory. [NVIDIA open GPU kernel modules 610.43.02](https://github.com/NVIDIA/open-gpu-kernel-modules/tree/610.43.02)

```sh
mkdir -p build
curl -fsSL https://codeload.github.com/NVIDIA/open-gpu-kernel-modules/tar.gz/refs/tags/610.43.02 |
  tar -xz -C build
make verify
```

Build products are `build/BOOTX64.EFI`, `build/baremetal-m0.iso` and `build/baremetal-m0.img`. The image files contain the model and firmware. Git ignores all three.

## Shell and evidence

`help` lists commands. `memmap` prints the retained EFI descriptor stride, version, type, physical start and page count. `pci` prints packed segment/BDF, device/vendor, BARs and reported memory lengths. `acpi`, `pat` and `payload` show discovery results, cache registers and recomputed CRC32 values. `selftest` tests a high GPU-sized CPU mapping, a high GOP alias, the allocator, a recoverable CPU breakpoint, firmware Radix3 and small/large GPU page translations. `reboot` resets the guest. `shutdown` uses its ACPI S5 controls.

| Evidence | Contents |
| --- | --- |
| [EFI image and media](evidence/image.txt) | PE header dump, section table, media catalog, partition table, sizes and digests |
| [Optical serial transcript](evidence/boot-iso.txt) | OVMF DVD selection, shell commands, complete EFI map and ACPI shutdown |
| [USB serial transcript](evidence/boot-img.txt) | OVMF USB selection, actual high BAR mapping, shell commands and shutdown |
| [Restart transcript](evidence/boot-reboot.txt) | Two USB boots in one QEMU process |
| [Damaged payload](evidence/boot-corrupt.txt) | Expected and observed CRC32 after a controlled one-byte change |
| [Native verification](evidence/offline.txt) | Clang offsets, vendor wire helpers, full-record comparisons, real firmware reconstruction and UVM entry comparisons |

The serial capture removes OVMF screen-control escapes and carriage returns. [Architecture and assembly interfaces](ARCHITECTURE.md)

## Read-only GPU probe

`make nvprobe` builds `build/nvprobe/BOOTX64.EFI` from `tests/nvprobe.asm`, audits it with `tests/test_nvprobe_ro.py`, and packages `build/nvprobe/nvprobe.iso` (El Torito) and `build/nvprobe/nvprobe.img` (GPT USB disk). It stays in firmware boot services, reads PCI display controllers via `EFI_PCI_IO_PROTOCOL`, and for vendor `10de` reads 11 read-only GB20x BAR0 status/pointer registers (zero PCI config writes, zero MMIO writes, zero port I/O, zero storage protocols). [Probe transcripts and binary audit](evidence/nvprobe.txt).

## GB202 GSP boot and M1 RM objects (BM-B)

`make bmb TARGET=nvidia-gb20x BMB_STEP=<2|3|4|6|7|8> [BMB_FW=610]` builds `build/bmb-<fw>-s<step>/BOOTX64.EFI` from `drivers/nvidia_gb20x/bmb.asm`, reusing `drivers/nvidia_ga10x/r610_rpc.asm`, `radix3.asm`, and `r610_structs.inc`. Each step image carries a hard MMIO write allow-list audited by `make bmb-audit-all` (`tests/bmb_audit.py`). S7 boots GSP-RM via FSP chain of trust, keeps a 64 KiB RAM log while BAR1 is virtual, and runs B10 GSP unload + B11 halt + B12 bus-master disable on every exit path. S8 (M1) allocates RM client, device, subdevice, and VAS objects over GSP RPC. `tests/bmb_sim_suite.py` exercises every boot, timeout, and failure-unload path in QEMU against a simulated GPU behind QEMU's `edu` device.

### M2 (S9: compute/copy channels, hello kernel, DMA copy)

`make bmb BMB_STEP=9` adds `drivers/nvidia_gb20x/bmb_m2.inc`: golden-context promotion, external VAS user GPFIFO channels (`0xCEC0` compute and `0xCAB5` copy), VRAM page tables, SM120 hello kernel dispatch (sharing `00-engine/kernels/sm86/dense/hello_kernel.inc`), and CE DMA copy roundtrip with full channel teardown and clean GSP unload. Proven end-to-end on a physical RTX 5090 (GB202, GSP firmware `610.43.02`, boot S9x: compute token `0x40000002`, copy token `0x40000003`, SM120 hello `256/256`, CE copy `256/256`, clean unload code `360`, 0 Xids; earlier `S9c`-`S9r` comments in `bmb_m2.inc` document prior bring-up milestones). `make bmb-audit-all` audits S9 alongside S2-S8, and `make bmb-sim-m2` runs the blob-free QEMU/OVMF M2 simulation cases.

Run `make m3hw-audit` in this directory to build and audit the S9 M3 EFI with a synthetic GGUF manifest. The target writes `build/bmb-610-s9-m3hw-audit/BOOTX64.EFI` and needs no GPU, firmware blobs, model download, or boot media.
