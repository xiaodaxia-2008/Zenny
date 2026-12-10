# /// script
# requires-python = ">=3.11"
# ///
"""Opt-in Windows GUI API integration test using isolated application data."""
import csv
from contextlib import closing
import json
import os
from pathlib import Path
import socket
import sqlite3
import shutil
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request
import wave

if sys.platform != "win32" or os.getenv("ZENNY_TEST_GUI_API") != "1":
    sys.exit(77)
exe, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
if not (root / "models/ppocrv6_small/det.onnx").is_file():
    sys.exit(77)
listing = subprocess.run(
    ["tasklist", "/FI", "IMAGENAME eq Zenny.exe", "/FO", "CSV", "/NH"],
    capture_output=True, text=True, check=True,
    creationflags=subprocess.CREATE_NO_WINDOW,
)
if any(row and row[0].lower() == "zenny.exe"
       for row in csv.reader(listing.stdout.splitlines())):
    print("GUI already running; test skipped to avoid notifying it")
    sys.exit(77)

with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    port = listener.getsockname()[1]

temp_root = root / "temp"
temp_root.mkdir(exist_ok=True)
with tempfile.TemporaryDirectory(prefix="gui-api-", dir=temp_root) as temp:
    directory = Path(temp)
    melo_fixture = root / "temp/vits-melo-tts-zh_en"
    bundled_melo = exe.parent / "models/vits-melo-tts-zh_en"
    test_user_melo = (melo_fixture / "model.onnx").is_file() and not bundled_melo.is_dir()
    if test_user_melo:
        shutil.copytree(melo_fixture, directory / "models/vits-melo-tts-zh_en",
                        copy_function=os.link)
    stream_name = "sherpa-onnx-streaming-paraformer-bilingual-zh-en-punct-int8"
    stream_fixture = root / "temp" / stream_name
    if (stream_fixture / "encoder.int8.onnx").is_file():
        shutil.copytree(stream_fixture, directory / "models" / stream_name,
                        copy_function=os.link)
    (directory / "config.json").write_text(json.dumps({
        "settings": {
            "apiServerEnabled": True, "apiServerHost": "127.0.0.1",
            "apiServerPort": port, "apiServerApiKey": "", "startMinimized": True,
            "triggerHotkey": "", "modeSwitchHotkey": "", "revisionHotkey": "",
        }
    }), encoding="utf-8")
    env = os.environ.copy()
    env.update(ZENNY_DATA_DIR=str(directory), QT_QPA_PLATFORM="windows")
    with (directory / "process.log").open("w+b") as output:
        process = subprocess.Popen([str(exe)], env=env, stdout=output,
                                   stderr=output,
                                   creationflags=subprocess.CREATE_NO_WINDOW)
        try:
            base = f"http://127.0.0.1:{port}"
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            for _ in range(200):
                if process.poll() is not None:
                    raise RuntimeError(f"GUI exited: {process.returncode}")
                try:
                    opener.open(base + "/health", timeout=1).read()
                    break
                except OSError:
                    time.sleep(0.1)
            else:
                raise RuntimeError("GUI API did not start")

            for headers in (
                b"Content-Length: -1\r\n",
                b"Content-Length: invalid\r\n",
                b"Content-Length: 0\r\nContent-Length: 0\r\n",
                b"Content-Length: 0\r\nTransfer-Encoding: chunked\r\n",
            ):
                with socket.create_connection(("127.0.0.1", port), timeout=5) as client:
                    client.sendall(b"POST /v1/audio/speech HTTP/1.1\r\nHost: localhost\r\n" + headers + b"\r\n")
                    assert client.recv(256).startswith(b"HTTP/1.1 400"), headers

            with socket.create_connection(("127.0.0.1", port), timeout=5) as client:
                for part in (f"POST /v1/audio/speech HTTP/1.1\r\nHost: localhost:{port}\r\n".encode(),
                             b"Content-Type: application/json\r\nTransfer-Encoding: chunked\r\n\r\n",
                             b"2\r\n{", b"}\r\n0\r\n\r\n"):
                    client.sendall(part)
                    time.sleep(0.02)
                assert client.recv(256).startswith(b"HTTP/1.1 400")

            image = (root / "docs/imgs/zenny_history_en.png").read_bytes()
            body = (b'--test-boundary\r\nContent-Disposition: form-data; '
                    b'filename="history.png"; name="file"\r\n'
                    b'Content-Type: image/png\r\n\r\n' + image +
                    b'\r\n--test-boundary--\r\n')
            request = urllib.request.Request(
                base + "/v1/ocr", data=body,
                headers={"Content-Type": 'multipart/form-data; boundary="test-boundary"; charset=utf-8'})
            response = json.load(opener.open(request, timeout=90))
            assert "History" in response["text"], response
            stream_start = urllib.request.Request(
                base + "/api/transcribe/stream/start", data=b"", method="POST")
            try:
                opener.open(stream_start, timeout=10)
                raise AssertionError("offline ASR accepted a streaming session")
            except urllib.error.HTTPError as error:
                assert error.code == 400, error.code
                assert "streaming" in error.read().decode().lower()
            config_request = urllib.request.Request(
                base + "/api/config", data=json.dumps({"theme": "dark"}).encode(),
                headers={"Content-Type": "application/json"})
            updated = json.load(opener.open(config_request, timeout=10))
            assert updated["success"], updated
            assert json.loads((directory / "config.json").read_text(encoding="utf-8"))["settings"]["theme"] == "dark"
            state = json.load(opener.open(base + "/api/config", timeout=10))
            assert state["data"]["theme"] == "dark", state
            if test_user_melo:
                speech = urllib.request.Request(
                    base + "/api/speech",
                    data=json.dumps({"text": "你好", "provider": "melo"}).encode(),
                    headers={"Content-Type": "application/json"})
                with opener.open(speech, timeout=120) as synthesized:
                    assert synthesized.headers.get_content_type() == "audio/wav"
                    assert synthesized.read(4) == b"RIFF"
            wav = root / "models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17/test_wavs/zh.wav"
            if wav.is_file():
                audio = (b'--test-boundary\r\nContent-Disposition: form-data; '
                         b'name="file"; filename="speech.wav"\r\n'
                         b'Content-Type: audio/wav\r\n\r\n' + wav.read_bytes() +
                         b'\r\n--test-boundary--\r\n')
                transcription = urllib.request.Request(
                    base + "/v1/audio/transcriptions", data=audio,
                    headers={"Content-Type": 'multipart/form-data; boundary="test-boundary"'})
                transcript = json.load(opener.open(transcription, timeout=90))
                assert transcript["text"], transcript
                with closing(sqlite3.connect(directory / "history.db")) as db:
                    assert db.execute("SELECT COUNT(*) FROM recognitions").fetchone()[0] == 1
                if (stream_fixture / "encoder.int8.onnx").is_file():
                    update = urllib.request.Request(
                        base + "/api/config",
                        data=json.dumps({"asrProviderId": "streaming-paraformer-bilingual-zh-en-punct-int8"}).encode(),
                        headers={"Content-Type": "application/json"})
                    assert json.load(opener.open(update, timeout=90))["success"]
                    def stream_call(action, data=b""):
                        request = urllib.request.Request(
                            base + "/api/transcribe/stream/" + action, data=data,
                            headers={"Content-Type": "application/octet-stream"})
                        return json.load(opener.open(request, timeout=90))
                    assert stream_call("start")["success"]
                    try:
                        opener.open(urllib.request.Request(
                            base + "/api/recording/start", data=b""), timeout=10)
                        raise AssertionError("recording started during streaming")
                    except urllib.error.HTTPError as error:
                        assert error.code == 409
                    try:
                        opener.open(update, timeout=10)
                        raise AssertionError("ASR configuration changed during streaming")
                    except urllib.error.HTTPError as error:
                        assert error.code == 400
                    with wave.open(str(wav), "rb") as source:
                        assert source.getframerate() == 16000 and source.getnchannels() == 1
                        pcm = source.readframes(source.getnframes())
                    assert stream_call("audio", pcm)["success"]
                    assert stream_call("finish")["text"]
                    assert stream_call("start")["success"]
                    assert stream_call("cancel")["success"]
            for content_type, expected in (
                ("application/jsonp", 415),
                ("application/json; charset=utf-8", 400),
            ):
                speech = urllib.request.Request(
                    base + "/v1/audio/speech", data=b"{}",
                    headers={"Content-Type": content_type})
                try:
                    opener.open(speech, timeout=10)
                except urllib.error.HTTPError as error:
                    assert error.code == expected, error.code
                else:
                    raise AssertionError("invalid speech request succeeded")
            reset = urllib.request.Request(
                base + "/api/config/reset", data=b'{"confirmed":true}',
                headers={"Content-Type": "application/json"})
            assert json.load(opener.open(reset, timeout=90))["success"]
            for _ in range(100):
                try:
                    opener.open(base + "/health", timeout=1)
                except OSError:
                    break
                time.sleep(0.1)
            else:
                raise AssertionError("GUI service remained enabled after reset")
            saved = json.loads((directory / "config.json").read_text(encoding="utf-8"))
            assert not saved["settings"]["apiServerEnabled"]
        finally:
            process.terminate()
            process.wait(timeout=15)
