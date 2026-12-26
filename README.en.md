English | [简体中文](README.md)

# ZenVox

ZenVox is a desktop AI and voice studio with text chat, bidirectional voice calls, offline speech recognition, and global dictation shortcuts. It can use screen OCR and an LLM to polish dictation before inserting it into the active app. It also provides local OpenAI-compatible endpoints for speech recognition, text-to-speech, and OCR.

## Features

- **Multi-Engine Offline ASR**: Supports streaming Paraformer, multilingual SenseVoice (zh/en/ja/ko/yue), and FunASR Nano (with hotword boosting).
- **AI Polish & OCR Context Awareness**: Captures the currently focused window and extracts text via PP-OCRv6 as LLM context to improve accuracy on domain terms.
- **Desktop AI Assistant** offers text chat and bidirectional voice calls with access to enabled app settings, shell, and MCP tools.
- **Recognition History** is stored locally in SQLite (`history.db`) and supports search, browsing, copying, editing, and deletion.
- **System Tray** opens the main window on click and offers show, hide, and quit actions in its menu.
- **OpenAI-Compatible Local Service (`http://127.0.0.1:8767/v1`)**: Drop-in local STT, TTS, and OCR endpoints for clients such as Paseo.
- **App Data** retains the existing settings, history, and models. On Windows, the default directory is `%APPDATA%\ZenShawn\Zenny`. Set `ZENNY_DATA_DIR` to use another location.

## Installation

The Windows executable is named `ZenVox.exe`. Earlier releases use `Zenny.exe`. [GitHub Releases](https://github.com/xiaodaxia-2008/ZenVox/releases)

On macOS / Linux, build from source.

## Usage

### 1. Launch & Tray Menu

After launching `ZenVox.exe`, click the tray icon to open the main window. Use the tray menu to show or hide the window or quit the app.

### 2. Global Hotkeys

Customize hotkeys under **Settings → Mode & Hotkeys**.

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

Select a model under **Settings → Speech Engine** and click **Download Model** to install it in the data directory's `models/` folder.

### 4. Local HTTP / OpenAI-Compatible API

Default base URL: `http://127.0.0.1:8767` (OpenAI-compatible base URL: `http://127.0.0.1:8767/v1`; clients requiring an API key can pass any non-empty placeholder such as `zenvox`):

- `GET /v1/models` — List the active ASR model
- `POST /v1/audio/transcriptions` — OpenAI-compatible STT (`multipart/form-data`: `file`, optional `response_format`=`json`\|`text`\|`verbose_json`, optional `language`)
- `POST /v1/audio/speech` — OpenAI-compatible TTS (`application/json`: `input`, optional `voice`, `response_format`=`pcm`\|`wav`\|`mp3`, `speed`)
- `POST /v1/ocr` / `POST /v1/images/ocr` — Local OCR endpoint
- `GET /api/tools` — Discover all native `/api/*` endpoints

> FFmpeg must be available on `PATH` to decode non-PCM16 WAV formats such as MP3 or M4A.

## Build from Source

**Prerequisites:**
- C++23 compiler (MSVC / Clang / GCC)
- [CMake](https://cmake.org/) ≥ 3.21
- [vcpkg](https://github.com/microsoft/vcpkg) (`libarchive`, `spdlog`, `nlohmann-json`, etc.)
- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) v1.13.3 static release archive under `third_parties/sherpa-onnx/` (downloaded automatically during configure if missing)

```powershell
git clone https://github.com/xiaodaxia-2008/ZenVox.git
cd ZenVox
pwsh msvc.ps1 cmake --preset win-release
pwsh msvc.ps1 cmake --build build
.\build\bin\ZenVox.exe
```

## Credits

- [sherpa-onnx](https://github.com/k2-fsa/sherpa-onnx) — Offline ASR and TTS engine
- [Raven](https://github.com/oscar-soirey/Raven) — Desktop UI toolkit

## License

[GNU General Public License v3.0](LICENSE)
