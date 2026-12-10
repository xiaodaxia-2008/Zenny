# /// script
# requires-python = ">=3.11"
# ///
"""Opt-in capture and recognition check with isolated data; records 0.6 s."""
import json
import os
from pathlib import Path
import socket
import subprocess
import sys
import tempfile
import time
import urllib.error
import urllib.request

if os.getenv("ZENNY_TEST_MICROPHONE") != "1":
    sys.exit(77)
executable, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
temp_root = root / "temp"
temp_root.mkdir(exist_ok=True)
with socket.socket() as sock:
    sock.bind(("127.0.0.1", 0))
    port = sock.getsockname()[1]
with tempfile.TemporaryDirectory(prefix="microphone-", dir=temp_root) as directory:
    temp = Path(directory)
    config = temp / "config.json"
    config.write_text(json.dumps({"settings": {"activeMode": "asr_only"}}), encoding="utf-8")
    process = subprocess.Popen(
        [str(executable), "--root", str(root), "--config-file", str(config),
         "--history-file", str(temp / "history.db"), "--port", str(port), "--no-hotkey"],
        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    base = f"http://127.0.0.1:{port}"
    try:
        for _ in range(100):
            if process.poll() is not None:
                raise RuntimeError("service exited during startup")
            try:
                opener.open(base + "/health", timeout=1).close()
                break
            except OSError:
                time.sleep(.1)
        else:
            raise RuntimeError("service did not start")
        for action in ("start", "stop"):
            if action == "stop":
                time.sleep(.6)
            request = urllib.request.Request(base + "/api/recording/" + action, data=b"")
            with opener.open(request, timeout=120) as response:
                assert json.load(response)["success"]
    finally:
        process.terminate()
        process.wait(timeout=15)
