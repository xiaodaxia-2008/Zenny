# ZenVox — Agent Guide

## Build & Run

Requires C++23, the **Raven** UI toolkit (fetched by `cmake/Raven.cmake`), libarchive (vcpkg), spdlog (vcpkg), **sherpa-onnx v1.13.3** static release archive under `third_parties/sherpa-onnx/`. Qt is not used anywhere in the build.

The CMake module `cmake/SherpaOnnxRelease.cmake` downloads the matching Debug/Release archive into `third_parties/sherpa-onnx/` when it is missing (verified by SHA-256) and extracts it into `build/third_parties/sherpa-onnx/`. A pre-placed local archive is used as-is.

kill the `build/bin/ZenVox` process if it's locked before build.

```powershell
pwsh msvc.ps1 cmake --preset win-release --fresh
pwsh msvc.ps1 cmake --build build
.\build\bin\ZenVox.exe
```

### translations

All UI strings live in `resources/i18n/strings.csv` (`key,zh-CN,en`). `resources/ui/*.xml` reference them as `@key`, `src/gui/CMakeLists.txt` embeds the CSV at configure time and `src/gui/main.cpp` loads it with `Rlocale_load_csv("i18n/strings.csv")`.

So adding or fixing a string means: add the row to `resources/i18n/strings.csv`, use `@key` in the XML, rebuild — there is no `*.ts` file and no code-generation target.

## Common Rules
- 特定操作系统相关的代码: 在 src 目录放声明的 .h, 实现全部放在 windows/linux/macos 子文件夹中， 编译时在 cmake 中配置使用哪些源文件，在代码库中禁止使用任何判断平台的宏， 比如 `_WIN32` / `__APPLE__`，第三方库的代码除外。
- 使用相对路径 include 项目里的头文件，如果在子文件夹中，比如 `src/core/windows/voice_overlay.cpp`, 使用 `#include "../voice_overlay.h"`
- 源代码文件本身就是 **UTF-8** 格式，**必须直接使用 UTF-8 原始字符**，严禁使用 `\uXXXX` / `\UXXXXXXXX` 转义序列（如 `🎙` ✅，`\U0001f399` ❌）。
- 所有权定义清晰的场景下，使用 unique_ptr 表示拥有所有权的指针，裸指针默认无所有权；复杂场景下可以使用 shared_ptr/weak_ptr 。
- 使用 clang-format 格式化 .h/.cpp 文件，不要使用它格式化 CMakeLists.txt
- Every modification must be committed immediately after a successful compile; do not wait for a separate confirmation.

## UI assets

Icons are emoji glyphs written directly into the labels of `resources/ui/*.xml` (for example `<Label Text="🤖" TextSize="14"/>`); there is no SVG icon set and no resource compiler. The window/taskbar icon comes from `src/gui/icon.ico`, which `src/gui/CMakeLists.txt` converts into `generated/app_icon_png.h` (embedded PNG) and `generated/zenvox_gui.rc`.

## Local HTTP / OpenAI-Compatible Service

Default listen port: `8767` (`http://127.0.0.1:8767`, OpenAI-compatible base URL: `http://127.0.0.1:8767/v1`, implemented in `src/core/service_runtime.cpp`).
- `GET /v1/models` — list current ASR model
- `POST /v1/audio/transcriptions` — OpenAI-compatible STT (`multipart/form-data`: `file`, optional `response_format`=`json`|`text`|`verbose_json`, optional `language`)
- `POST /v1/audio/speech` — OpenAI-compatible TTS (`application/json`: `input`, `voice`, `response_format`=`pcm`|`wav`|`mp3`, `speed`)
- `POST /v1/ocr` / `POST /v1/images/ocr` — OCR endpoint

## Dependencies

- `Raven` (UI toolkit) is fetched by FetchContent in `cmake/Raven.cmake` at a pinned commit; when no Vulkan SDK is installed it also fetches the Khronos Vulkan-Headers. The first configure needs network access for this.
- `sherpa-onnx` prebuilt binaries are downloaded from the GitHub release archive shown above when missing and extracted into `build/third_parties/sherpa-onnx/`.
- Everything else is installed with vcpkg (`vcpkg.json`, toolchain at `../vcpkg`); Qt is not among them.
- `CMakePresets.json` sets `VCPKG_MANIFEST_INSTALL` to "ON", so a `--fresh` configure verifies/installs the manifest and can take ~15 minutes on a cold cache. Put `"VCPKG_MANIFEST_INSTALL": "OFF"` in `CMakeUserPresets.json` to keep reconfigure fast while `vcpkg.json` is unchanged.
