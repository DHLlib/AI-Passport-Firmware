<p align="right">
  <a href="agent-board-performance.zh_CN.md">简体中文</a> · <strong>English</strong>
</p>

# Agent Notice Firmware Board Performance Design

This document records the performance design for the Agent Notice board in
`main/agent_board.c` (pure board logic), `main/agent_notify.c` (transport and
service layer), and `main/demo_agent_notify.c` (LVGL UI).

The goal is to reduce CPU work and static RAM while keeping every user-visible
behavior unchanged: 250 ms board updates, the 20 s source TTL, sound cues on
state changes, the 1 s agent-age refresh, the 2.5 s toast, scrolling, and page
switching.

Target hardware: ESP32-C3 with no PSRAM. At the time of this design, the
steady-state free heap was about 43 KB; the implementation removes about 14 KB
of static scratch (see section 6).

## 1. Constraints

- Do not change the public `/api/v1/sessions` request or response semantics, or
  the meaning of the `source`, `session`, and `state` fields.
- Do not change the firmware version policy, partition layout, or build settings
  as part of this work.
- Keep board logic independent of ESP-IDF and LVGL so it remains host-testable.
- Do not trade visible behavior for speed. In particular, keep the 1 s agent-age
  update and the 250 ms board refresh cadence.
- Do not add allocations to the board hot path. The existing LVGL object and
  label allocation behavior is not made worse.
- Do not add content hashes or other fields to the board snapshot. The existing
  `revision` field is the change token used by the UI.

## 2. Bottlenecks confirmed from the code

### 2.1 The polling path rebuilds the board even when nothing changed

`update_timer()` runs every 250 ms and calls `refresh_board()`. That function
calls `agent_notify_get_board()` before comparing `revision`. The getter takes
the board lock and calls `prune_sources_locked()` and
`rebuild_board_locked()` on every call. The UI revision check therefore skips
label updates, but it cannot skip the rebuild itself. The same path runs while
the backlight is off.

The `/api/v1/sessions` write path already rebuilds the board after it updates a
source, so the rebuild done by the polling path is redundant when the data has
not changed. At the same time, the polling path is still needed to expire
sources after their 20 s TTL.

### 2.2 Sorting processes 64 candidates and up to 64 project groups

The board keeps at most 16 sessions, but `agent_board_rebuild()` merges up to
8 sources x 8 sessions = 64 non-idle candidates and sorts all of them before
truncating to 16. Each sort comparison calls `project_rank()` twice, and each
lookup scans the project-rank table, whose unique-key count is the number of
distinct `(source, project)` pairs. That count can also reach 64.

A Python model that mirrors the current comparison logic counts `strcmp` calls
for legal 8 x 8 inputs (candidate and group counts, and counts after replacing
the per-comparison lookup with precomputed ranks):

| Input shape | Candidates / groups | Current path | Precomputed rank + index sort |
|---|---:|---:|---:|
| 8 different projects per source, reverse input order | 64 / 64 | 153,664 | 4,480 |
| Same project for all sessions of a source | 64 / 8 | 22,624 | 2,296 |
| Random project distribution (seed 1) | 64 / 36 | 29,632 | 1,399 |
| Random project distribution (seed 2) | 64 / 32 | 33,069 | 1,382 |

The two orders are identical for the first 16 sessions in all four cases. This
is a string-comparison count, not a device timing measurement, but it shows the
size of the per-comparison rank lookup. Counting only the table above is not a
performance guarantee; the device measurement method is in section 5.

### 2.3 Rebuild scratch storage

The rebuild path uses two static arrays:

| Symbol | Size | Purpose |
|---|---:|---|
| `s_merged` | 64 x 164 B = 10,496 B | A full copy of every candidate session |
| `s_projects` | 64 x 76 B = 4,864 B | Copies of source and project names plus a rank |

Together they hold 15,360 B of static RAM that is used only while rebuilding.
`agent_board_rebuild()` also has a 3,036 B `agent_notify_board_t` local variable
on the caller's stack. When the getter rebuilds from the LVGL task, that stack
cost is paid every 250 ms.

