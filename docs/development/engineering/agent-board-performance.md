# Agent Notice 固件性能优化设计

本文档是对 `main/agent_board.c`（看板纯逻辑）和 `main/demo_agent_notify.c`（UI 层）的性能优化方案。目标是在保持看板体验（流畅滚动、状态变化音效、页面切换）的前提下，降低 ESP32-C3 的 CPU 占用与堆内存峰值，延长电池续航。

> 设备当前：ESP32-C3，无 PSRAM，空闲堆约 43 KB（稳态）。每 KB 都宝贵。

---

## 1. 现状与瓶颈

### 1.1 代码结构
- `main/agent_board.c`：多来源会话看板的纯逻辑实现（来源注册、TTL 清理、会话合并、项目排名、排序、差分比较）。
- `main/demo_agent_notify.c`：LVGL UI 层（会话看板页 + Agent 统计页、定时器刷新、音效触发）。

### 1.2 已确认的热路径与开销

| 环节 | 当前做法 | 复杂度 | 问题 |
|---|---|---|---|
| 来源查找 | `agent_board_find_source()` 线性扫描 8 个来源，逐条 `strcmp` | O(8) | 每次推送都执行，字符串比较较重 |
| 来源插入 | `agent_board_pick_slot()` 线性扫描空槽 | O(8) | 新来源接入时走一遍 |
| 会话合并 | 双重循环遍历所有来源和每来源最多 8 条会话 | O(8×8)=O(64) | 上限 16 条，不算大，但可合并为单 pass |
| 项目排名 | `build_project_ranks()` 嵌套循环 | O(会话×项目) | 项目最多 8 个，可接受 |
| 会话排序 | **插入排序** `session_cmp()`，每次比较都重新查项目排名 | O(n²)，n≤16 | 每次比较都有嵌套 `strcmp` + 线性查找，隐藏开销 |
| 差分比较 | `agent_board_equal()` 逐字段 `strcmp` | O(16) 字符串比较 | 每次刷新都走一遍，大部分数据其实不变 |
| UI 刷新 | 定时器 **250ms 轮询**，不管数据变不变都执行 `refresh_board()` | — | **最大持续开销**，空转 CPU |
| 切页 | `destroy_board_rows()` / `destroy_agent_rows()` 再重建 | — | LVGL 对象反复 alloc/free，切页有卡顿 |
| 状态变化音效 | `board_cue()` 嵌套循环比对前后状态 | O(前×后) | 小，但每次刷新都算 |

---

## 2. 优化建议（按优先级排序）

### P0：立即可见，低风险（建议先做）

#### P0-1. 定时器加“早退”退出

**原理**  
`update_timer()` 每 250ms 调用 `refresh_board()`，即使没有新数据也要走一遍 `agent_notify_get_board()` + `agent_board_equal()` + LVGL 标签更新。增加内容哈希或“版本号 + 字段摘要”快速路径：如果本次快照 revision 和内容都没变，且没有 toast 动画在播放，直接返回，不重绘 UI。

**预期收益**  
250ms 轮询的大部分周期从“全量比对 + LVGL 更新”降至“读状态 + 哈希比对”，CPU 占用接近零，功耗下降。

**改动文件**  
- `main/demo_agent_notify.c`：`update_timer()`、`refresh_board()`
- `main/agent_notify.c`（可选）：在 board 结构中增加内容哈希字段

**风险**  
低。早退条件必须保证“数据没变时不漏掉任何可见更新”。

#### P0-2. 字符串拷贝改为 `memcpy`

**原理**  
`board_copy_text()` 当前用 `snprintf(dst, dst_size, "%s", src)` 拷贝短字符串。对小字符串（会话 id、来源名、项目名、会话名），`snprintf` 比 `memcpy` 慢几十倍。

**预期收益**  
每次推送都会拷贝会话数据，`memcpy` 可显著降低单次推送的 CPU 开销。

**改动文件**  
- `main/agent_board.c`：`board_copy_text()`

**风险**  
极低，行为等价。

#### P0-3. 项目排名缓存

**原理**  
`session_cmp()` 里调用 `project_rank()`，而 `project_rank` 每次都线性扫描 `s_projects[]`（最多 8 个项目）。排序前预先给每个会话附带“项目排名”字段，或建固定大小的 `(source, project) → rank` 小表（项目最多 8 个，直接数组索引），排序时直接比预计算好的整数。

