# Qt-Independent Core Migration TODO

The current priority is the Windows CLI service and browser interface. Linux and macOS work is deferred to the platform plan below; GUI work is paused.

## Windows CLI and Browser

- [x] Start the core HTTP service and recording hotkey from the CLI; serve chat and settings at `/ui`.
- [x] Support ASR, OCR, LLM polishing, Edge/Melo TTS, model installation, configuration and recognition history through the core service.
- [x] Verify physical microphone capture and recognition; verify Windows hotkey events and Unicode text input separately.
- [x] Integrate agent-sdk-cpp into multi-turn chat using the shared HTTP client; verify mock provider and browser flow.
- [ ] Verify the entire physical hotkey-to-microphone-to-text-insertion workflow in a real target application.
- [x] Register and update the Windows CLI mode-switch shortcut; verify a real shortcut event cycles the saved mode.
- [x] Honor Windows recording output clipboard settings, including restoration of preservable formats.
- [x] Implement the Windows CLI revision shortcut: copy the focused selection, revise it with the configured LLM provider, and paste back only after verifying the same window, control, and selection remain.
- [x] Verify model download cancellation, staging cleanup and retry against an interrupted transfer.
- [x] Validate browser configuration flows through the automated Chrome test: chat, settings round-trip, revision shortcut field, and LLM provider update with the API key preserved.
- [ ] Validate model installation flows from a clean installed distribution; the API test covers installation, cancellation, retry, and staging cleanup with local fixtures.
- [x] Run a clean Windows build and complete test suite: a fresh configure and full rebuild of the Qt application and the headless tree, then the Qt test binary, the opt-in GUI API test, and the full headless suite.
- [x] Verify proxy and provider compatibility: LLM requests follow the service `HTTP_PROXY`/`HTTPS_PROXY`, and the OpenAI-compatible mock provider covers polish, chat, and model listing.
- [ ] Document remaining limitations for the MVP: physical hotkey-to-microphone-to-text insertion in a real target application is not yet exercised end to end.

## Deferred Platform Plan

- [ ] Linux: complete and validate X11 shortcut delivery and text insertion; design and implement native Wayland capture and shortcut support.
- [ ] macOS: implement global shortcuts, context capture and text input, then build and validate on macOS.
- [ ] Resume GUI migration and GUI-specific integration validation after the CLI service is complete.

## Shared Configuration and API

- [x] Connect the Qt application configuration loader and updates to the shared ConfigStore and ApplicationApi.
- [x] Preserve the Qt typed settings, migration behavior, persistence, defaults, and secrets handling while routing disk access through the shared store.
- [x] Make headless configuration/default-file behavior explicit and verify first-write behavior against an absent user file.
- [x] Add integration tests covering configuration changes through both Qt and headless entry points; the opt-in GUI API test persists a configuration update through the Qt application.

## Service Runtime Migration

- [x] Route LLM completion, settings assistant, and model-catalog queries through the Qt-independent `CprHttpClient`; preserve headers, a 60-second timeout, HTTP/error handling, and original-text fallback. Model downloads use the core downloader and Edge TTS has its own core WebSocket transport.
- [x] Add Qt-independent PP-OCRv6 inference to the CLI (`POST /api/ocr`) with PNG/JPEG/BMP input and text bounding boxes.
- [x] Add a Qt-independent ASR service for SenseVoice, FunASR Nano and streaming Paraformer to the CLI, including configured hotwords, punctuation, VAD/silence segmentation, model selection and WAV/FFmpeg audio decoding.
- [x] Adapt the Qt ASR recording and file-recognition flows to the shared core ASR service. Physical microphone and GUI workflow validation remain outstanding.
- [x] Move Edge and Melo TTS synthesis into the Qt-independent core and adapt GUI playback.
- [x] Migrate default OCR context noise filtering to the core and use it from GUI and CLI.
- [x] Route GUI file audio decoding through the shared core native/FFmpeg decoder, preserving source sample rate and channels. AAC stereo and a 601-second file are covered; FFmpeg remains an external executable for formats unsupported by miniaudio.
- [x] Run GUI and CLI HTTP endpoints through the shared core service runtime. GUI configuration and recognition are dispatched to its existing controllers; integration coverage includes configuration persistence and history deduplication. Loopback binding and explicit browser-origin policy now apply to both entry points.
- [ ] Complete core desktop hotkeys for Linux and macOS and context capture for macOS and native Wayland. Linux X11/Xwayland combination hotkeys support registration; WSLg registration and conflict handling pass, but injected key events did not reach the callback. Modifier-only hotkeys and native Wayland remain unsupported. Linux X11/Xwayland capture has been exercised with a WSLg test window; other X11 desktops remain to be validated.
- [x] Integrate MiniaudioCapture into the active recording path, including PCM16 format, lifecycle, callback handoff, and error reporting. Device selection remains the platform default until an explicit selector is added.
- [x] Keep OS-specific hotkey, text-integration and selection-revision implementations behind the core interfaces, with platform sources selected by CMake rather than platform macros in shared source.
- [x] Keep Qt dynamically linked and vcpkg-managed dependencies statically linked with the selected x64-windows-static-md triplet.

## Headless Service

- [x] Complete and document the supported headless API operations needed by clients: state/config reads, validated updates, reset with explicit confirmation, and tool discovery.
- [x] Implement request limits, timeout behavior, loopback binding, Host/origin checks, malformed-request handling, bounded concurrent request handling, and precise JSON media-type validation.
- [x] Add automated socket-level endpoint tests, including valid and invalid configuration updates, origin rejection, secret filtering, and reset behavior.
- [x] Ensure secrets are never returned or accepted by the exposed configuration allowlist; document service startup, data-root, and loopback requirements.

## Verification and Completion

- [x] Build the full Qt application and the standalone CLI/headless target from the configured build directories, including a clean configure and full rebuild of both trees.
- [x] Run all existing tests plus the new core API reset test. Socket-level endpoint coverage remains.
- [ ] Exercise OCR, ASR, TTS, recording, networking, configuration, and UI workflows to confirm behavior is preserved. Automated OCR, ASR-model, TTS, proxy, browser, configuration, text-input, and selection-revision tests pass; a physical microphone-to-hotkey-to-target-application run remains.
- [x] Confirm the headless core and executable do not include or link Qt; inspect the executable dependency tree as part of verification.
- [x] Update user/developer documentation with the current architecture, build instructions, API contract, and remaining platform limitations.
- [x] Stage changes after successful compilation as required by AGENTS.md. Commit creation remains an explicit release action.
