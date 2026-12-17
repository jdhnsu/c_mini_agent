# Mini Agent 核心设计（第一阶段：纯 C 核心 + 离线闭环）

> 平台无关的 Sans-I/O Agent 核心。一套 C99 代码同时面向 Windows / macOS / Linux
> 与边缘 MCU（ESP32 / STM32）。本文档定义核心的 **Input / Output / 中间 State**
> 数据结构及每个字段的约束，并给出 **loop 循环、事件器、工具管理器、上下文管理器**
> 四个子系统的设计，供后续开发直接对照实现。

---

## 0. 架构总览：Sans-I/O（核心与网络彻底解耦）

核心**不触碰任何网络 / OS API**。它只通过“推-拉（Push-Pull）”接口与外部交互：

```
            INPUT (push)                         OUTPUT (pull)
  ma_agent_user(text)        ──►  ┌──────────────┐  ──►  ma_agent_read_request(buf)
  ma_agent_feed_response(sse)──►  │  ma_agent    │  ──►  ma_agent_poll_event(&ev)
  ma_agent_step()            ──►  │  (纯 C 核心) │
                                  └──────────────┘
                                   全部内存由外部注入
```

平台兼容层（第二阶段）只需实现极简抽象：`connect / send / recv / close / millis`，
把 `read_request` 产出的字节 `send` 出去，把 `recv` 到的字节 `feed_response` 进来。

### 三条红线（已在代码中强制满足，`make test` 用 ASan/UBSan 验证）

| 红线 | 落实方式 | 验证 |
|---|---|---|
| **零隐式依赖** | 核心 `.c` 仅 `#include <string.h>` + 项目头（项目头只含 `<stdint.h> <stddef.h> <stdbool.h>`）；无 `malloc`；无全局可变状态；每个实例完全可重入 | `grep` 审计 + 多实例测试 `test_multi_instance` |
| **严控栈空间** | 无大尺寸局部数组；扫描器解码缓冲 `MA_FAST_DEC_SIZE`（默认 256B，可裁剪）；JSON 解析用显式深度栈而非递归；`-fstack-usage` 实测最深调用链 ≈ 1.2KB | 见 §7 栈预算 |
| **消除平台差异** | 全部定宽整数 `uint32_t/int32_t/int64_t/size_t`；UTF-8 字节一律按 `unsigned char`/`uint8_t` 处理；SWAR 用 `uintptr_t` 自适应 32/64 位 | `-pedantic -Werror` 通过 |

---

## 1. 数据结构：Input / Output / 中间 State

所有结构体定义在 `include/mini_agent.h` 及子系统头文件中，**完全透明**（便于静态
分配与调试探针）。下面逐字段标注约束。

### 1.1 INPUT — 配置 `ma_agent_cfg`（初始化时一次性注入）

> 所有指针必须在 agent 整个生命周期内有效；rodata 字符串（system prompt / model /
> 工具定义）在 MCU 上应放 Flash。`ma_agent_init` 会校验下列下限，违反返回 `MA_ERR_INVAL`。

| 字段 | 类型 | 约束 |
|---|---|---|
| `msg_slots` | `ma_msg*` | 非空；调用方提供的定长数组，长度 = `max_msgs` |
| `max_msgs` | `uint32_t` | **≥ 4**；消息槽环形复用 |
| `text_buf` | `uint8_t*` | 非空；对话文本 arena 底层存储 |
| `text_cap` | `uint32_t` | **≥ 256**；滑动窗口的字节预算 |
| `system_prompt` | `const uint8_t*` | rodata，可为 NULL（=无系统提示）；**不拷贝**，须常驻 |
| `system_len` | `uint32_t` | 0 表示无系统提示 |
| `model` | `const char*` | 非空，NUL 结尾 rodata |
| `tools` | `const ma_tool_def*` | 静态 const 数组（Flash/RODATA）；`tool_count=0` 时可 NULL |
| `tool_count` | `uint32_t` | 工具数量 |
| `tool_out` | `uint8_t*` | 非空；工具结果 scratch |
| `tool_out_cap` | `uint32_t` | **≥ 64** |
| `draft_buf` | `uint8_t*` | 非空；单条 assistant 响应的流式装配区 |
| `draft_cap` | `uint32_t` | **≥ 2048**；内部切分见 §1.4 |
| `req_buf` | `uint8_t*` | 非空；请求体 FIFO 底层存储 |
| `req_cap` | `uint32_t` | **≥ 256**；越大 `step()` 往返越少 |
| `line_buf` | `uint8_t*` | 非空；SSE 单行缓冲 |
| `line_cap` | `uint32_t` | **≥ 256**；一条 SSE data 行必须能装下 |
| `events` | `ma_event*` | 非空；事件环槽数组 |
| `event_cap` | `uint32_t` | **≥ 16** 且 **≥ line_cap/96 + 8**（SSE 背压闸门需要） |

