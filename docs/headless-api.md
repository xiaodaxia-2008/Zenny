# Headless API

`ZennyCLI` is a standalone HTTP host for the Qt-independent core. Open
`http://127.0.0.1:8767/ui` to chat, configure the selected LLM provider and
common settings, or control recording. The page is served by the executable;
it sends LLM requests through the service, and the configured API key is never
returned to the page. By
default it listens on `127.0.0.1:8767` (the port is configurable). The service
rejects cross-origin browser requests by default and accepts only `Host: 127.0.0.1:8767` or
`Host: localhost:8767`. This protects the local service from browser-based
cross-origin access; it is not an authentication mechanism and must not be
exposed on a network interface.

The GUI uses the same HTTP runtime. Its configured host must be a loopback IP
address; older settings such as `0.0.0.0` must be changed to `127.0.0.1` or
`::1`. Browser-origin requests are rejected by default. The CLI's explicit
`--allow-origin` option is not currently exposed in the GUI.

The CLI accepts an explicit data root and port:

```sh
ZennyCLI --root /path/to/zenny --port 8767
ZennyCLI --root /path/to/zenny --config-file /etc/zenny/config.json
ZennyCLI --root /path/to/zenny --validate
ZennyCLI --root /path/to/zenny --print-state
```

`--root` must contain `resources/misc/config.json` (otherwise embedded defaults are used). User configuration is stored in the per-user AppData directory shared with the GUI (`%APPDATA%\ZenShawn\Zenny\config.json` on Windows, `~/.local/share/ZenShawn/Zenny/config.json` on Linux, `~/Library/Application Support/Zenny/config.json` on macOS, or `$ZENNY_DATA_DIR/config.json`), unless `--config-file` or a legacy `<root>/zenny-data` directory is present. If no root is provided, the service checks the current directory, then the executable directory, and then the installed `share/zenny` directory next to `bin`. The user configuration file is created on the first successful update, so a clean data directory works without a pre-existing user config.

After `cmake --install`, the installed `bin/ZennyCLI` automatically finds
`<install-prefix>/share/zenny` when started from another directory.
The install includes the OCR and SenseVoice models, and includes the CampPlus
speaker and Silero VAD model directories when they exist at install time.
The root is also the default location for writable `zenny-data`; use
`--config-file` and `--history-file` to place user data elsewhere if needed.

History is stored in `history.db` next to the selected configuration file.
Use `--history-file /path/to/history.db` to select another database; pointing
it at the GUI's history database lets both applications use the same records.
Successful non-empty file, streaming, and microphone transcriptions are saved.
The GUI normally uses its platform application-data directory; set
`ZENNY_DATA_DIR` to select another directory for its configuration, history,
logs and downloaded models.

The Windows GUI API integration test is opt-in. With the OCR model installed,
set `ZENNY_TEST_GUI_API=1` and run `ctest --test-dir build/tests -R ZennyGuiApiIntegration --output-on-failure`. It uses a temporary data directory and skips when another GUI instance is running.

The service runs in the foreground. Ctrl+C or SIGTERM stops accepting requests
and waits for active requests to finish (up to their configured request
timeouts). `--validate` loads and validates configuration without starting the
server; `--print-state` prints only the public settings view.

Browser access is disabled by default. To allow a web interface hosted at a
specific origin, start the service with `--allow-origin http://localhost:3000`.
The value must match the browser's Origin header exactly; the service still
binds only to a loopback address. An allowed origin can call the configuration
and other API operations, so select only an origin you control.

