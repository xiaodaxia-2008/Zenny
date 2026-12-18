[English](README.en.md) | 简体中文

# Zenny 语音输入与本地语音服务

轻量级本地语音输入与 AI 语音服务工具。通过全局快捷键采集麦克风语音，结合本地离线语音识别（ASR）、屏幕 OCR 上下文感知与大语言模型（LLM）润色，自动将结果注入任意应用程序的输入框；同时提供基于浏览器的 Web 控制台与 OpenAI 兼容的本地 HTTP 语音识别 / 语音合成 / OCR 服务。

## 核心功能

- **多引擎离线语音识别（ASR）**：内置支持 Paraformer（流式）、SenseVoice（中英日韩粤多语言）、FunASR Nano（支持热词纠偏）。
- **AI 润色与 OCR 上下文感知**：支持截取当前焦点窗口内容并通过 PP-OCRv6 提取文字作为 LLM 上下文，提升专业术语与上下文纠偏准确率。
- **内置 Web 控制台（`http://127.0.0.1:8767/ui`）**：
  - **AI 对话**：内置 Zenny 智能助手，支持查询/修改软件设置、检索与总结识别历史、咨询 Zenny 用法与本地接口（`Enter` 发送、`Ctrl+Enter` 换行，单次输入上限 100 字，仅回答 Zenny 相关问题）。
  - **识别历史**：所有识别结果自动存入本地 SQLite 数据库（`history.db`），支持关键词搜索、浏览、复制、编辑与删除。
  - **配置状态**：按功能卡片聚合展示「当前 LLM 配置」「快捷键设置」「语音识别与处理」「语音合成与输出行为」，支持一键下载/取消模型与实时热更新。
- **系统托盘控制**：Windows 任务栏托盘图标支持左键打开网页配置，右键菜单提供「打开网页配置」「打开数据目录」「退出」。
- **OpenAI 兼容本地服务（`http://127.0.0.1:8767/v1`）**：可供 Paseo 等第三方客户端直接接入本地语音识别（STT）、语音合成（TTS）与 OCR 能力。
- **安全的数据目录**：配置（`config.json`）、历史数据库（`history.db`）、下载的模型（`models/`）与日志（`zenny-cli.log`）统一保存在系统 AppData 目录（Windows 默认 `%APPDATA%\ZenShawn\Zenny`，可通过环境变量 `ZENNY_DATA_DIR` 覆盖），可安全移动或部署可执行文件。

## 安装与运行

Windows 用户可从 [GitHub Releases](https://github.com/xiaodaxia-2008/Zenny/releases) 下载预编译的 `ZennyCLI.exe` 直接运行。

macOS / Linux 用户目前需要从源码编译。

## 使用方法

### 1. 启动与托盘操作

运行 `ZennyCLI.exe` 后，程序会在后台监听 `127.0.0.1:8767` 并在系统托盘显示图标：
- **左键点击托盘图标**：打开 Web 控制台（`http://127.0.0.1:8767/ui`）。
- **右键点击托盘图标**：可选择「打开网页配置」「打开数据目录」或「退出」。

### 2. 全局快捷键（可在 Web 控制台自定义）

| 默认快捷键 | 功能 |
|---|---|
| `RightCtrl`（或自定义组合键） | 开始 / 停止语音输入 |
| `Ctrl+Alt+M` | 循环切换模式：仅语音识别 → 识别并润色 → 识别、截图上下文并润色 |
| `Ctrl+Alt+空格` | 修订当前选中的文字 |
| `Ctrl+Alt+P` / `Ctrl+Alt+O` | 停止录音并直接触发 AI 润色 / OCR+AI 润色（可选） |

### 3. 语音识别与文字识别模型

| 模型 | 语言 | 流式识别 | 热词 | 特点 |
|---|---|---|---|---|
| **Paraformer** | 中、英 | ✅ | ❌ | 流式实时输出，低延迟，适合连续对话 |
| **SenseVoice** | 中英日韩粤 | ❌ | ❌ | 多语言高精度，离线识别，速度极快 |
| **FunASR Nano** | 中、英 | ❌ | ✅ | 精度最高，支持热词纠偏 |
| **PP-OCRv6** | 中、英 | — | — | 本地轻量文字识别，用于屏幕上下文提取与 `/v1/ocr` |

在 Web 控制台的「配置状态 → 语音识别与处理」中选择模型后，点击「安装所选模型」即可自动下载并解压到 AppData 的 `models/` 目录。

### 4. 本地 HTTP / OpenAI 兼容接口

默认监听地址：`http://127.0.0.1:8767`（OpenAI 兼容 Base URL：`http://127.0.0.1:8767/v1`，需要 API Key 的客户端可填写任意非空占位符如 `zenny`）：

- `GET /v1/models` — 获取当前配置的 ASR 模型列表
- `POST /v1/audio/transcriptions` — OpenAI 兼容语音识别（`multipart/form-data`：`file`，可选 `response_format`=`json`\|`text`\|`verbose_json`，可选 `language`）
- `POST /v1/audio/speech` — OpenAI 兼容语音合成（`application/json`：`input`、可选 `voice`、`response_format`=`pcm`\|`wav`\|`mp3`、`speed`）
- `POST /v1/ocr` / `POST /v1/images/ocr` — 本地 OCR 图片文字识别
- `GET /api/tools` — 查看全部原生 `/api/*` 接口列表

> 识别 MP3、M4A 等非 PCM16 WAV 音频文件时，需确保系统 `PATH` 中有可用的 `ffmpeg`。

## 命令行参数

```powershell
ZennyCLI.exe --root . --validate      # 校验配置后退出
ZennyCLI.exe --root . --port 8767     # 指定监听端口（默认 8767）
ZennyCLI.exe --no-hotkey              # 禁用全局快捷键与托盘图标
```

详细接口与参数说明参见 [Headless API 文档](docs/headless-api.md)。

## 从源码构建

**前置要求：**
- C++23 编译器（MSVC / Clang / GCC）
- [CMake](https://cmake.org/) ≥ 3.21
- [vcpkg](https://github.com/microsoft/vcpkg)（管理 `libarchive`、`spdlog`、`nlohmann-json` 等依赖）
- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) v1.13.3 静态发布包（置于 `third_parties/sherpa-onnx/`，不存在时 configure 会自动下载）

```powershell
git clone https://github.com/xiaodaxia-2008/Zenny.git
cd Zenny
pwsh msvc.ps1 cmake --preset win-release
pwsh msvc.ps1 cmake --build build
.\build\bin\ZennyCLI.exe
```

## 致谢

- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) — 离线语音识别与语音合成引擎
- [Web Awesome](https://webawesome.com/) — Web 控制台界面组件

## 许可证

[GNU General Public License v3.0](LICENSE)
