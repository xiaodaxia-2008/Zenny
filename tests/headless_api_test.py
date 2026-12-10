#!/usr/bin/env python3
"""Smoke-test the standalone HTTP API against a clean data root."""

import json
import sqlite3
import struct
import concurrent.futures
import contextlib
import http.server
import threading
import io
import os
import tarfile
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import wave


def request(base, method, path, body=None, headers=None):
    payload = (None if body is None else body if isinstance(body, bytes)
               else json.dumps(body).encode())
    req = urllib.request.Request(base + path, data=payload, method=method,
                                 headers=headers or {})
    try:
        with urllib.request.urlopen(req, timeout=90) as response:
            return response.status, json.loads(response.read())
    except urllib.error.HTTPError as error:
        return error.code, json.loads(error.read())


def main():
    executable = pathlib.Path(sys.argv[1]).resolve()
    source_root = pathlib.Path(sys.argv[2]).resolve()
    (source_root / "temp").mkdir(exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="zenny-headless-", dir=source_root / "temp") as temporary:
        root = pathlib.Path(temporary)
        defaults = root / "resources" / "misc"
        defaults.mkdir(parents=True)
        shutil.copy2(source_root / "resources/misc/config.json",
                     defaults / "config.json")
        user_config = root / "custom" / "zenny.json"
        validated = subprocess.run(
            [str(executable), "--root", str(root), "--config-file",
             str(user_config), "--validate"],
            check=False, capture_output=True, text=True, encoding="utf-8")
        assert validated.returncode == 0
        assert "configuration is valid" in validated.stdout
        assert not user_config.exists()
        state = subprocess.run(
            [str(executable), "--root", str(root), "--config-file",
             str(user_config), "--print-state"],
            check=False, capture_output=True, text=True, encoding="utf-8")
        assert state.returncode == 0
        assert "apiServerApiKey" not in json.loads(state.stdout)
        requests = []
        archive = io.BytesIO()
        with tarfile.open(fileobj=archive, mode="w:gz") as packed:
            for name, data in (("tiny/model.onnx", b"model"), ("tiny/tokens.txt", b"tokens")):
                entry = tarfile.TarInfo(name)
                entry.size = len(data)
                packed.addfile(entry, io.BytesIO(data))
        archive_bytes = archive.getvalue()
        class LlmHandler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                if self.path == "/slow":
                    self.send_response(200)
                    self.send_header("Content-Length", str(8 * 1024 * 1024))
                    self.end_headers()
                    try:
                        for _ in range(1024):
                            self.wfile.write(b"0" * 8192)
                            time.sleep(0.02)
                    except OSError:
                        pass
                    return
                self.send_response(200)
                self.send_header("Content-Length", str(len(archive_bytes)))
                self.end_headers()
                self.wfile.write(archive_bytes)
            def do_POST(self):
                body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
                requests.append((self.headers.get("Authorization"), body))
                if body.get("stream"):
                    payload = ("data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": '"polished"'}, "finish_reason": "stop"}]}) + "\n\ndata: [DONE]\n\n").encode()
                else:
                    payload = json.dumps({"choices": [{"message": {"content": '"polished"'}}]}).encode()
                self.send_response(200)
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)
            def log_message(self, *_):
                pass
        mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), LlmHandler)
        threading.Thread(target=mock.serve_forever, daemon=True).start()
        user_config.parent.mkdir(parents=True, exist_ok=True)
        user_config.write_text(json.dumps({
            "settings": {"llmProviderId": "custom", "llmUserPrompt": "{{input}} | {{context}}", "ocrEnglishWordsOnly": True, "triggerHotkey": "invalid shortcut", "revisionHotkey": "invalid shortcut"},
            "llmPresets": {"custom": {"endpoint": f"http://127.0.0.1:{mock.server_port}/v1/chat/completions", "currentModel": "test", "apiKey": "test-secret"}},
            "asrPresets": {"test-model": {"name": "Test model", "modelDirName": "tiny", "url": f"http://127.0.0.1:{mock.server_port}/model", "files": {"senseVoiceModelFile": "model.onnx", "tokensFile": "tokens.txt"}}, "slow-model": {"name": "Slow model", "modelDirName": "slow", "url": f"http://127.0.0.1:{mock.server_port}/slow", "files": {"senseVoiceModelFile": "model.onnx", "tokensFile": "tokens.txt"}}}
        }), encoding="utf-8")
        history_file = root / "shared" / "history.db"
        models_dir = root / "models"
        models_dir.mkdir()
        for model in ("sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17", "ppocrv6_small"):
            shutil.copytree(source_root / "models" / model, models_dir / model, copy_function=os.link)
        history_file.parent.mkdir()
        with contextlib.closing(sqlite3.connect(history_file)) as db:
            with db:
                db.execute("CREATE TABLE recognitions (id INTEGER PRIMARY KEY AUTOINCREMENT, text TEXT NOT NULL, created_at TEXT NOT NULL)")
                db.execute("INSERT INTO recognitions (text, created_at) VALUES (?, ?)", ("已有记录", "2025-01-02T03:04:05"))
        env = os.environ.copy()
        env["ZENNY_DATA_DIR"] = str(root / "appdata")
        process = subprocess.Popen(
            [str(executable), "--root", str(root), "--config-file",
             str(user_config), "--history-file", str(history_file), "--models-dir", str(models_dir), "--host", "127.0.0.1"],
            env=env)
        try:
            for _ in range(30):
                try:
                    status, state = request(
                        "http://127.0.0.1:8767", "GET", "/api/state",
                        headers={"Host": "127.0.0.1:8767"})
                    if status == 200:
                        break
                except (urllib.error.URLError, ConnectionError):
                    time.sleep(0.1)
            else:
                raise AssertionError("headless service did not start")
            assert state["success"] is True
            status, choices = request("http://127.0.0.1:8767", "GET", "/api/options",
                                      headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and any(item["name"] == "SenseVoice" and item["installed"] for item in choices["asr"])
            assert any(item["id"] == "custom" for item in choices["llm"])
            assert "test-secret" not in json.dumps(choices)
            status, install = request("http://127.0.0.1:8767", "POST", "/api/models/install",
                                      {"id": "slow-model"}, {"Content-Type": "application/json"})
            assert status == 200 and install["success"]
            progress = {}
            for _ in range(100):
                _, progress = request("http://127.0.0.1:8767", "GET", "/api/models/install")
                if not progress["running"] or progress["received"]:
                    break
                time.sleep(.05)
            assert progress["running"] and progress["received"], progress
            status, _ = request("http://127.0.0.1:8767", "POST", "/api/models/install/cancel", {})
            assert status == 200
            for _ in range(100):
                _, cancelled = request("http://127.0.0.1:8767", "GET", "/api/models/install")
                if not cancelled["running"]:
                    break
                time.sleep(.05)
            assert cancelled["phase"] == "failed" and "cancel" in cancelled["error"], cancelled
            assert not (models_dir / "slow").exists()
            assert not list(models_dir.glob(".zenny-install-*"))
            status, install = request("http://127.0.0.1:8767", "POST", "/api/models/install",
                                      {"id": "test-model"}, {"Content-Type": "application/json"})
            assert status == 200 and install["success"]
            for _ in range(100):
                status, install = request("http://127.0.0.1:8767", "GET", "/api/models/install")
                if not install["running"]:
                    break
                time.sleep(.1)
            assert install["phase"] == "complete", install
            assert (models_dir / "tiny/model.onnx").read_bytes() == b"model"
            assert not list(models_dir.glob(".zenny-install-*"))
            status, _ = request("http://127.0.0.1:8767", "POST", "/api/models/install",
                                {"id": "test-model"}, {"Content-Type": "application/json"})
            assert status == 200
            for _ in range(100):
                _, second = request("http://127.0.0.1:8767", "GET", "/api/models/install")
                if not second["running"]:
                    break
                time.sleep(.1)
            assert second["phase"] == "failed" and "already exists" in second["error"]
            assert (models_dir / "tiny/model.onnx").read_bytes() == b"model"
            with urllib.request.urlopen(urllib.request.Request(
                    "http://127.0.0.1:8767/ui",
                    headers={"Sec-Fetch-Site": "none"}), timeout=5) as page:
                html = page.read().decode("utf-8")
                assert page.headers.get_content_type() == "text/html" and "AI 对话" in html
            browser_headers = {"Origin": "http://127.0.0.1:8767", "Sec-Fetch-Site": "same-origin", "Content-Type": "application/json"}
            status, provider = request("http://127.0.0.1:8767", "GET", "/api/config/llm", headers=browser_headers)
            assert status == 200 and provider["data"]["apiKeyConfigured"] and "test-secret" not in json.dumps(provider)
            status, saved = request("http://127.0.0.1:8767", "POST", "/api/config/llm",
                                    {"endpoint": provider["data"]["endpoint"], "model": "test"}, browser_headers)
            assert status == 200 and saved["success"]
            assert json.loads(user_config.read_text(encoding="utf-8"))["llmPresets"]["custom"]["apiKey"] == "test-secret"
            status, models = request("http://127.0.0.1:8767", "GET", "/v1/models",
                                     headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and models["object"] == "list"
            assert models["data"][0]["id"] == state["data"]["asrProviderId"]
            with socket.create_connection(("127.0.0.1", 8767), timeout=5) as client:
                for part in (b"GET /hea", b"lth HTTP/1.1\r\nHost: 127.0.0.1:8767\r\n", b"\r\n"):
                    client.sendall(part)
                    time.sleep(0.02)
                assert client.recv(256).startswith(b"HTTP/1.1 200")
            with socket.create_connection(("127.0.0.1", 8767), timeout=8) as client:
                client.sendall(b"GET /health HTTP/1.1\r\nHost: 127.0.0.1:8767\r\n")
                assert client.recv(1) == b"", "incomplete request was not closed"
            status, recording = request("http://127.0.0.1:8767", "GET", "/api/recording", headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and recording["hotkey_error"]
            assert recording["revision_hotkey_error"]
            status, updated = request("http://127.0.0.1:8767", "POST", "/api/config", {"triggerHotkey": "", "revisionHotkey": ""}, {"Host": "127.0.0.1:8767", "Content-Type": "application/json"})
            assert status == 200 and updated["success"]
            for _ in range(30):
                status, recording = request("http://127.0.0.1:8767", "GET", "/api/recording", headers={"Host": "127.0.0.1:8767"})
                if not recording["hotkey_error"] and not recording["revision_hotkey_error"]:
                    break
                time.sleep(0.1)
            assert not recording["hotkey_error"]
            assert not recording["revision_hotkey_error"]
            assert "apiServerApiKey" not in state["data"]
            status, health = request(
                "http://127.0.0.1:8767", "GET", "/health",
                headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and health["status"] == "ok"
            status, polished = request(
                "http://127.0.0.1:8767", "POST", "/api/polish",
                {"text": "raw text", "context": "screen context"},
                {"Host": "127.0.0.1:8767", "Content-Type": "application/json"})
            assert status == 200 and polished["text"] == "polished"
            assert requests[0][0] == "Bearer test-secret"
            assert requests[0][1]["messages"][1]["content"] == "raw text | screen context"
            chat_messages = [{"role": "user", "content": "你好"},
                             {"role": "assistant", "content": "你好"},
                             {"role": "user", "content": "继续"}]
            status, reply = request("http://127.0.0.1:8767", "POST", "/api/chat",
                                    {"messages": chat_messages},
                                    {"Host": "127.0.0.1:8767", "Content-Type": "application/json"})
            assert status == 200 and reply["text"] == '"polished"'
            assert requests[-1][0] == "Bearer test-secret" and requests[-1][1]["messages"] == chat_messages
            status, _ = request("http://127.0.0.1:8767", "POST", "/api/chat",
                                {"messages": [{"role": "system", "content": "bad"}]},
                                {"Host": "127.0.0.1:8767", "Content-Type": "application/json"})
            assert status >= 400
            status, polished = request(
                "http://127.0.0.1:8767", "POST", "/api/polish",
                {"text": "raw", "context": "中文 Hello, an world!"},
                {"Host": "127.0.0.1:8767", "Content-Type": "application/json"})
            assert status == 200 and requests[-1][1]["messages"][1]["content"] == "raw | Hello world"
            status, recording = request(
                "http://127.0.0.1:8767", "GET", "/api/recording",
                headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and recording["recording"] is False
            status, result = request(
                "http://127.0.0.1:8767", "POST", "/api/recording/stop", b"",
                {"Host": "127.0.0.1:8767"})
            assert status == 503 and result["success"] is False
            if not (source_root / "models/vits-melo-tts-zh_en/model.onnx").exists():
                status, result = request(
                    "http://127.0.0.1:8767", "POST", "/api/speech",
                    {"text": "hello", "provider": "melo"},
                    {"Host": "127.0.0.1:8767", "Content-Type": "application/json"})
                assert status == 400 and "not installed" in result["message"]
            wav = (source_root / "models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17/test_wavs/zh.wav")
            image = source_root / "docs/imgs/zenny_history_en.png"
            if wav.exists() and (source_root / "models/ppocrv6_small/det.onnx").exists():
                status, asr = request(
                    "http://127.0.0.1:8767", "POST", "/api/transcribe",
                    wav.read_bytes(),
                    {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
                assert status == 200 and asr["success"] and asr["text"]
                multipart = (b'--zenny-boundary\r\nContent-Disposition: form-data; name="file"; filename="speech.wav"\r\n'
                             b'Content-Type: audio/wav\r\n\r\n' + wav.read_bytes() + b'\r\n--zenny-boundary--\r\n')
                status, compatible = request(
                    "http://127.0.0.1:8767", "POST", "/v1/audio/transcriptions", multipart,
                    {"Host": "127.0.0.1:8767", "Content-Type": 'multipart/form-data; boundary="zenny-boundary"'})
                assert status == 200 and compatible["text"] == asr["text"]
                verbose_audio = multipart.replace(b'--zenny-boundary--\r\n',
                    b'--zenny-boundary\r\nContent-Disposition: form-data; name="response_format"\r\n\r\nverbose_json\r\n--zenny-boundary--\r\n')
                status, detail = request(
                    "http://127.0.0.1:8767", "POST", "/v1/audio/transcriptions", verbose_audio,
                    {"Host": "127.0.0.1:8767", "Content-Type": "multipart/form-data; boundary=zenny-boundary"})
                assert status == 200 and detail["text"] == asr["text"] and detail["duration"] > 0
                plain_audio = verbose_audio.replace(b'verbose_json', b'text')
                req = urllib.request.Request("http://127.0.0.1:8767/v1/audio/transcriptions", plain_audio,
                    {"Content-Type": "multipart/form-data; boundary=zenny-boundary"}, method="POST")
                with urllib.request.urlopen(req, timeout=90) as response:
                    assert response.read().decode() == asr["text"]
                oversized_wav = root / "oversized.wav"
                with wave.open(str(oversized_wav), "wb") as output:
                    output.setnchannels(1)
                    output.setsampwidth(2)
                    output.setframerate(8000)
                    output.writeframes(bytes(8000 * 601 * 2))
                status, too_long = request(
                    "http://127.0.0.1:8767", "POST", "/api/transcribe",
                    oversized_wav.read_bytes(),
                    {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
                assert status == 503 and "10 minutes" in too_long["message"]
                status, saved = request("http://127.0.0.1:8767", "GET", "/api/history", headers={"Host": "127.0.0.1:8767"})
                assert status == 200 and saved["entries"][0]["text"] == asr["text"]
                original_text = asr["text"]
                long_wav = root / "long.wav"
                with wave.open(str(wav), "rb") as source:
                    params = source.getparams()
                    frames = source.readframes(source.getnframes())
                with wave.open(str(long_wav), "wb") as output:
                    output.setparams(params)
                    output.writeframes(frames * 4)
                status, long_result = request(
                    "http://127.0.0.1:8767", "POST", "/api/transcribe",
                    long_wav.read_bytes(),
                    {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
                assert status == 200 and len(long_result["text"]) > len(original_text)
                if (source_root / "models/sherpa-onnx-campplus-zh-cn-16k-common/3dspeaker_speech_campplus_sv_zh-cn-16k-common.onnx").exists():
                    status, diarized = request(
                        "http://127.0.0.1:8767", "POST", "/api/diarize",
                        wav.read_bytes(),
                        {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
                    assert status == 200 and diarized["success"] and diarized["segments"]
                    assert diarized["segments"][0]["endMs"] > diarized["segments"][0]["startMs"]
                ffmpeg = shutil.which("ffmpeg")
                if ffmpeg:
                    for suffix, media_type in (("mp3", "audio/mpeg"), ("m4a", "audio/mp4")):
                        converted = root / ("sample." + suffix)
                        subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-i", str(wav), str(converted)], check=True)
                        status, decoded = request(
                            "http://127.0.0.1:8767", "POST", "/api/transcribe",
                            converted.read_bytes(),
                            {"Host": "127.0.0.1:8767", "Content-Type": media_type})
                        assert status == 200 and decoded["text"], (suffix, status, decoded)
                    converted = root / "stereo24.wav"
                    subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-i", str(wav), "-ac", "2", "-ar", "48000", "-c:a", "pcm_s24le", str(converted)], check=True)
                    status, decoded = request(
                        "http://127.0.0.1:8767", "POST", "/api/transcribe",
                        converted.read_bytes(),
                        {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
                    assert status == 200 and decoded["text"]
                status, ocr = request(
                    "http://127.0.0.1:8767", "POST", "/api/ocr",
                    image.read_bytes(),
                    {"Host": "127.0.0.1:8767", "Content-Type": "image/png"})
                assert status == 200 and ocr["success"]
                assert "History" in ocr["text"] and ocr["regions"]
                multipart = (b'--zenny-boundary\r\nContent-Disposition: form-data; name="file"; filename="image.png"\r\n'
                             b'Content-Type: image/png\r\n\r\n' + image.read_bytes() + b'\r\n--zenny-boundary--\r\n')
                for path in ("/v1/ocr", "/v1/images/ocr"):
                    status, compatible = request(
                        "http://127.0.0.1:8767", "POST", path, multipart,
                        {"Host": "127.0.0.1:8767", "Content-Type": 'multipart/form-data; boundary="zenny-boundary"'})
                    assert status == 200 and compatible["text"] == ocr["text"]
                verbose = multipart.replace(b'--zenny-boundary--\r\n',
                    b'--zenny-boundary\r\nContent-Disposition: form-data; name="response_format"\r\n\r\nverbose_json\r\n--zenny-boundary--\r\n')
                status, details = request(
                    "http://127.0.0.1:8767", "POST", "/v1/ocr", verbose,
                    {"Host": "127.0.0.1:8767", "Content-Type": "multipart/form-data; boundary=zenny-boundary"})
                assert status == 200 and details["text"] == ocr["text"]
                assert details["width"] > 0 and details["height"] > 0
                plain = verbose.replace(b'verbose_json', b'text')
                req = urllib.request.Request("http://127.0.0.1:8767/v1/ocr", plain,
                    {"Content-Type": "multipart/form-data; boundary=zenny-boundary"}, method="POST")
                with urllib.request.urlopen(req, timeout=90) as response:
                    assert response.read().decode() == ocr["text"]
                if ffmpeg:
                    for extension, media_type in (("bmp", "image/bmp"), ("jpg", "image/jpeg")):
                        converted_image = root / ("ocr." + extension)
                        subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-i", str(image), str(converted_image)], check=True)
                        status, converted_ocr = request(
                            "http://127.0.0.1:8767", "POST", "/api/ocr",
                            converted_image.read_bytes(),
                            {"Host": "127.0.0.1:8767", "Content-Type": media_type})
                        assert status == 200 and converted_ocr["success"], (extension, status, converted_ocr)
                        assert "History" in converted_ocr["text"] and converted_ocr["regions"], extension
                    screen_bmp = root / "screen.bmp"
                    subprocess.run([ffmpeg, "-nostdin", "-v", "error", "-y", "-i", str(image), "-pix_fmt", "bgra", str(screen_bmp)], check=True)
                    bmp = bytearray(screen_bmp.read_bytes())
                    offset = struct.unpack_from("<I", bmp, 10)[0]
                    width, height = struct.unpack_from("<ii", bmp, 18)
                    assert width > 0 and height > 0 and struct.unpack_from("<H", bmp, 28)[0] == 32
                    stride = width * 4
                    pixels = bytes(bmp[offset:offset + stride * height])
                    bmp[offset:offset + stride * height] = b"".join(
                        pixels[row * stride:(row + 1) * stride]
                        for row in reversed(range(height)))
                    bmp[offset + 3:offset + stride * height:4] = bytes(width * height)
                    struct.pack_into("<i", bmp, 22, -height)
                    status, captured_ocr = request(
                        "http://127.0.0.1:8767", "POST", "/api/ocr", bytes(bmp),
                        {"Host": "127.0.0.1:8767", "Content-Type": "image/bmp"})
                    assert status == 200 and "History" in captured_ocr["text"] and captured_ocr["regions"]
            status, tools = request(
                "http://127.0.0.1:8767", "GET", "/api/tools",
                headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and tools["data"]["diarize"] == "POST /api/diarize"

            def read_state(_):
                status, data = request(
                    "http://127.0.0.1:8767", "GET", "/api/state",
                    headers={"Host": "127.0.0.1:8767"})
                return status, data["success"]

            with concurrent.futures.ThreadPoolExecutor(max_workers=12) as pool:
                assert all(pool.map(read_state, range(24)))
            headers = {"Host": "127.0.0.1:8767", "Content-Type": "application/json"}
            status, updated = request("http://127.0.0.1:8767", "POST", "/api/config", {"llmProviderId": "custom", "llmUserPrompt": "changed {{input}}"}, headers)
            assert status == 200 and updated["data"]["llmUserPrompt"] == "changed {{input}}"
            status, polished = request("http://127.0.0.1:8767", "POST", "/api/polish", {"text": "test"}, headers)
            assert status == 200 and requests[-1][1]["messages"][-1]["content"] == "changed test"
            status, invalid = request("http://127.0.0.1:8767", "POST", "/api/config", {"llmProviderId": "missing"}, headers)
            assert status == 400 and not invalid["success"]
            status, updated = request("http://127.0.0.1:8767", "POST", "/api/config", {"ttsProvider": "melo", "ttsEdgeVoice": "en-US-AriaNeural", "ocrEnglishWordsOnly": False}, headers)
            assert status == 200 and updated["data"]["ttsProvider"] == "melo" and updated["data"]["ttsEdgeVoice"] == "en-US-AriaNeural" and updated["data"]["ocrEnglishWordsOnly"] is False
            status, updated = request("http://127.0.0.1:8767", "POST", "/api/config", {"llmUserPrompt": "{{input}} | {{context}}"}, headers)
            assert status == 200
            status, polished = request("http://127.0.0.1:8767", "POST", "/api/polish", {"text": "raw", "context": "config.json 正 在 识 别 Zenny Zenny"}, headers)
            assert status == 200 and requests[-1][1]["messages"][-1]["content"] == "raw | config.json config Zenny 正在识别", requests[-1]
            status, invalid = request("http://127.0.0.1:8767", "POST", "/api/config", {"ttsProvider": "invalid"}, headers)
            assert status == 400 and not invalid["success"]
            status, updated = request("http://127.0.0.1:8767", "POST", "/api/config", {"hotwords": ["语音", "Zenny"]}, headers)
            assert status == 200 and updated["data"]["hotwords"] == ["语音", "Zenny"]
            status, invalid = request("http://127.0.0.1:8767", "POST", "/api/config", {"hotwords": ["bad\nword"]}, headers)
            assert status == 400 and not invalid["success"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/history/list", {"offset": 0, "limit": 100}, headers)
            assert status == 200 and any(entry["text"] == "已有记录" for entry in result["entries"])
            history_id = next(entry["id"] for entry in result["entries"] if entry["text"] == "已有记录")
            status, result = request("http://127.0.0.1:8767", "POST", "/api/history/update", {"id": history_id, "text": "更新记录"}, headers)
            assert status == 200 and result["success"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/history/list", {"offset": 0, "limit": 100}, headers)
            assert any(entry["text"] == "更新记录" for entry in result["entries"])
            status, result = request("http://127.0.0.1:8767", "POST", "/api/history/delete", {"id": history_id}, headers)
            assert status == 200 and result["success"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/history/clear", {}, headers)
            assert status == 400 and not result["success"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/history/clear", {"confirmed": True}, headers)
            assert status == 200 and result["success"]
            status, result = request("http://127.0.0.1:8767", "GET", "/api/history", headers={"Host": "127.0.0.1:8767"})
            assert status == 200 and not result["entries"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/transcribe/stream/start", b"", {"Host": "127.0.0.1:8767"})
            assert status == 400 and "does not support streaming" in result["message"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/config", {"asrProviderId": "not-a-model"}, headers)
            assert status == 400 and not result["success"]
            for preset in ("streaming-paraformer-bilingual-zh-en-punct-int8", "funasr-nano-int8-2025-12-30"):
                status, result = request("http://127.0.0.1:8767", "POST", "/api/config", {"asrProviderId": preset}, headers)
                assert status == 200 and result["data"]["asrProviderId"] == preset
                if wav.exists() and not (source_root / "models" / ("sherpa-onnx-" + preset)).exists():
                    status, result = request("http://127.0.0.1:8767", "POST", "/api/transcribe", wav.read_bytes(), {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
                    assert status == 503 and "missing ASR model file" in result["message"]
            status, result = request("http://127.0.0.1:8767", "POST", "/api/config", {"asrProviderId": "sense-voice-zh-en-ja-ko-yue-int8-2024-07-17"}, headers)
            assert status == 200
            status, result = request("http://127.0.0.1:8767", "POST", "/api/config",
                                     {"theme": "dark"}, headers)
            assert status == 200 and result["success"] is True
            assert user_config.exists()
            status, result = request(
                "http://127.0.0.1:8767", "POST", "/api/config", b"{", headers)
            assert status == 400 and result["success"] is False
            status, result = request(
                "http://127.0.0.1:8767", "POST", "/api/config",
                {"theme": "dark"},
                {"Host": "127.0.0.1:8767",
                 "Content-Type": "application/jsonp"})
            assert status == 415 and result["success"] is False
            status, result = request("http://127.0.0.1:8767", "POST", "/api/config",
                                     {"theme": "invalid"}, headers)
            assert status == 400 and result["success"] is False
            status, result = request(
                "http://127.0.0.1:8767", "GET", "/api/state",
                headers={"Host": "127.0.0.1:8767", "Origin": "http://evil"})
            assert status == 403 and result["success"] is False
            status, result = request(
                "http://127.0.0.1:8767", "GET", "/api/state",
                headers={"Host": "evil.example"})
            assert status == 403 and result["success"] is False
            status, result = request(
                "http://127.0.0.1:8767", "POST", "/api/transcribe", b"bad",
                {"Host": "127.0.0.1:8767", "Content-Type": "audio/wav"})
            assert status == 503 and result["success"] is False
            status, result = request(
                "http://127.0.0.1:8767", "POST", "/api/ocr", b"bad",
                {"Host": "127.0.0.1:8767", "Content-Type": "image/png"})
            assert status == 503 and result["success"] is False
            status, result = request("http://127.0.0.1:8767", "POST", "/api/config/reset",
                                     {"confirmed": True}, headers)
            assert status == 200 and result["success"] is True
        finally:
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
            mock.shutdown()
            mock.server_close()


if __name__ == "__main__":
    main()