On Windows, the configured `triggerHotkey` is registered at startup: one
press starts microphone capture and another stops it and runs recognition.
The selected processing mode can add LLM polishing and OCR context. The
result is available through `/api/recording`; on Windows a hotkey-triggered
result is also typed into the focused application. API-triggered recordings
return text without typing it. Use `--no-hotkey` to disable registration.
The selected processing mode is configured in the application settings.
On Windows, `revisionHotkey` revises the selected text of the focused control:
the service copies the selection and gathers window context from the platform
accessibility tree, falling back to OCR when accessibility yields no text. The
selection and context are sent to the configured LLM provider with the current
polishing prompts, and the result is pasted back only after confirming that the
same window, control, and selection are still present. Controls that do not
answer the copy shortcut cannot be revised. `/api/recording` reports
registration failures for both shortcuts as `hotkey_error` and
`revision_hotkey_error`.
Windows recording output honors `useClipboard`, `copyToClipboard`, and
`restoreClipboard`. If clipboard restoration is requested and the current
clipboard contains a format that cannot be safely copied, output reports an
error without replacing the clipboard.
On Linux with X11 or Xwayland, the core can register combinations such as
`Ctrl+Alt+Space`; registration and conflict handling have been checked under
WSLg, but actual key delivery still needs validation. Modifier-only shortcuts
and native Wayland are not supported; macOS registration is not implemented.
Changes to the shortcut are applied while the service is running. Capture
currently uses the default microphone and stores at most 10 minutes of audio.
To verify the physical microphone and local ASR model, set
`ZENNY_TEST_MICROPHONE=1` and run `ctest --test-dir build/headless -R ZennyHeadlessMicrophone --output-on-failure`.
The opt-in test captures 0.6 seconds and uses a temporary configuration and history.
Set `ZENNY_TEST_BROWSER=1` to run the browser test that chats and saves settings
through Chrome, plus `ZENNY_TEST_SELECTION_REVISION=1` and
`ZENNY_TEST_TEXT_INPUT=1` for the Windows control tests; those tests need an
interactive desktop session. `ZennyHttpProxy` verifies that LLM requests use a
local HTTP proxy and runs without extra opt-in.

All responses are JSON and use `Cache-Control: no-store`.

| Method | Path | Behavior |
|---|---|---|
| `GET` | `/health` | Service health and version. |
| `GET` | `/ui` | Built-in browser interface. |
| `GET` | `/api/options` | List recognition models and LLM providers, including model installation status. |
| `POST`, `GET` | `/api/models/install` | Start installation with `{"id":"..."}` and read its progress. |
| `POST` | `/api/models/install/cancel` | Cancel an active model installation. |
| `POST` | `/api/chat` | Chat with the configured LLM using a `messages` array of user and assistant messages. |
| `GET`, `POST` | `/api/config/llm` | Read or update the selected LLM endpoint and model; an omitted API key keeps the existing key. |
| `GET` | `/api/state` | Read exposed application settings. |
| `GET` | `/api/config` | Alias for `/api/state`. |
| `GET` | `/api/tools` | List the supported operations. |
| `GET` | `/api/history` | Read the newest 100 history entries. |
| `POST` | `/api/history/list` | Page through history with `{"offset":0,"limit":100}` (limit 1–1000). |
| `POST` | `/api/history/update` | Update an entry with `{"id":1,"text":"..."}`. |
| `POST` | `/api/history/delete` | Delete an entry with `{"id":1}`. |
| `POST` | `/api/history/clear` | Delete all history with `{"confirmed":true}`. |
| `POST` | `/api/transcribe` | Transcribe WAV, MP3, M4A or another FFmpeg-supported audio body using the selected ASR preset. |
| `POST` | `/api/transcribe/stream/start` | Start one Paraformer streaming session. |
| `POST` | `/api/transcribe/stream/audio` | Send a 16 kHz mono PCM16 little-endian chunk (`application/octet-stream`, up to 30 seconds); returns partial text. |
| `POST` | `/api/transcribe/stream/finish` | Finish the active session and return final text. |
| `POST` | `/api/transcribe/stream/cancel` | Discard the active streaming session. |
| `POST` | `/api/ocr` | Recognize PNG, JPEG, or BMP image bytes and return text and bounding rectangles. |
| `POST` | `/api/diarize` | Detect speaker segments in an audio file body; requires the CampPlus model and FFmpeg on PATH. |
| `GET` | `/api/recording` | Recording state, last transcription, and hotkey registration errors. |
| `POST` | `/api/recording/start` | Start the default microphone at 16 kHz mono PCM16. |
| `POST` | `/api/recording/stop` | Stop capture and return the transcription. |
| `POST` | `/api/speech` | Synthesize `{"text":"...","speed":1.0}` using the configured speech provider. |
| `POST` | `/api/ocr/context` | Capture the window under the cursor and run OCR (Windows and Linux X11/Xwayland). |
| `POST` | `/api/polish` | Polish JSON `{"text":"...","context":"..."}` using the configured LLM. Set `capture_context` to true to obtain OCR context from the window under the cursor. |
| `POST` | `/api/config` | Apply a non-empty JSON object of settings. |
| `POST` | `/api/config/reset` | Reset settings when body is `{"confirmed":true}`. |

Configuration updates accept `Content-Type: application/json` (optional
parameters such as `charset=utf-8` are allowed). The exposed fields are
`language`, `theme`, `activeMode`, `triggerHotkey`, `revisionHotkey`,
`asrProviderId`, `hotwords`, `useClipboard`, `copyToClipboard`, `restoreClipboard`,
`startMinimized`, `pasteDelayMs`, `overlayOpacity`, `ttsProvider`,
`ttsEdgeVoice`, `ocrEnglishWordsOnly`, `llmProviderId`, `llmSystemPrompt`, and
`llmUserPrompt`. API keys, provider
credentials, model paths, and other private or runtime-only values are never
returned or accepted by this API.

