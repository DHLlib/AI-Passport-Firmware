<p align="right">
  <strong>简体中文</strong> · <a href="agent-notice-protocol.md">English</a>
</p>

# Agent Notice 设备协议

本文描述 Agent Notice 固件在 `main/agent_notify.c` 中实现的 HTTP 与 USB 串口协议，
可在宿主机测试的协议规则位于 `main/agent_protocol.c`。内容适用于 0.4.6 及之后的固件。

## 版本与身份

- `apiVersion` 为整数 `2`，出现在 `GET /api/v1/health`、串口 `ping` 和串口
  `wifi.status` 中。
- `deviceId` 是来自 eFuse 的稳定基础 MAC，格式为小写、冒号分隔的 6 段十六进制，
  例如 `98:c3:77:f6:dd:a8`。Wi-Fi 开关、重启和 OTA 都不会改变它。
- `firmware` 读取自 `PROJECT_VER` 构建出的应用描述符；当前版本为 0.4.6。
- `tokenState` 为 `none`、`set` 或 `error`。
- 只有 `tokenState: "none"` 的 `tokenRequired` 为 `false`；`set` 和 `error` 都为
  `true`。

只有 `none` 表示开放访问。token 读取失败绝不能报告成 `none`。

## HTTP 接口

`GET /api/v1/health` 不要求鉴权，局域网扫描需要它。它保留原有字段并新增身份字段：

```json
{
  "ok": true,
  "device": "AI Passport",
  "firmware": "0.4.6",
  "apiVersion": 2,
  "deviceId": "98:c3:77:f6:dd:a8",
  "tokenState": "set",
  "tokenRequired": true,
  "wifi": true,
  "ip": "192.168.3.78",
  "uptime_ms": 123456,
  "reset_reason": 1,
  "free_heap": 43000
}
```

`GET /api/v1/status` 保持原样且仍然无鉴权，不暴露 token。

`GET /api/v1/auth` 是受 `X-Passport-Token` 请求头保护的只读鉴权检查，不发送通知，
也不产生其他副作用，返回 JSON：

| 条件 | HTTP 状态 |
| --- | --- |
| token 匹配，或 `tokenState` 为 `none` | 200，`{"ok":true}` |
| `set` 状态下 token 不匹配或缺失 | 401 |
| `tokenState` 为 `error` | 503 |

`POST /api/v1/notify` 与 `POST /api/v1/sessions` 使用同样的 token 检查。
`tokenState` 为 `error` 时两者都返回 503，沿用现有错误 JSON 结构，而不是 401 或 200。
错误形态为 `{"ok":false,"error":"..."}`。

固件不提供任何通过 HTTP 设置或清除设备 token 的接口。token 修改只通过 USB 串口进行。

## token 存储与校验

token 保存在 NVS 的 `passport` 命名空间、键名 `token` 下。它必须是 1 到 79 字节的
可见 ASCII（`0x21` 到 `0x7E`）。空值、空白、控制字符、非 ASCII 字节以及超过
79 字节的值都会被拒绝。

- 串口 `config.set` 在写入前校验 token，失败时返回明确的
  `{"ok":false,"error":"..."}`。空 token 会被拒绝，并提示使用 `token.clear`。
- 串口 `token.clear` 擦除该键。擦除并提交成功（包括键原本就不存在）时返回 `ok:true`；
  NVS 无法修复时返回明确错误。
- NVS 中已有但为空或非法的 token 值按 `tokenState: "error"` 处理，不能当作开放访问。

token 读取采用失败关闭策略。只有 `ESP_ERR_NVS_NOT_FOUND` 映射为
`tokenState: "none"`。这也包括只读打开尚不存在的命名空间时返回的 `NOT_FOUND`，
因为该情况下不可能存有 token。NVS 打开/读取错误和非法存量值都映射为 `"error"`，受保护接口
返回 503。串口 `config.set` 和 `token.clear` 仍会尝试修复 NVS。

## USB 串口协议

请求和回复都是以 `@PASSPORT ` 开头、以换行结尾的 JSON 行。命令区分大小写：

- `ping`：返回 `ok`、`device`、`firmware`、`apiVersion`、`deviceId`、
  `tokenState`、`tokenRequired`。
- `wifi.status`：返回原有 Wi-Fi 字段以及同样的身份与 token 字段。
- `wifi.set` 与 `wifi.reset`：保持不变。
- `config.set`：写入通过校验的非空 token。
- `token.clear`：清除 token。
- `notify`：把外部通知入队。
- 其他命令返回 `{"ok":false,"error":"unknown cmd"}`。

`ping` 回复示例：

```json
{
  "ok": true,
  "device": "AI Passport",
  "firmware": "0.4.6",
  "apiVersion": 2,
  "deviceId": "98:c3:77:f6:dd:a8",
  "tokenState": "set",
  "tokenRequired": true
}
```

## 通知队列

外部通知队列容量为 8 条。HTTP `notify` 返回 202 只表示已经入队，不表示已经上屏。
队列满时：

- HTTP 返回 503 与 `notification queue full`。
- 串口 `notify` 返回 `{"ok":false,"error":"queue full"}`。

此时新通知被拒绝，队列中已有通知保持不变。固件不再淘汰最旧通知后仍返回成功。
看板与会话推送使用独立状态，不受该队列策略影响。

## 兼容性

0.4.5 固件缺少 `apiVersion`、`deviceId`、`tokenState`、`tokenRequired` 和
`/api/v1/auth`。客户端必须把字段缺失、`/api/v1/auth` 返回 404 或未知
`apiVersion` 归为固件不支持，不能归为 token 错误。

`tests/test_agent_protocol.c` 覆盖 token 长度与字符边界、失败关闭的 token 状态映射、
鉴权状态分类、串口命令解析、设备 ID 格式化和队列满行为。这些是宿主机测试，
不能替代真机验证。