### 1.2 INPUT — 运行时推入

| API | 语义 | 约束 |
|---|---|---|
| `ma_agent_user(a, text, len)` | 开启一个 turn | 仅 `IDLE` 合法；`text` 必须是**合法 UTF-8**、`len>0`、能装进窗口；否则返回 `MA_ERR_BUSY/UTF8/INVAL/FULL` |
| `ma_agent_feed_response(a, data, len)` | 推入 SSE 字节 | 仅 `AWAIT_RESP` 合法；**任意分片**（1/3/7 字节、跨包截断、UTF-8 多字节对齐均合法）；返回已消费字节数，`<len` 表示背压暂停或粘滞错误 |
| `ma_agent_step(a)` | 推进状态机 | 非阻塞；返回 `MA_OK`/`MA_AGAIN`（需再调用）/粘滞错误 |

### 1.3 OUTPUT — 事件 `ma_event`（定长环槽）

> 载荷超过 `MA_EVENT_PAYLOAD`(96B) 会自动拆成多个 `DELTA` 事件。平台必须及时
> `poll_event` 排空；SSE 层在环将满时**背压暂停 feed**，不丢数据。

| 字段 | 类型 | 约束 |
|---|---|---|
| `kind` | `uint8_t` | `ma_evkind`：`DELTA / TOOL_BEGIN / TOOL_END / DONE / ERROR` |
| `tool_idx` | `uint8_t` | `0..MA_MAX_TOOL_CALLS-1`（仅 TOOL_* 有效） |
| `len` | `uint16_t` | `0..96`；`data` 有效字节数 |
| `code` | `int32_t` | `TOOL_END`=结果字节数或 `-ma_status`；`ERROR`=`ma_status`；其余 0 |
| `data` | `uint8_t[96]` | `DELTA`=assistant 内容片段(UTF-8)；`TOOL_*`=工具名；`DONE`=finish reason |

### 1.4 中间 STATE — `ma_agent`（不透明于平台代码，用 API 访问）

| 字段 | 类型 | 约束 / 含义 |
|---|---|---|
| `ctx` | `ma_ctx` | 上下文管理器（§5） |
| `tools` | `ma_tools` | 工具注册表引用（§4） |
| `sse` | `ma_sse` | SSE 解析器（含行缓冲、JSON、路由） |
| `req` | `ma_fifo` | 请求体字节环（单生产者/单消费者） |
| `draft` | `ma_draft` | 当前 assistant 响应流式装配区 |
| `events/ev_head/ev_count/event_cap` | — | 事件环；`ev_count ≤ event_cap` |
| `state` | `uint8_t` | `ma_state`：`IDLE / BUILD_REQ / AWAIT_RESP / EXEC_TOOLS / ERROR` |
| `err` | `uint8_t` | 粘滞 `ma_status`，0=无；置位后进入 `ERROR`，需 `reset` 恢复 |
| `finalized` | `uint8_t` | 当前响应是否已提交进窗口（防重复提交） |
| `turn_seq` | `uint32_t` | 在途 turn 的 user 消息 seq |
| `asst_seq` | `uint32_t` | 已提交 assistant 消息 seq（工具执行期引用，跨淘汰稳定） |
| `exec_idx/exec_count` | `uint8_t` | 工具执行游标，`≤ MA_MAX_TOOL_CALLS` |
| `fin_buf[16]/fin_len` | — | finish_reason 累积（≤16B） |
| `b{phase,sub,tc,mi,ti,pos,slen}` | — | **可恢复请求构建器游标**（FIFO 满时暂停/续传） |
| `turns/tool_runs` | `uint32_t` | 统计 |
| `bytes_in/bytes_out` | `uint64_t` | 统计 |
| `prompt_tokens/completion_tokens` | `int64_t` | 来自 usage |

