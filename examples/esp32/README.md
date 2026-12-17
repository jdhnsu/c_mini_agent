# c_mini_agent ESP-IDF Example

基于本地 ESP-IDF 6.1 为 `c_mini_agent` 提供的 ESP32 系列适配与串口对话 UI 示例。

## 特性

- 兼容 `esp32s3`、`esp32`、`esp32c3`、`esp32c6` 等 ESP-IDF 目标芯片（`idf.py set-target`）
- 流式 HTTPS 请求（`esp_http_client` + `esp_crt_bundle` + Chunked Transfer-Encoding），不物化完整请求/响应体
- 统一支持 OpenAI / DeepSeek / Anthropic / Gemini 协议与多轮 ReAct 工具调用
- 内置安全只读设备工具：`get_device_info`、`get_uptime`
- 彩色 ANSI 流式串口 UI + 交互式 REPL，支持 `/wifi`、`/profile`、`/key`、`/model`、`/url`、`/proto`、`/reset` 等命令并将配置持久化到 NVS
- 自动嵌入项目根目录的 `mini_agent.ini`（若不存在则回退到 `mini_agent.example.ini`）

## 编译与烧录

在 Windows PowerShell 中激活本地 ESP-IDF 6.1 环境并编译（默认示例目标为 `esp32s3`，也可切换为 `esp32` 等）：

```powershell
# 若通过 EIM 安装，使用 EIM PowerShell profile（或标准 export.ps1）：
. C:\Espressif\tools\Microsoft.v6.1.PowerShell_profile.ps1
cd examples\esp32

# 选择目标芯片（默认 esp32s3，可按需改为 esp32 / esp32c3 / esp32c6）
idf.py set-target esp32s3

# 可选：配置默认 Wi-Fi、Profile、API Key 覆盖
idf.py menuconfig

# 编译
idf.py build

# 烧录并打开串口交互界面
idf.py -p COMx flash monitor
```

## 串口常用命令

- `/help`：显示全部命令
- `/wifi <ssid> [password]`：连接 Wi-Fi 并保存到 NVS
- `/profiles` / `/profile <name>`：查看或切换 `mini_agent.ini` 中的配置档案
- `/key <api_key>`：设置并保存 API Key
- `/model <model>`：切换模型名
- `/url <base_url>`：切换接口地址（支持 `https://` 与局域网 `http://`）
- `/proto <openai|anthropic|gemini>`：切换协议类型
- `/info`：查看 Wi-Fi、模型配置与剩余堆内存
- `/reset`：清空上下文对话历史
- `/clear`：清屏