**预期收益**  
排序时的字符串比较大幅减少，尤其在会话数接近 16 时收益明显。

**改动文件**  
- `main/agent_board.c`：`build_project_ranks()`、`session_cmp()`

**风险**  
低。只缓存整数，不改业务逻辑。

---

### P1：中等收益，改动适中

#### P1-1. 插入排序 → 项目分桶 + 状态计数排序

**原理**  
当前用插入排序 O(n²)，n 最大 16，且每次比较都要 `strcmp` + 查排名。

改为：
1. 先按“项目”分桶（项目最多 8 个，用小数组或固定桶）。
2. 每个桶内按状态做计数排序（状态只有 4 种：running/error/done/idle，O(n)）。
3. 桶内再按来源名、会话名、id 排序（同桶数据极少，直接插入排序即可）。

总体接近 O(n)，大幅减少字符串比较。

**预期收益**  
会话数接近上限时，排序开销从 O(n²) 降至接近 O(n)。

**改动文件**  
- `main/agent_board.c`：`agent_board_rebuild()` 内部排序逻辑

**风险**  
中。需保证排序稳定性和与现有显示顺序一致（项目优先级 → 来源 → 项目 → 状态 → 会话标签 → id）。

#### P1-2. `agent_board_equal` 加哈希快速路径

**原理**  
给每个会话计算 64 位 FNV-1a 哈希（id + source + project + session + state），存进 board。比较两个 board 时，先比 `count`，再比哈希数组，只有哈希不匹配才落回 `strcmp` 逐字段比较。

**预期收益**  
刷新时大部分情况下数据不变，哈希比较极快，避免大量 `strcmp`。

**改动文件**  
- `main/agent_board.c`：`agent_board_equal()`、board 结构体（`agent_notify.h`）

**风险**  
低。哈希碰撞极小，且有 `strcmp` 兜底。

---

### P2：较大收益，改动较大，谨慎

#### P2-1. 来源查找改为 O(1) 或位图过滤

**原理**  
`agent_board_find_source()` 线性扫描 8 个来源。对 8 个来源不算大，但如果未来扩容，或在中断上下文调用，线性扫描不够好。可改为固定 8 个槽位 + 简单哈希映射（如取前两字符或 CRC8 低 3 位），冲突时线性探测；或维护“已用槽位位图”，查找时只检查位图置 1 的槽。

**预期收益**  
来源查找从 O(8) 降至 O(1) 或 O(已用槽数)，且减少 `strcmp` 次数。

**改动文件**  
- `main/agent_board.c`：`agent_board_find_source()`、`agent_board_pick_slot()`

**风险**  
中。需处理哈希冲突和槽位复用。

#### P2-2. `s_merged` 缩小

**原理**  
`s_merged[AGENT_BOARD_MAX_MERGED]` = 64 个 `agent_notify_session_t`，每个约 168 字节，共约 10.7 KB 常驻 `.bss`。实际上看板只保留前 16 条，可把临时合并缓冲缩小到 16 或 24，节省约 7–9 KB。ESP32-C3 没有 PSRAM，每 KB 都宝贵。

**预期收益**  
降低 `.bss` 占用，提升堆余量。

**改动文件**  
- `main/agent_board.h`：`AGENT_BOARD_MAX_MERGED` 宏
- `main/agent_board.c`：`s_merged`、`s_projects` 声明

**风险**  
低。需确认 16/24 条临时缓冲足够合并所有来源的非 idles 会话（当前每来源最多 8 条、最多 8 个来源，理论最多 64 条，但看板上限 16，可在合并时提前截断到 16）。

#### P2-3. TTL 清理改为“延迟清理”

**原理**  
`agent_board_prune()` 每次都遍历所有 8 个来源检查 `last_seen_us`。改为只在有新推送或心跳时才检查，或维护按 `last_seen_us` 排序的小链表/堆，只检查堆顶是否过期。

**预期收益**  
减少无效遍历，对 8 个来源收益有限，但未来扩容到 16+/32+ 来源时意义明显。

**改动文件**  
- `main/agent_board.c`：`agent_board_prune()`

**风险**  
低。

---

### P3：UI 层优化

#### P3-1. 页面切换对象池化（不 destroy，只 set_visible）

**原理**  
`set_page()` 里 `destroy_board_rows()` / `destroy_agent_rows()` 再重建，导致 LVGL 对象反复 alloc/free，切页有卡顿且易碎片化。

