# c_mini_agent

平台无关的 **Mini Agent 核心**，纯 **C99**，一套代码面向 **Windows / macOS / Linux**
与 **边缘 MCU（ESP32 / STM32）**。采用 **Sans-I/O** 架构：核心与网络彻底解耦，
通过“推-拉”接口交互，全部内存由外部注入，**零 malloc**。

当前为**第一阶段**：纯 C 核心 + 离线 Mock 闭环（不含网络层）。网络适配在第二阶段
通过极简平台抽象 `connect/send/recv/close/millis` 接入。

## 特性

- **专用高性能 JSON 解析器**：单遍、零分配、零拷贝，针对 OpenAI SSE delta 提取
  定制；任意分片（1/3/7 字节、跨包截断、UTF-8 多字节对齐）合法。实测相对 jsmn
  ~2.4–4x、相对 cJSON ~3–9x（见 `docs/DESIGN.md` 的诚实口径）。
- **ReAct 状态机**：用户输入 → 生成请求 → 解析流式响应 → 执行本地工具 → 再请求，
  全程非阻塞。
- **流式请求构建器**：请求体直接写入 FIFO，可暂停/续传，绝不物化完整大字符串。
- **上下文管理器**：滑动窗口淘汰，`tool_call`/`tool_result` **成对淘汰**，系统提示常驻。
- **事件器**：定长事件环 + 背压，不丢数据。
- **工具管理器**：编译期静态注册（Schema 进 Flash/RODATA），失败自动喂回模型恢复。
- **三条红线**：零隐式依赖 / 严控栈空间（最深链 ~1.2KB）/ 定宽整数 + unsigned char。

## 构建与测试

```sh
make test     # 编译并运行全部测试（ASan + UBSan）
make bench    # 性能基准（vs jsmn / cJSON，需 third_party/）
make          # 静态库 build/libminiagent.a
make clean
```

要求：任意 C99 编译器（gcc/clang）。测试与基准为 PC 端代码（可用 stdio）；
**核心本身只用 `<stdint.h> <stddef.h> <stdbool.h> <string.h>`**。

## 快速上手（平台宿主循环）

```c
ma_agent a;
ma_agent_init(&a, &cfg);                 /* cfg 注入全部缓冲，见 mini_agent.h */
ma_agent_user(&a, (const uint8_t*)"北京天气?", 13);

for (;;) {
    ma_agent_step(&a);
    uint32_t n = ma_agent_read_request(&a, buf, sizeof buf);
    if (n) platform_send(buf, n);        /* 状态机告知请求何时完整 */
    n = platform_recv_nonblock(buf, sizeof buf);
    if (n) ma_agent_feed_response(&a, buf, n);
    ma_event ev;
    while (ma_agent_poll_event(&a, &ev)) handle(ev);
    if (ma_agent_get_state(&a) == MA_STATE_IDLE) break;
}
```

完整可运行示例见 `examples/platform_loop.c`（进程内 Mock 传输，演示接线模式）。

## 目录

```
include/   公共头（数据结构 + 字段约束注释）
src/       核心实现（平台无关）
tests/     test_json / test_sse / test_ctx / test_agent（ASan/UBSan）
bench/     bench.c micro.c
third_party/ jsmn.h cJSON.[ch]（仅基准基线）
examples/  platform_loop.c
docs/      DESIGN.md（Input/Output/State + 四子系统设计 + 约束）
```

## 设计文档

详见 **`docs/DESIGN.md`**：核心 Input/Output/中间 State 数据结构逐字段约束、
loop 循环 / 事件器 / 工具管理器 / 上下文管理器四子系统、JSON 解析器三层设计、
栈预算、性能诚实口径、第二阶段平台接口。

## 第二阶段（待接入）

围绕 `connect/send/recv/close/millis` 分别对接：
- 桌面：POSIX socket / Winsock2 + OpenSSL，或 libcurl。
- MCU：lwIP + Mbed TLS / BearSSL（裁剪 CA 与 TLS 缓冲）；超低内存芯片可经局域网
  代理网关卸载 TLS 与托管 API Key。
