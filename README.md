[English](README.en.md) | 简体中文

# 禅声 ZenVox

桌面 AI 与语音工作台，支持文字对话、双向语音通话、离线语音识别和全局快捷键听写。禅声可以用屏幕 OCR 和大语言模型润色听写内容，并将结果输入当前应用，同时提供 OpenAI 兼容的本地语音识别、语音合成和 OCR 接口。

## 核心功能

- **多引擎离线语音识别（ASR）**：内置支持 Paraformer（流式）、SenseVoice（中英日韩粤多语言）、FunASR Nano（支持热词纠偏）。
- **AI 润色与 OCR 上下文感知**：支持截取当前焦点窗口内容并通过 PP-OCRv6 提取文字作为 LLM 上下文，提升专业术语与上下文纠偏准确率。
- **桌面 AI 助手**：支持文字对话和双向语音通话，可使用已启用的应用设置、Shell 和 MCP 工具。
- **识别历史**：识别结果存入本地 SQLite 数据库（`history.db`），可搜索、浏览、复制、编辑和删除。
- **系统托盘**：点击图标打开主窗口，右键菜单提供显示、隐藏和退出操作。
- **OpenAI 兼容本地服务（`http://127.0.0.1:8767/v1`）**：可供 Paseo 等第三方客户端直接接入本地语音识别（STT）、语音合成（TTS）与 OCR 能力。
- **数据目录**：新版本继续从原有目录读取设置、历史和模型。Windows 默认使用 `%APPDATA%\ZenShawn\Zenny`，也可通过 `ZENNY_DATA_DIR` 指定位置。

## 安装与运行

Windows 可执行文件名为 `ZenVox.exe`，更名前的发行文件仍使用 `Zenny.exe`。[GitHub Releases](https://github.com/xiaodaxia-2008/ZenVox/releases)

macOS / Linux 用户目前需要从源码编译。

## 使用方法

### 1. 启动与托盘操作

运行 `ZenVox.exe` 后，左键点击托盘图标可打开主窗口，右键菜单可以显示或隐藏主窗口，也可以退出应用。

### 2. 全局快捷键

在「设置 → 模式与热键」中自定义快捷键。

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

在「设置 → 语音引擎」中选择模型并点击「下载模型」，应用会将模型安装到数据目录下的 `models/`。

### 4. 本地 HTTP / OpenAI 兼容接口

默认监听地址：`http://127.0.0.1:8767`（OpenAI 兼容 Base URL：`http://127.0.0.1:8767/v1`，需要 API Key 的客户端可填写任意非空占位符如 `zenvox`）：

- `GET /v1/models` — 获取当前配置的 ASR 模型列表
- `POST /v1/audio/transcriptions` — OpenAI 兼容语音识别（`multipart/form-data`：`file`，可选 `response_format`=`json`\|`text`\|`verbose_json`，可选 `language`）
- `POST /v1/audio/speech` — OpenAI 兼容语音合成（`application/json`：`input`、可选 `voice`、`response_format`=`pcm`\|`wav`\|`mp3`、`speed`）
- `POST /v1/ocr` / `POST /v1/images/ocr` — 本地 OCR 图片文字识别
- `GET /api/tools` — 查看全部原生 `/api/*` 接口列表

> 识别 MP3、M4A 等非 PCM16 WAV 音频文件时，需确保系统 `PATH` 中有可用的 `ffmpeg`。

## 从源码构建

**前置要求：**
- C++23 编译器（MSVC / Clang / GCC）
- [CMake](https://cmake.org/) ≥ 3.21
- [vcpkg](https://github.com/microsoft/vcpkg)（管理 `libarchive`、`spdlog`、`nlohmann-json` 等依赖）
- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) v1.13.3 静态发布包（置于 `third_parties/sherpa-onnx/`，不存在时 configure 会自动下载）

```powershell
git clone https://github.com/xiaodaxia-2008/ZenVox.git
cd ZenVox
pwsh msvc.ps1 cmake --preset win-release
pwsh msvc.ps1 cmake --build build
.\build\bin\ZenVox.exe
```

## 致谢

- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) — 离线语音识别与语音合成引擎
- [Raven](https://github.com/oscar-soirey/Raven) — 桌面界面工具包

## 许可证

[GNU General Public License v3.0](LICENSE)
