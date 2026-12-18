English | [简体中文](README.md)

# Zenny

A lightweight local voice input tool and speech service. It captures microphone audio via global hotkeys, combines offline ASR, screen OCR context awareness, and LLM post-processing, and automatically injects the result into any application's text field — while also providing a browser-based Web Console and OpenAI-compatible local HTTP endpoints for STT, TTS, and OCR.

## Features

- **Multi-Engine Offline ASR**: Supports streaming Paraformer, multilingual SenseVoice (zh/en/ja/ko/yue), and FunASR Nano (with hotword boosting).
- **AI Polish & OCR Context Awareness**: Captures the currently focused window and extracts text via PP-OCRv6 as LLM context to improve accuracy on domain terms.
- **Built-in Web Console (`http://127.0.0.1:8767/ui`)**:
  - **AI Chat**: Built-in Zenny assistant to inspect or update settings, search/summarize transcription history, and answer Zenny usage & local API questions (`Enter` to send, `Ctrl+Enter` for newline, 100-character input limit, scoped strictly to Zenny).
  - **Recognition History**: Stored locally in SQLite (`history.db`) with keyword search, copy, edit, and delete support.
  - **Configuration**: Organized into cards — **LLM Configuration** (endpoint, model, API key at the top), **Hotkeys** (compact flex layout), **ASR & Processing** (one-click model download/cancel, LLM provider, mode, hotwords, regex replacements), and **TTS & Output Behavior**.
- **System Tray Control**: Left-click opens the Web Console; right-click provides **Open Web Config**, **Open Data Directory**, and **Exit**.
- **OpenAI-Compatible Local Service (`http://127.0.0.1:8767/v1`)**: Drop-in local STT, TTS, and OCR endpoints for clients such as Paseo.
- **AppData Storage**: Writable data (`config.json`, `history.db`, downloaded `models/`, and `zenny-cli.log`) is stored in AppData (`%APPDATA%\ZenShawn\Zenny` on Windows, overridable via `ZENNY_DATA_DIR`), so the executable can be moved or placed in read-only directories safely.

## Installation

On Windows, download the pre-built `ZennyCLI.exe` from [GitHub Releases](https://github.com/xiaodaxia-2008/Zenny/releases) and run it directly.

On macOS / Linux, build from source.

## Usage

### 1. Launch & Tray Menu

Running `ZennyCLI.exe` starts the local service on `127.0.0.1:8767` and adds a system tray icon:
- **Left-click**: Open the Web Console (`http://127.0.0.1:8767/ui`).
- **Right-click**: Open Web Config, Open Data Directory, or Exit.

### 2. Global Hotkeys (Customizable in Web Console)

| Default Hotkey | Action |
|---|---|
| `RightCtrl` (customizable) | Start / stop voice input |
| `Ctrl+Alt+M` | Cycle mode: ASR only → ASR + AI polish → ASR + OCR context + AI polish |
| `Ctrl+Alt+Space` | Revise currently selected text |
| `Ctrl+Alt+P` / `Ctrl+Alt+O` | Stop recording and trigger AI polish / OCR + AI polish (optional) |

### 3. Speech & OCR Models

| Model | Languages | Streaming | Hotwords | Notes |
|---|---|---|---|---|
| **Paraformer** | zh, en | ✅ | ❌ | Real-time streaming, low latency |
| **SenseVoice** | zh/en/ja/ko/yue | ❌ | ❌ | Multilingual high accuracy, offline, very fast |
| **FunASR Nano** | zh, en | ❌ | ✅ | Highest accuracy, hotword correction |
| **PP-OCRv6** | zh, en | — | — | Lightweight local OCR for window context and `/v1/ocr` |

Select a model under **Configuration → ASR & Processing** in the Web Console and click **Install Selected Model** to download it into the AppData `models/` directory.

### 4. Local HTTP / OpenAI-Compatible API

Default base URL: `http://127.0.0.1:8767` (OpenAI-compatible base URL: `http://127.0.0.1:8767/v1`; clients requiring an API key can pass any non-empty placeholder such as `zenny`):

- `GET /v1/models` — List the active ASR model
- `POST /v1/audio/transcriptions` — OpenAI-compatible STT (`multipart/form-data`: `file`, optional `response_format`=`json`\|`text`\|`verbose_json`, optional `language`)
- `POST /v1/audio/speech` — OpenAI-compatible TTS (`application/json`: `input`, optional `voice`, `response_format`=`pcm`\|`wav`\|`mp3`, `speed`)
- `POST /v1/ocr` / `POST /v1/images/ocr` — Local OCR endpoint
- `GET /api/tools` — Discover all native `/api/*` endpoints

> FFmpeg must be available on `PATH` to decode non-PCM16 WAV formats such as MP3 or M4A.

## CLI Options

```powershell
ZennyCLI.exe --root . --validate      # Validate configuration and exit
ZennyCLI.exe --root . --port 8767     # Specify listen port (default: 8767)
ZennyCLI.exe --no-hotkey              # Disable global hotkeys and tray icon
```

See the [Headless API documentation](docs/headless-api.md) for full routes and options.

## Build from Source

**Prerequisites:**
- C++23 compiler (MSVC / Clang / GCC)
- [CMake](https://cmake.org/) ≥ 3.21
- [vcpkg](https://github.com/microsoft/vcpkg) (`libarchive`, `spdlog`, `nlohmann-json`, etc.)
- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) v1.13.3 static release archive under `third_parties/sherpa-onnx/` (downloaded automatically during configure if missing)

```powershell
git clone https://github.com/xiaodaxia-2008/Zenny.git
cd Zenny
pwsh msvc.ps1 cmake --preset win-release
pwsh msvc.ps1 cmake --build build
.\build\bin\ZennyCLI.exe
```

## Credits

- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) — Offline ASR and TTS engine
- [Web Awesome](https://webawesome.com/) — Web Console UI components

## License

[GNU General Public License v3.0](LICENSE)