**`ma_draft` 切分约束**（由 `draft_cap` 决定）：content 占 50%；4 个工具槽各占
剩余的 1/4，每槽 = `id 64B + name 64B + args(余量)`。要求每槽 ≥160B，故
`draft_cap ≥ 2048`。单条 assistant 响应必须装进 draft，否则 `MA_ERR_OVERFLOW`。

### 1.5 中间 STATE — 消息 `ma_msg`（上下文窗口槽）

| 字段 | 类型 | 约束 |
|---|---|---|
| `seq` | `uint32_t` | 单调递增；**跨淘汰/压缩稳定**（工具执行用 seq 引用） |
| `role` | `uint8_t` | `USER / ASSISTANT / TOOL` |
| `tc_count` | `uint8_t` | `0..4`；仅 ASSISTANT；`[0,tc_count)` 槽必须 `name_len>0` |
| `blob_off/blob_len` | `uint32_t` | 整条消息在 arena 的**连续**分配；`off+len ≤ arena.used` |
| `content_off/content_len` | `uint32_t` | UTF-8 文本，**非 NUL 结尾**；len 可为 0 |
| `tc[4]{id,name,args}_{off,len}` | `uint32_t` | 工具调用三元组，偏移相对 arena |
| `tid_off/tid_len` | `uint32_t` | 仅 TOOL；必须引用窗口内某 assistant 的 tool_call id |

---

## 2. 子系统一：loop 循环（`ma_agent_step` + 平台宿主循环）

核心状态机（`src/ma_agent.c`）：

```
  IDLE ──user()──► BUILD_REQ ──step()──► AWAIT_RESP
  AWAIT_RESP ──feed(finish=stop)──► IDLE                (DONE 事件)
  AWAIT_RESP ──feed(tool_calls)──► EXEC_TOOLS ──step()──► BUILD_REQ ──► …
  任意 ──致命错误──► ERROR（粘滞，ma_agent_reset 恢复）
```

* **请求边界**：`BUILD_REQ` 期间请求体仍在生成；当状态变为 `AWAIT_RESP` 且
  `read_request` 返回 0（FIFO 排空），请求体完整。每个 `BUILD_REQ→AWAIT_RESP`
  周期对应一个请求；工具回合自动重复该周期。
* **可恢复构建器**（`src/ma_req.c`）：请求体直接写入 FIFO，逐消息遍历窗口。
  FIFO 满时返回 `MA_AGAIN`，从 `(phase,sub,pos)` 游标续传，**绝不物化完整请求
  字符串**。转义以 ≤6B 原子单元发射，暂停不会切断转义序列。
* **工具执行**：`EXEC_TOOLS` 每次 `step()` 执行一个工具（非阻塞），把结果作为
  TOOL 消息提交回窗口，然后回到 `BUILD_REQ` 发起下一轮请求（ReAct）。

平台宿主循环骨架见 `examples/platform_loop.c`。

## 3. 子系统二：事件器（事件环 + 背压）

* 定长环 `events[event_cap]`，`ma_agent_push_event` 把长载荷拆成 ≤96B 槽。
* **背压闸门**：SSE 派发每条 data 行前调用 `cb->room(user, need)`
  （`need = vlen/96 + 8`）。若事件环空间不足，`ma_sse_feed` **暂停并返回已消费
  字节数**，平台稍后重喂剩余部分。由此既不丢数据也不溢出。
* 工具执行/finish 派发前同样检查环空间，不足返回 `MA_AGAIN`。

## 4. 子系统三：工具管理器（编译期静态注册）

* `ma_tool_def{ name, description, schema, fn, user }` 全部 rodata；`schema` 是
  完整的 parameters JSON 对象字符串，请求时原样嵌入。