改为在 `build_screen()` 时一次性创建 16 个会话行和 8 个来源行，全部 `set_visible(false)`。切页时只 `set_visible(true/false)`，不 create/delete。数据变化时只更新标签文字和位置。

**预期收益**  
切页几乎零分配，手感更顺滑，避免堆碎片化。

**改动文件**  
- `main/demo_agent_notify.c`：`build_screen()`、`set_page()`、`refresh_board()`、`refresh_agents()`、`destroy_board_rows()`、`destroy_agent_rows()`（可废弃）

**风险**  
中。需确保对象复位正确（位置、文字、可见状态），避免残留数据。

#### P3-2. Agent 页面降频刷新

**原理**  
`update_timer` 在 Agent 页时每 1 秒 `refresh_agents()`（更新“刚刚/秒前”）。如果数据没变，可跳过；或把频率降到 2–5 秒（用户对“5 秒前”和“6 秒前”无感知）。

**预期收益**  
减少 Agent 页打开时的无效刷新。

**改动文件**  
- `main/demo_agent_notify.c`：`update_timer()` 中的 `refresh_agents()` 触发条件

**风险**  
极低。

#### P3-3. `board_cue()` 改为哈希查找

**原理**  
当前 `board_cue()` 是嵌套循环 O(前×后) 检测状态变化来决定播什么音效。给旧 board 的每个会话 id 建小哈希表（最多 16 个），新会话直接 O(1) 查旧状态。

**预期收益**  
每次刷新的音效判定从 O(n²) 降至 O(n)。

**改动文件**  
- `main/demo_agent_notify.c`：`board_cue()`

**风险**  
低。

---

## 3. 建议落地顺序

如果只想改最少的代码、拿最明显的体验提升，建议按这个顺序：

| 阶段 | 任务 | 预期效果 |
|---|---|---|
| 第一阶段 | P0-1 定时器早退 + P0-2 `memcpy` + P0-3 项目排名缓存 | 减少 250ms 轮询开销，单次推送更快 |
| 第二阶段 | P1-1 分桶排序 + P1-2 哈希快速路径 | 数据变化时的刷新延迟进一步降低 |
| 第三阶段 | P2-2 `s_merged` 缩小 + P3-1 对象池化 | 堆余量回升，切页卡顿消失 |
| 第四阶段 | P2-1 来源查找 O(1) + P3-2 Agent 降频 + P3-3 哈希音效 | 未来扩容友好，微调体验 |

每阶段改完后建议重新构建并读取设备 `/api/v1/health` 的 `free_heap`，对比优化前后的空闲堆。

---

## 4. 验证方法

### 4.1 主机端单元测试（无需设备）
固件仓库已有 `tests/test_agent_board.c`，可通过 `./tools/validate.sh --static` 运行。优化 `agent_board.c` 后：
- 确保排序结果与插入排序版本一致（项目优先级 → 来源 → 项目 → 状态 → 会话标签 → id）。
- 确保 `agent_board_equal()` 在数据不变时返回 true，任意字段变化时返回 false。
- 确保 TTL 清理、来源满载拒绝逻辑不变。

### 4.2 设备端验证（需刷机）
1. 烧录优化后固件到 ESP32-C3。
2. 读取 `/api/v1/health` 的 `free_heap`，对比优化前后的空闲堆。
3. 推送 8 个来源 × 8 条会话（共 64 条，看板截断到 16 条），验证看板滚动流畅、Agent 页能切换、来源满载时第 9 个来源被拒绝。
4. 切换会话页 ↔ Agent 页，观察是否有卡顿或残留。
5. 长时间运行（如 1 小时+），观察 `free_heap` 是否持续下降（排查内存碎片/泄漏）。

---

## 5. 约束与红线

- 不修改上游 `FoloToy/ai-passport` 的公开接口语义（`/api/v1/sessions` 请求体、响应字段、`source`/`session`/`state` 字段含义）。
- 不改变固件版本号策略，除非发布新版本。
- 不引入动态内存分配（`malloc`/`free`）在热路径中；LVGL 对象池化除外，且必须在页面退出时全部释放。
- 所有字符串操作需防止缓冲区溢出，保留 `AGENT_NOTIFY_SESSION_ID_MAX`、`AGENT_NOTIFY_PROJECT_MAX` 等长度上限。

---

*文档位置：`docs/development/engineering/agent-board-performance.md`（本文件）。如需实施具体优化，可按 P0 阶段开始，逐项验证后进入下一阶段。*
