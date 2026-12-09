# /// script
# requires-python = ">=3.11"
# ///
import json
import pathlib
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request
import urllib.error
import wave

executable = pathlib.Path(sys.argv[1]).resolve()
root = pathlib.Path(sys.argv[2]).resolve()
models = pathlib.Path(sys.argv[3]).resolve()
provider = sys.argv[4]
wav = root / "models/sherpa-onnx-sense-voice-zh-en-ja-ko-yue-int8-2024-07-17/test_wavs/zh.wav"
with tempfile.TemporaryDirectory(prefix="zenny-asr-") as tmp:
    temp = pathlib.Path(tmp)
    (temp / "resources/misc").mkdir(parents=True)
    shutil.copy2(root / "resources/misc/config.json", temp / "resources/misc/config.json")
    user = temp / "config.json"
    user.write_text(json.dumps({"settings": {"asrProviderId": provider}}), encoding="utf-8")
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    process = subprocess.Popen([str(executable), "--root", str(temp), "--config-file", str(user), "--models-dir", str(models), "--port", str(port), "--no-hotkey"])
    def call(path, data, content_type="application/octet-stream"):
        req = urllib.request.Request(f"http://127.0.0.1:{port}" + path, data=data, headers={"Content-Type": content_type}, method="POST")
        with urllib.request.urlopen(req, timeout=180) as response:
            return json.load(response)
    try:
        for i in range(100):
            try:
                with urllib.request.urlopen(f"http://127.0.0.1:{port}/health", timeout=1): break
            except Exception:
                if process.poll() is not None: raise RuntimeError("service exited")
                time.sleep(.1)
        result = call("/api/transcribe", wav.read_bytes(), "audio/wav")
        assert result["success"] and result["text"], result
        print("file:", ascii(result["text"]))
        if provider.startswith("streaming-"):
            with wave.open(str(wav), "rb") as f:
                assert f.getframerate() == 16000 and f.getnchannels() == 1 and f.getsampwidth() == 2
                pcm = f.readframes(f.getnframes())
            assert call("/api/transcribe/stream/start", b"")["success"]
            try:
                call("/api/transcribe/stream/audio", b"\x00")
                raise AssertionError("odd-length PCM was accepted")
            except urllib.error.HTTPError as error:
                assert error.code == 400
            interim = []
            for offset in range(0, len(pcm), 16000):
                partial = call("/api/transcribe/stream/audio", pcm[offset:offset + 16000])
                assert partial["success"] and not partial["final"]
                interim.append(partial["text"])
            final = call("/api/transcribe/stream/finish", b"")
            assert final["success"] and final["final"] and final["text"], final
            assert any(interim), interim
            print("stream:", ascii(final["text"]))
            assert call("/api/transcribe/stream/start", b"")["success"]
            assert call("/api/transcribe/stream/cancel", b"")["success"]
    finally:
        process.terminate()
        try: process.wait(timeout=3)
        except subprocess.TimeoutExpired: process.kill()