### 2.4 UI redraw that does not follow the data

`refresh_agents()` invalidates every agent ring every second, even when the
running, done, error, and total counts did not change. The ring is a custom
draw callback, so this schedules an arc redraw for every visible source.

`board_cue()` and the row-object creation/destruction are not continuous costs:
`board_cue()` runs only when the UI receives a new revision, and table rows are
created only when the displayed count grows. (Object creation still happens on
every page switch; that is handled in section 3.3.)

## 3. Design

### 3.1 Make expiry, not polling, trigger board rebuilds

`agent_board_prune()` returns `true` when it clears at least one source. The
locked service helper in `agent_notify.c` rebuilds the board only when that
return value is true. All current callers use the helper: the UI getter, the
session update request, and the presence request.

`agent_notify_get_board()` then only prunes, copies the current board, and
recomputes source statistics. It no longer performs an unconditional rebuild.
Because the write path already rebuilds after a session update, and every prune
that removes a source triggers a rebuild, the board stays current while the
periodic query becomes cheap.

This keeps the following behavior:

- The 20 s TTL is still enforced on the next query or push, within the same
  250 ms window as before.
- Every write that changes visible content still rebuilds and advances
  `revision` only when the content changes.
- The UI still sees the 250 ms update latency, the same sound cues, and the same
  page-switch behavior.
- When there is no write and no source expiry, the polling path does no board
  merge or sort at all.

### 3.2 Sort candidate indexes and precompute project ranks

The rebuild uses compact candidates instead of copies of whole sessions:

```c
typedef struct {
    uint8_t source;
    uint8_t session;
    uint8_t group;
    uint8_t rank;
} board_candidate_t;

typedef struct {
    const char *source;
    const char *project;
    uint8_t rank;
} board_group_t;
```

The rebuild proceeds in these steps:

1. Scan the 8 x 8 source/session grid, skip idle sessions, and record only
   `(source index, session index)` pairs.
2. Group the candidates by the same `(source name, project)` key as before. A
   group stores pointers to strings that already live in the source snapshots;
   it does not copy the strings. The group rank is the minimum state rank of all
   candidate sessions in the group.
3. Assign each candidate its group index and final group rank.
4. Insertion-sort the candidate array with the existing key order:
   group rank, source name, project, state rank, session label, id.
5. Copy only the first `min(total, AGENT_NOTIFY_SESSION_MAX)` sessions into the
   output board and fill their `source` field.

The comparator is identical in meaning to the old one. Only the per-comparison
`project_rank()` lookup and the 164-byte struct moves are removed. Replacing the
comparison algorithm with project buckets plus a state counting sort would not
preserve the key order, so that alternative is intentionally not used.

`board_copy_text()` uses a bounded single-pass copy instead of `snprintf`, while
keeping the same truncation and NUL-termination behavior.

Memory after the change:

| Storage | Before | After |
|---|---:|---:|
| `s_merged` + `s_projects` | 15,360 B | 0 B |
| Candidate and group scratch | 0 B | about 1 KB |
| Session data copied per rebuild | up to 64 x 164 B | up to 16 x 164 B |
| Pure-logic changes | n/a | none outside `agent_board.c` |

The project table is still bounded by 64 groups. The implementation must not
assume that there are at most 8 projects.

### 3.3 Targeted UI changes

- Invalidate an agent row's ring only when its `total`, `running`, `done`, or
  `error` count changes. Keep the 1 s refresh for the age text, so the visible
  age display and the 5 s color threshold are unchanged.
- Keep row objects across page switches instead of destroying and recreating
  them. Rows are still created lazily as data requires them, and the screen
  deletion in the demo exit path still releases them. The agent page remains a
  hidden container while the session page is active, and vice versa.
- Do not make the agent page refresh every 2-5 seconds. Its refresh rate is part
  of the visible experience.
- Do not pre-create all 16 session rows and all 8 agent rows. That increases
  steady-state heap use and initial screen work for rows that may never appear.