* 查找 `ma_tools_find`：线性 `strlen+memcmp`（工具数少，O(n) 足够）。
* **handler 契约**（非阻塞、MCU 安全）：入参 `args` 为连续 UTF-8 JSON（非 NUL
  结尾）；把结果写入注入的 `io->out` 并置 `io->out_len ≤ out_cap`；返回 `MA_OK`。
  返回非 OK 时，核心把错误字符串作为 tool 结果喂回模型（ReAct 自恢复），而非崩溃。
* 并行工具调用上限 `MA_MAX_TOOL_CALLS=4`；流式 `tool_calls` 按 `index` 装配到
  draft 对应槽，`id/name/arguments` 分片追加。

## 5. 子系统四：上下文管理器（滑动窗口 + 成对淘汰）

* **存储模型**：system prompt 为外部 rodata 指针（不拷贝）；消息槽为注入定长环；
  文本为注入线性 arena，每条消息独占一段**连续 blob**。
* **成对淘汰红线**：消息按 turn 分组（USER 起，到下一个 USER 止，含其间所有
  ASSISTANT/TOOL）。压力下淘汰**最旧的整组**，保证 `tool_call` 与 `tool_result`
  永不拆散。最新组（在途 turn）永不淘汰；若它单独装不下，add 返回 `MA_ERR_FULL`。
* **压缩**：淘汰前缀后 `memmove` 下滑存活字节并重定基所有偏移（O(存活字节)）。
* `seq` 跨淘汰稳定，工具执行期用 `ma_ctx_find(seq)` 引用 assistant 消息。

---

## 6. 专用高性能 JSON 解析器（三层）

针对 agent 场景（OpenAI SSE delta 提取）定制，**单遍、零分配、零拷贝**：

1. **`ma_json`（流式 FSM，`src/ma_json.c`）**：真正的逐字节流式解析，任意分片合法
   （字符串/转义/`\uXXXX`/数字/字面量/UTF-8 多字节跨包）。显式深度栈（≤12），
   无递归。转义（含代理对）即时解码为 UTF-8 片段。用于**严格校验**与通用兜底。
2. **`ma_route`（路径路由，`src/ma_route.c`）**：在事件流上做零拷贝定向提取
   （`choices.*.delta.content` 等），FNV 键哈希 + 长度校验，热路径无字符串比较。
3. **`ma_fast`（模式导向快通道，`src/ma_fast.c`）**：热路径。利用“JSON 字符串内
   引号必被转义”这一不变量，用**未转义键标记**（如 `"content":"`）锚定搜索直接
   跳到目标字段；小内容单遍缓冲 + 本地尾部校验确认后才发射（兜底不重复）；
   大内容/工具调用/usage 走结构遍历。字符串扫描用 `memchr`（glibc SIMD）+
   SWAR（`uintptr_t` 自适应），未知子树跳过而非 tokenize。

**正确性保证**：快通道任何异常都回退到 `ma_json+ma_route` 严格解析；“发射后失败”
返回 -2（报错但不再重解析，避免重复事件）。`test_json/test_sse` 覆盖 1/3/7 字节
碎片、跨包截断、UTF-8 对齐、代理对、非法 JSON、深度上限、背压。

### 性能（诚实口径，`make bench`，x86-64 / glibc / -O3）

| 工作负载 | ma_sse | vs jsmn | vs cJSON |
|---|---|---|---|
| A：典型小 SSE chunk（~180B，含 25% 工具调用） | ~80 ns/chunk，~2.2 GB/s | **~2.4x** | **~5.3x** |
| B：大 chunk（8KB 内容、稀疏转义，真实 LLM 输出形态） | ~2.0 µs，~4.2 GB/s | **~4x** | **~3x** |
| 纯内容 delta（最常见） | ~43 ns | ~4–5x | ~9x |

