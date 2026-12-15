<p align="right">
  <strong>简体中文</strong> · <a href="README.md">English</a>
</p>

<p align="center">
  <img src="docs/assets/agent-notice-icon.svg" width="72" alt="Agent Notice 图标">
</p>

<h1 align="center">Agent Notice 固件</h1>

<p align="center">
  <strong>面向 FoloToy AI Passport</strong><br>
  给编码 Agent 的一块小看板，就在你的设备上。<br>
  一眼看清哪个项目和会话正在运行、已经完成，还是失败了。
</p>

<p align="center">
  <a href="LICENSE"><img alt="许可：MIT" src="https://img.shields.io/badge/license-MIT-2ea44f?style=flat-square"></a>
  <a href="#构建与测试"><img alt="固件 0.4.6" src="https://img.shields.io/badge/firmware-0.4.6-94a3b8?style=flat-square"></a>
  <a href="docs/development/engineering/build-and-test.zh_CN.md"><img alt="ESP-IDF 5.5.3" src="https://img.shields.io/badge/ESP--IDF-5.5.3-blue?style=flat-square"></a>
  <a href="https://github.com/DHLlib/Agent-Notice"><img alt="宿主工具：Agent Notice" src="https://img.shields.io/badge/host%20tooling-Agent%20Notice-5eead4?style=flat-square"></a>
  <a href="https://github.com/FoloToy/ai-passport"><img alt="上游：FoloToy AI Passport" src="https://img.shields.io/badge/upstream-FoloToy%20AI%20Passport-64748b?style=flat-square"></a>
</p>

<p align="center">
  <img src="docs/assets/agent-notice-board.jpg" width="260" alt="AI Passport 上的会话看板">
  &nbsp;
  <img src="docs/assets/agent-notice-agents.jpg" width="260" alt="AI Passport 上的 Agent 统计页">
</p>

<p align="center"><sub>在 240×320 的 AI Passport 上：会话看板（左）与 Agent 统计（右）。</sub></p>

> [!NOTE]
> 这是衍生自 [FoloToy AI Passport](https://github.com/FoloToy/ai-passport) 的独立社区固件，不是 FoloToy 官方发布，与 FoloToy 没有隶属关系，也未获 FoloToy 背书。

## 能做什么

- **六个 Agent 同上一块看板** — 显示 DSH、Kimi Code、Claude Code、OpenClaw、Hermes 和 Codex 的会话，按 `Agent/项目` 分组；运行中为橙色、已完成为绿色、失败为红色，空闲会话不上屏。
- **两个页面** — 会话看板和 Agent 统计；内容超过一屏时都可以用上下键滚动。
- **稳定的来源槽** — 最多 8 个来源、每个来源 8 个会话、合并后整板 16 个会话。8 个来源槽全满时，新来源会被拒绝（`tracked:false`），不会挤掉活跃来源；静默 20 秒的来源会被淘汰。
- **只走本地连接** — HTTP 接口（`/api/v1/health`、`/api/v1/status`、`/api/v1/auth`、`/api/v1/notify`、`/api/v1/sessions`）和 USB `@PASSPORT` 串口协议。可选的 token 保护使用 `X-Passport-Token` 请求头。不会把 Assistant 回复正文发送到设备。
- **省堆的界面** — LVGL 行按需创建，并且只在当前可见页面上创建，内存占用跟随当前数据量。

当前固件版本：**0.4.6**。

## 设备协议

0.4.6 固件在 health 与串口身份回复中提供 `apiVersion: 2`、基于 eFuse 的稳定 `deviceId` 以及 `tokenState`/`tokenRequired`。它新增只读的 `GET /api/v1/auth` 检查；token 读取失败时按失败关闭处理；串口写入 token 前会校验；新增 `token.clear`；通知队列满时返回 503 或 `ok:false`，而不是淘汰旧通知。详见[设备协议](docs/development/engineering/agent-notice-protocol.zh_CN.md)。

## 安装与接入

宿主工具、刷机页和独立补丁维护在 [DHLlib/Agent-Notice](https://github.com/DHLlib/Agent-Notice)。

| 去哪里 | 用来做什么 |
| --- | --- |
| [Agent Notice 项目](https://github.com/DHLlib/Agent-Notice) | 项目介绍、宿主插件、配网页 |
| [浏览器刷机页](https://github.com/DHLlib/Agent-Notice/tree/master/setup/flasher) | bootloader、分区表和应用程序 |
| [固件补丁与 HTTP 协议](https://github.com/DHLlib/Agent-Notice/blob/master/firmware/README.md) | 补丁基线提交、构建说明、协议 |
| [AI Agent 指南](https://github.com/DHLlib/Agent-Notice/blob/master/docs/AGENT-GUIDE.md) | 安装、验证、排障 |

浏览器刷机页会写入 bootloader、分区表和应用程序，不擦除 NVS，已有的 Wi‑Fi 和设备设置会保留。

## 构建与测试

需要 **ESP-IDF 5.5.3**，目标芯片为 ESP32-C3。构建与验证遵循上游说明（[构建与测试](docs/development/engineering/build-and-test.zh_CN.md)）：

```bash
./tools/validate.sh --static
./tools/validate.sh --firmware
./tools/validate.sh
```

## Fork 说明

- `master` 是 Agent Notice 产品分支；`main` 跟随上游 FoloToy 基线。详见 [`docs/fork-guide.md`](docs/fork-guide.md) 和 [`docs/assets/fork-remotes.md`](docs/assets/fork-remotes.md)。
- 本根 README、中文版以及 `docs/assets/` 属于 fork 自有内容；`docs/` 下的上游文档保持不动。
- 不要把本根 README 带进上游 FoloToy 的 PR。

## 许可

MIT。原始许可与版权声明保留在 [`LICENSE`](LICENSE)：Copyright (c) 2026 FoloToy。本仓库的 Agent Notice 修改同样按 MIT 许可发布。上游品牌与产品说明见 [`docs/brand/brand-and-product.md`](docs/brand/brand-and-product.md)。