`hotwords` is an array of at most 1000 single-line strings, each at most 256
UTF-8 bytes. Updating it reloads the ASR service on the next recognition.

Updates are validated before persistence. Invalid JSON or values return HTTP
400, an unsupported content type returns 415, an unknown path returns 404,
and a disallowed browser-origin/Host request returns 403. Requests are limited
to 32 MiB bodies and 8 KiB headers, with a five-second read/write timeout.
Connections are served concurrently. Configuration access is serialized by
`ConfigStore`. At most 32 request workers run at once; excess connections are
closed immediately.

Example:

```sh
curl http://127.0.0.1:8767/api/state
curl -X POST http://127.0.0.1:8767/api/config \
  -H 'Content-Type: application/json' \
  -d '{"theme":"dark","overlayOpacity":0.9}'
curl -X POST http://127.0.0.1:8767/api/transcribe \
  -H 'Content-Type: audio/wav' --data-binary @speech.wav
curl -X POST http://127.0.0.1:8767/api/ocr \
  -H 'Content-Type: image/png' --data-binary @image.png
```

The HTTP host and persistent configuration adapter are complete for the
currently exposed settings. The Qt application also uses `ConfigStore` for
defaults merging and atomic persistence, while retaining its typed UI model.
LLM completion, the settings assistant, and model-catalog queries use the
Qt-independent `CprHttpClient` from background QtConcurrent tasks in the GUI
host. The CLI uses the same HTTP client for its polish endpoint; requests honor
the `HTTP_PROXY`/`HTTPS_PROXY` environment of the service process. Model archive
downloads use the shared core downloader. GUI adapters call the core OCR, ASR,
TTS and recording implementations; the GUI and CLI HTTP servers and some
audio and platform paths still have separate implementations. The CLI provides
speech transcription through sherpa-onnx and
PP-OCRv6 image recognition through statically linked ONNX Runtime, Leptonica,
and Clipper2. Models are loaded
lazily from `ROOT/models` or the directory specified by `--models-dir`. ASR
supports the SenseVoice, FunASR Nano, and Streaming Paraformer presets. Select
an existing preset by posting `{"asrProviderId":"..."}` to `/api/config`;
the next recognition reloads the model. Paraformer streaming currently permits
one session per service; finish or cancel it before starting another. Each
session and each decoded file is limited to ten minutes. WAV, MP3 and FLAC
are decoded by the core when supported; other formats, including M4A, require
`ffmpeg` on PATH. Offline inference uses Silero VAD when the optional
`models/sherpa-onnx-silero-vad/silero_vad.onnx` exists, otherwise it uses
silence-based segmentation. Paraformer uses its configured punctuation model
when available. The
speech endpoint accepts `provider` equal to `melo` or `edge` (default comes
from configuration). Melo uses the configured local model and returns WAV;
Edge returns MP3 (`audio/mpeg`). Edge requires internet access. The Edge
transport supports unauthenticated HTTP CONNECT via HTTPS_PROXY; authenticated
proxies are not yet supported. Context-window capture is implemented on Windows
and Linux X11/Xwayland. Linux builds need `pkg-config` and the XCB development
library. If root-window capture is refused, the Linux backend attempts to capture
the window itself, which may omit overlapping windows. Native Wayland and macOS
capture are not implemented.

The Linux desktop capture integration test is opt-in because it creates a
window and briefly moves the pointer. Run it in an X11/Xwayland desktop with
`ZENNY_TEST_DESKTOP_CAPTURE=1 ctest --test-dir build/headless -R ZennyLinuxScreenCapture --output-on-failure`.

## Known limitations

- Windows end-to-end validation of a physical microphone plus hotkey plus text
  insertion into a real target application is still a manual check; the
  automated tests cover capture, recognition, hotkeys, and text input
  separately.
- Modifier-only hotkeys, native Wayland, macOS global shortcuts, and macOS or
  Wayland context capture are not implemented.
- Revision and recording output only work with controls that answer the copy
  or paste shortcuts; applications that block injected input are unsupported.
- Clipboard restoration fails for formats that cannot be copied safely, such as
  bitmaps; output then reports an error instead of destroying the clipboard.
- Model installation is verified with local fixtures; validating it from a
  packaged distribution remains a release check.
