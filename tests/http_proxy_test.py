# /// script
# requires-python = ">=3.11"
# ///
"""Verify that LLM requests honor the HTTP proxy environment of the service."""
import http.server
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request

executable, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
requests = []


class ProxyHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = self.rfile.read(int(self.headers["Content-Length"]))
        requests.append((self.path, self.headers.get("Authorization"), body))
        data = json.dumps({"choices": [{"message": {"content": "通过代理"}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


proxy = http.server.ThreadingHTTPServer(("127.0.0.1", 0), ProxyHandler)
threading.Thread(target=proxy.serve_forever, daemon=True).start()
proxy_url = f"http://127.0.0.1:{proxy.server_port}"
with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    port = listener.getsockname()[1]
temp_root = root / "temp"
temp_root.mkdir(exist_ok=True)
try:
    with tempfile.TemporaryDirectory(prefix="http-proxy-", dir=temp_root) as temp:
        directory = Path(temp)
        (directory / "resources/misc").mkdir(parents=True)
        shutil.copy(root / "resources/misc/config.json", directory / "resources/misc/config.json")
        (directory / "zenny-data").mkdir()
        (directory / "zenny-data/config.json").write_text(json.dumps({
            "settings": {"llmProviderId": "custom"},
            "llmPresets": {"custom": {
                "endpoint": "http://llm.invalid/v1/chat/completions",
                "currentModel": "proxy-model", "apiKey": "proxy-secret"}}}),
            encoding="utf-8")
        env = os.environ.copy()
        env.update(HTTP_PROXY=proxy_url, http_proxy=proxy_url,
                   HTTPS_PROXY=proxy_url, https_proxy=proxy_url,
                   NO_PROXY="127.0.0.1,localhost", no_proxy="127.0.0.1,localhost",
                   ALL_PROXY="", all_proxy="")
        process = subprocess.Popen(
            [str(executable), "--root", str(directory), "--port", str(port),
             "--no-hotkey"],
            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            base = f"http://127.0.0.1:{port}"
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            for _ in range(100):
                if process.poll() is not None:
                    raise RuntimeError(f"service exited: {process.returncode}")
                try:
                    opener.open(base + "/health", timeout=1).read()
                    break
                except OSError:
                    time.sleep(0.1)
            else:
                raise RuntimeError("service did not start")
            request = urllib.request.Request(
                base + "/api/polish", json.dumps({"text": "原文"}).encode(),
                {"Content-Type": "application/json"})
            with opener.open(request, timeout=30) as response:
                polished = json.load(response)
            assert polished["text"] == "通过代理", polished
            assert requests, "the request did not use the proxy"
            path, authorization, body = requests[0]
            assert path == "http://llm.invalid/v1/chat/completions", path
            assert authorization == "Bearer proxy-secret", authorization
            assert json.loads(body)["model"] == "proxy-model"
        finally:
            process.terminate()
            process.wait(timeout=10)
finally:
    proxy.shutdown()
print("LLM requests honor HTTP proxy settings")
