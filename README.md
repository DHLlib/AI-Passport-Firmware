<p align="right">
  <a href="README.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

<p align="center">
  <img src="docs/assets/agent-notice-icon.svg" width="72" alt="Agent Notice icon">
</p>

<h1 align="center">Agent Notice Firmware</h1>

<p align="center">
  <strong>for FoloToy AI Passport</strong><br>
  A tiny status board for your coding agents — on your device.<br>
  See which project and session is running, finished, or failed at a glance.
</p>

<p align="center">
  <a href="LICENSE"><img alt="License: MIT" src="https://img.shields.io/badge/license-MIT-2ea44f?style=flat-square"></a>
  <a href="#build-and-test"><img alt="Firmware 0.4.6" src="https://img.shields.io/badge/firmware-0.4.6-94a3b8?style=flat-square"></a>
  <a href="docs/development/engineering/build-and-test.md"><img alt="ESP-IDF 5.5.3" src="https://img.shields.io/badge/ESP--IDF-5.5.3-blue?style=flat-square"></a>
  <a href="https://github.com/DHLlib/Agent-Notice"><img alt="Host tooling: Agent Notice" src="https://img.shields.io/badge/host%20tooling-Agent%20Notice-5eead4?style=flat-square"></a>
  <a href="https://github.com/FoloToy/ai-passport"><img alt="Upstream: FoloToy AI Passport" src="https://img.shields.io/badge/upstream-FoloToy%20AI%20Passport-64748b?style=flat-square"></a>
</p>

<p align="center">
  <img src="docs/assets/agent-notice-board.jpg" width="260" alt="Session board on the AI Passport">
  &nbsp;
  <img src="docs/assets/agent-notice-agents.jpg" width="260" alt="Agent summary page on the AI Passport">
</p>

<p align="center"><sub>Session board (left) and Agent summary (right) on the 240×320 AI Passport.</sub></p>

> [!NOTE]
> Independent community firmware derived from [FoloToy AI Passport](https://github.com/FoloToy/ai-passport). It is not an official FoloToy release and is not affiliated with or endorsed by FoloToy.

## What you get

- **Six agents on one board** — sessions from DSH, Kimi Code, Claude Code, OpenClaw, Hermes, and Codex, grouped by `Agent/Project`; running is orange, done is green, failed is red, and idle sessions stay hidden.
- **Two screens** — the session board and the Agent summary; both scroll with the up/down keys when they overflow.
- **Source slots that stay stable** — up to 8 sources, 8 sessions per source, and 16 sessions on the merged board. When all 8 source slots are busy, a new source is rejected (`tracked:false`) instead of evicting an active one; a silent source expires after 20 seconds.
- **Local-only transport** — HTTP endpoints (`/api/v1/health`, `/api/v1/status`, `/api/v1/auth`, `/api/v1/notify`, `/api/v1/sessions`) and the USB `@PASSPORT` serial protocol. Optional token protection uses the `X-Passport-Token` header. Assistant reply bodies are never sent to the device.
- **Heap-aware UI** — LVGL rows are created on demand and only for the visible page, so memory follows the current data.

Current firmware version: **0.4.6**.

## Device protocol

Firmware 0.4.6 exposes `apiVersion: 2`, a stable eFuse-based `deviceId`, and `tokenState`/`tokenRequired` in the health and serial identity replies. It adds a read-only `GET /api/v1/auth` check, makes token reads fail closed, validates serial token writes, adds `token.clear`, and returns 503/`ok:false` when the notification queue is full instead of dropping older entries. See the [device protocol](docs/development/engineering/agent-notice-protocol.md) for details.

## Install and integrate

The host tooling, flasher, and standalone patch live in [DHLlib/Agent-Notice](https://github.com/DHLlib/Agent-Notice).

| Go to | What it covers |
| --- | --- |
| [Agent Notice project](https://github.com/DHLlib/Agent-Notice) | Overview, host plugins, setup page |
| [Browser flasher](https://github.com/DHLlib/Agent-Notice/tree/master/setup/flasher) | Bootloader, partition table, and application |
| [Firmware patch and HTTP API](https://github.com/DHLlib/Agent-Notice/blob/master/firmware/README.md) | Patch base commit, build notes, protocol |
| [AI agent guide](https://github.com/DHLlib/Agent-Notice/blob/master/docs/AGENT-GUIDE.md) | Installation, verification, troubleshooting |

The browser flasher writes the bootloader, partition table and application without erasing NVS, so existing Wi-Fi and device settings are preserved.

## Build and test

Requires **ESP-IDF 5.5.3** for ESP32-C3. Build and validation follow the upstream guide ([build and test](docs/development/engineering/build-and-test.md)):

```bash
./tools/validate.sh --static
./tools/validate.sh --firmware
./tools/validate.sh
```

## Fork scope

- `master` is the Agent Notice product branch; `main` follows the upstream FoloToy baseline. See [`docs/fork-guide.md`](docs/fork-guide.md) and [`docs/assets/fork-remotes.md`](docs/assets/fork-remotes.md).
- This root README, its Chinese companion, and `docs/assets/` are fork-owned. Upstream documentation under `docs/` is kept intact.
- Do not include this root README in pull requests to upstream FoloToy.

## License

MIT. The original license and copyright notice are retained in [`LICENSE`](LICENSE): Copyright (c) 2026 FoloToy. Agent Notice additions in this repository are released under the same MIT terms. Upstream brand and product notes: [`docs/brand/brand-and-product.md`](docs/brand/brand-and-product.md).