### 3.4 Rejected alternatives

The following were evaluated and rejected for this change:

- **A content hash or field summary in the board**: `revision` already provides
  the change signal. A hash would add fields, copies, and compute work, and it
  still cannot avoid the rebuild without maintaining a separate dirty marker.
- **Hashing inside `agent_board_equal()`**: equality is checked once at the end
  of a rebuild; the comparison cost is negligible next to the rebuild itself.
- **O(1) source lookup, bitmaps, or hash tables**: there are only 8 sources and
  each lookup is a few short string comparisons. HTTP parsing and network work
  dominate that path.
- **Lazy TTL cleanup with a heap or sorted list**: prune is 8 comparisons and is
  the trigger that detects source expiry. It should stay on the query path.
- **Audio-cue hash table**: `board_cue()` runs only on revision changes and
  compares at most 16 sessions. The added structure is not justified.
- **Shrinking the merge buffer and truncating to 16 before sorting**: the board
  shows the 16 highest-priority sessions. Truncating before the full sort would
  show the first 16 candidates instead. Sorting must happen first.
- **Down-frequency agent refresh**: this would visibly delay "N seconds ago"
  text and the 5 s color threshold.

Compile-optimization level and power-management/tick changes are separate
decisions. They affect the whole firmware and are not part of this board
change.

## 4. Behavioral guarantees

- `/api/v1/sessions` request/response fields and semantics are unchanged.
- Source slots are still full at 8 and sessions at 8 per source; idle sessions
  are still filtered out.
- TTL cleanup still clears a source after 20 s without a report.
- The board still shows at most 16 sessions in the same sort order:
  project rank, source, project, state, session label, id.
- Sound cues still fire only when a displayed session's state changes.
- No new tasks, timers, or hot-path heap allocations are introduced.

## 5. Validation

### 5.1 Host tests

`tests/test_agent_board.c` covers:

- `agent_board_prune()` reports whether it cleared a source, and the no-op case
  returns false.
- The full sort key order (rank, source, project, state, session, id).
- A 64-candidate, 64-group worst-case input, including the truncation to the top
  16.
- A reference comparison against an independent implementation of the old sort
  order, with randomized inputs.
- Existing TTL, source-slot, invalid-count, equality, and revision behavior.

### 5.2 Static checks and build

Run the repository checks and the host tests through the complete static gate.
Build the firmware with ESP-IDF 5.5.3 and confirm the binary and static RAM
changes. These are automated gates, not hardware acceptance.

### 5.3 Device checks

After flashing an approved build, verify:

- A fixed 8-source x 8-session payload with distinct projects per source, and an
  idle 60 s interval, comparing board latency and `agent_notify` cost before and
  after. The busy interval must contain the 64-group construction.
- `/api/v1/health` currently exposes `free_heap` only. Minimum-ever free heap,
  largest free block, and task stack high-water marks are not exposed by the
  current public API; capturing them requires a temporary diagnostic build
  (keep any added diagnostic counters out of the public protocol). A single
  `free_heap` sample is not a CPU or fragmentation measurement.
- 20 s TTL expiry, 250 ms board updates, 1 s agent ages, the 5 s age color
  threshold, the 2.5 s toast, audio cues, scrolling, page switching, menu exit
  and re-entry, wake-from-screen-off, and a long interleaved run for heap and
  largest-block stability.
- The 9th source is rejected while all 8 slots are occupied.

`free_heap` alone does not prove that CPU consumption dropped. The getter and
rebuild paths must be timed or counted on the device, and the UI behavior above
must be checked separately.

## 6. Implementation status

The design in sections 3.1-3.3 is implemented in `main/agent_board.c`,
`main/agent_notify.c`, and `main/demo_agent_notify.c`. The rebuild scratch is now
about 1 KB, down from 15,360 B. Build, host-test, device-test, and remaining
check results are reported separately with the change that carries this
revision. This document defines the design and the required evidence; a
successful build is not hardware validation.
