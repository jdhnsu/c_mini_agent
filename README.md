# c_mini_agent

平台无关的 **Mini Agent 核心**，纯 **C99**，一套代码面向 **Windows / macOS / Linux**
与 **边缘 MCU（ESP32 / STM32）**。采用 **Sans-I/O** 架构：核心与网络彻底解耦，
通过“推-拉”接口交互，全部内存由外部注入，**零 malloc**。

当前核心为纯 Sans-I/O C99，并已包含可裁剪的 OpenAI / Anthropic / Gemini
协议适配层和 Linux `libcurl` HTTPS 宿主。核心静态库仍不依赖 OS 或网络库。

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
- **Provider 兼容层**：统一三大协议的请求、SSE/JSON 增量和工具调用。
- **通用配置**：纯 C 解析 INI 风格 profile；MCU 可直接读取 Flash 中的配置文本。
- **Linux 流式传输**：复用 libcurl 连接，流式上传 FIFO、流式推送 SSE，不物化
  完整请求/响应。
- **三条红线**：零隐式依赖 / 严控栈空间（最深链 ~1.2KB）/ 定宽整数 + unsigned char。

## 构建与测试

```sh
make test     # 编译并运行全部测试（ASan + UBSan）
make bench    # 性能基准（vs jsmn / cJSON，需 third_party/）
make          # 静态库 build/libminiagent.a
make api-client # Linux HTTPS 客户端（需要 libcurl development headers）
make test-http  # 本机 Mock HTTP，覆盖三种 provider
make tui        # Linux 终端聊天界面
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
src/       纯 C 核心实现
src/compat/        Provider 协议、流式 JSON writer、纯配置解析
src/platform/      OS/网络宿主实现（当前为 Linux/libcurl）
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

## Provider 配置与真实调用

配置可保存为 `mini_agent.ini`，或通过 `MA_CONFIG` 指定路径：

```ini
[openai]
protocol = openai
base_url = https://api.openai.com
model = gpt-4o-mini
api_key_env = OPENAI_API_KEY
max_tokens = 1024

[anthropic]
protocol = anthropic
base_url = https://api.anthropic.com
model = claude-sonnet-4-5
api_key_env = ANTHROPIC_API_KEY

[gemini]
protocol = gemini
base_url = https://generativelanguage.googleapis.com
model = gemini-2.5-flash
api_key_env = GEMINI_API_KEY
```

`protocol=openai` 也可用于 OpenRouter、DeepSeek、Azure 或私有兼容网关。使用
`path` 改请求路径，`auth_header` / `auth_prefix` 改鉴权方式，并可重复
`header = Name: value`（最多 4 个）。路径中的 `{model}` 会被替换；Gemini 默认
端点为 `/v1beta/models/{model}:streamGenerateContent?alt=sse`。

```sh
export OPENAI_API_KEY=...
make api-client
./build/api_client openai "用一句话介绍你自己"

# 交互式终端：
./build/mini-agent-tui deepseek
```

TUI 默认使用 `MA_PROFILE` 或 `deepseek` 等命令行 profile。交互过程中支持
`Enter` 发送、`Alt+Enter` 换行、方向键调取输入历史、`PgUp/PgDn`
滚动、`End` 回到最新消息、`Esc` 取消进行中的请求、`Ctrl+C` 退出。流式请求使用
非阻塞 `curl_multi`，网络等待期间仍可处理键盘事件。

MCU 无需文件系统：将同一格式作为 `const char[]` 放进 Flash，直接调用
`ma_config_parse()`；`src/platform/` 下才是宿主与网络代码。

完整样例见 `mini_agent.example.ini`。

## 后续平台扩展

围绕同一 profile / endpoint / Sans-I/O agent 接入：
- Linux：已实现 `ma_http_linux`（libcurl）。
- Linux TUI：已实现 `mini-agent-tui`；Windows/macOS 终端后端目录已保留。
- Linux TUI 使用内置的 [termbox2](third_party/termbox2/) cell-buffer 后端，
  负责 Unicode 输入事件、resize、双缓冲绘制和终端恢复，不再手写 ANSI 重绘。
- Assistant 消息支持轻量 Markdown：标题、列表、引用、粗体、行内/围栏代码、
  链接和水平线；原始内容保留在 transcript 中。
- Linux Agent 注册 `bash / read_file / list_dir / search_text`。Bash 采用
  fork/exec、非阻塞管道、进程组超时/取消和有界输出；TUI 显示运行中工具卡片。
  当前构建没有工具审批机制，只有在可信本机工作区中运行。
- Windows / macOS：复用 libcurl，或适配 WinHTTP / Secure Transport。
- MCU：lwIP + Mbed TLS / BearSSL（裁剪 CA 与 TLS 缓冲）；超低内存芯片可经局域网
  代理网关卸载 TLS 与托管 API Key。