> **关于“10~10000x”的诚实说明**：相对**调优过的通用 tokenizer（jsmn）**在
> 相同小 chunk、快速 x86 上的**纯解析**，任何正确解析器都难以拉开 10x（jsmn 已
> 接近该工作负载的标量极限）——本实现实测 ~2.4–4x。数量级优势出现在：
> (a) 对比 **DOM+malloc 管线（cJSON）/朴素“先拼完整字符串再解析”**，尤其大载荷、
> 多字段、转义密集时（~5–10x 并随规模扩大）；(b) **MCU 上**——cJSON/jsmn+malloc
> 不可用或昂贵，本核心零分配、零拷贝、可直接跑；(c) **流式**——无需缓冲整段响应。
> 基准含 jsmn 与 cJSON 两个真实基线（`third_party/`），可复现。

---

## 7. 栈预算（MCU 红线）

`-fstack-usage` 实测（-O2，64 位；32 位 MCU 更小）：

| 函数 | 栈 |
|---|---|
| `ma_fast_chunk`（含扫描器状态，`dec[256]`） | 432 B |
| `walk_obj` / `walk_arr`（模式遍历，递归深度 ≤ schema 深度 ~4） | 96 / 32 B |
| `extract_str` / `dec_append` | 96 / 96 B |
| `ma_json_feed` | 112 B |
| `ma_agent_step` | 144 B |

最深调用链（结构遍历 + 解码）≈ **1.2 KB**，含 SSE/agent 帧后仍 < 2 KB，
满足 2KB~4KB 小栈。`MA_FAST_DEC_SIZE` 可进一步裁剪；JSON 解析无递归。

## 8. 平台兼容层

核心已就绪，平台侧只需实现：

```c
typedef struct {
    int  (*connect)(void* ud, const char* host, uint16_t port);
    int  (*send)(void* ud, const uint8_t* buf, uint32_t len);
    int  (*recv)(void* ud, uint8_t* buf, uint32_t cap);  /* 非阻塞 */
    void (*close)(void* ud);
    uint32_t (*millis)(void* ud);
} ma_platform;
```

* `src/compat/ma_config.c`、`ma_prov.c`、`ma_req_prov.c` 仍是纯 C；profile 可从 MCU Flash
  文本解析，provider JSON 直接进入核心统一事件入口，不做 canonical JSON 中转。
* Linux 已实现 `ma_http_linux`：`CURLOPT_READFUNCTION` 从 agent FIFO 分块上传，
  `CURLOPT_WRITEFUNCTION` 把 SSE 分片回灌；事件环背压会先排空再重试解析。
* 其他桌面端可复用同一 endpoint/header 生成规则并接 libcurl / WinHTTP。

### 8.1 Tool Runtime

* 同步工具保持原有函数签名；异步工具返回 `MA_AGAIN`，由 `poll` 非阻塞
  推进，`cancel` 负责释放平台资源。
* `MA_EV_TOOL_BEGIN / PROGRESS / END` 是固定大小、可背压的结构化事件。
  `TOOL_PROGRESS` 载荷为有限 stdout/stderr 片段，不作为最终 tool_result。
* 参数通过 `ma_tool_args_*` 按顶层对象字段验证类型、必填项、长度和范围。
* Linux `bash` 使用独立进程组、合并 stdout/stderr、单调时钟 deadline 和
  32 KiB 最大输出；只读工具提供分页读取、目录列表和有限文本搜索。
* 当前版本未实现权限审批。启用 Linux 工具意味着模型可在当前账户下执行
  命令和修改文件，只应在可信工作区使用。
* MCU：lwIP + Mbed TLS / BearSSL（裁剪 CA 与 TLS 缓冲）；超低内存芯片可经局域网
  代理网关卸载 TLS 与托管 API Key。
* 宿主循环：`step → read_request → send → recv → feed_response → poll_event`。

---

## 9. 文件清单

```
include/  ma_common.h ma_json.h ma_route.h ma_fast.h ma_sse.h ma_buf.h
          ma_ctx.h ma_tools.h mini_agent.h
src/      ma_json.c ma_route.c ma_fast.c ma_sse.c ma_buf.c ma_ctx.c
          ma_tools.c ma_req.c ma_agent.c ma_util.c
tests/    test_json.c test_sse.c test_ctx.c test_agent.c   (ASan/UBSan)
bench/    bench.c micro.c        third_party/ jsmn.h cJSON.[ch]
examples/ platform_loop.c
```
