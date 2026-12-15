<p align="right">
  <a href="agent-notice-protocol.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Agent Notice Device Protocol

This document describes the HTTP and USB serial protocol implemented by the
Agent Notice firmware in `main/agent_notify.c`, with the testable protocol
rules in `main/agent_protocol.c`. It applies to firmware 0.4.6 and later.

## Version and identity

- `apiVersion` is the integer `2`. It is present in
  `GET /api/v1/health`, serial `ping`, and serial `wifi.status`.
- `deviceId` is the device's stable base MAC from eFuse, formatted as six
  lower-case hexadecimal bytes separated by colons, for example
  `98:c3:77:f6:dd:a8`. It is not affected by Wi-Fi state, reboot, or OTA.
- `firmware` is read from the application descriptor built from
  `PROJECT_VER`; 0.4.6 is the current version.
- `tokenState` is `none`, `set`, or `error`.
- `tokenRequired` is `false` only for `tokenState: "none"`; both `set` and
  `error` report `true`.

Only `none` means open access. A failed token read must never be reported as
`none`.

## HTTP endpoints

`GET /api/v1/health` requires no authentication so LAN discovery can work. It
keeps its existing fields and adds the identity fields:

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

`GET /api/v1/status` is unchanged and remains unauthenticated. It does not
expose the token.

`GET /api/v1/auth` is a read-only authentication check protected by the
`X-Passport-Token` request header. It has no notification or other side
effects and returns JSON:

| Condition | HTTP status |
| --- | --- |
| Token matches, or `tokenState` is `none` | 200 with `{"ok":true}` |
| Token does not match or is missing while `set` | 401 |
| `tokenState` is `error` | 503 |

`POST /api/v1/notify` and `POST /api/v1/sessions` use the same token check.
When `tokenState` is `error`, both return 503 with the existing error JSON
shape instead of 401 or 200. Errors use `{"ok":false,"error":"..."}`.

The firmware has no HTTP endpoint that sets or clears the device token.
Token changes happen only over USB serial.

## Token storage and validation

The token is stored in the `passport` NVS namespace under the `token` key. It
must be 1 to 79 bytes of visible ASCII (`0x21` to `0x7E`). Empty values,
whitespace, control characters, non-ASCII bytes, and values longer than 79
bytes are rejected.

- Serial `config.set` validates the token before writing it and returns an
  explicit `{"ok":false,"error":"..."}` reply on failure. An empty token is
  rejected with an instruction to use `token.clear`.
- Serial `token.clear` erases the key. It returns `ok:true` after a successful
  erase or commit, including when the key was already absent, and returns an
  explicit error if NVS cannot be repaired.
- A token value already present in NVS but empty or otherwise invalid is
  treated as `tokenState: "error"`, not as open access.

Token reads are fail-closed. Only `ESP_ERR_NVS_NOT_FOUND` maps to
`tokenState: "none"`. This includes a read-only open returning `NOT_FOUND`
because the namespace does not exist yet, since no token can be stored in that
case. NVS open/read errors and invalid stored values map to
`"error"`, which makes the protected endpoints return 503. Serial
`config.set` and `token.clear` still attempt the NVS repair.

## USB serial protocol

Requests and replies are JSON lines prefixed with `@PASSPORT ` and terminated
by a newline. Commands are case-sensitive:

- `ping`: returns `ok`, `device`, `firmware`, `apiVersion`, `deviceId`,
  `tokenState`, and `tokenRequired`.
- `wifi.status`: returns the existing Wi-Fi fields plus the same identity and
  token fields.
- `wifi.set` and `wifi.reset`: unchanged.
- `config.set`: writes a validated non-empty token.
- `token.clear`: removes the token.
- `notify`: queues an external notification.
- Any other command returns `{"ok":false,"error":"unknown cmd"}`.

Example `ping` reply:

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

## Notification queue

The external notification queue holds 8 entries. HTTP `notify` returning 202
means only that the notification was queued, not that it has been displayed.
When the queue is full:

- HTTP returns 503 with `notification queue full`.
- Serial `notify` returns `{"ok":false,"error":"queue full"}`.

The new notification is rejected and the existing queued notifications are
preserved. The firmware no longer drops the oldest entry while reporting
success. Board and session pushes use separate state and are unaffected by
this queue policy.

## Compatibility

Firmware 0.4.5 lacks `apiVersion`, `deviceId`, `tokenState`,
`tokenRequired`, and `/api/v1/auth`. Clients must treat missing fields, a
404 from `/api/v1/auth`, or an unknown `apiVersion` as firmware support
problems rather than as token errors.

The protocol tests in `tests/test_agent_protocol.c` cover token length and
character boundaries, fail-closed token-state mapping, authentication status
classification, serial command parsing, device ID formatting, and queue-full
behavior. These are host tests; they do not replace hardware validation.
