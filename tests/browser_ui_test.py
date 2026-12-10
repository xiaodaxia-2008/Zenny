# /// script
# requires-python = ">=3.11"
# dependencies = ["playwright"]
# ///
"""Opt-in browser test for the headless web UI using a mock LLM provider."""
import http.server
import json
import os
from pathlib import Path
import socket
import shutil
import subprocess
import sys
import tempfile
import threading
import time

if not os.getenv("ZENNY_TEST_BROWSER"):
    sys.exit(77)
try:
    from playwright.sync_api import expect, sync_playwright
except ImportError:
    print("playwright is unavailable")
    sys.exit(77)

executable, root = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
temp_root = root / "temp"
temp_root.mkdir(exist_ok=True)


class LlmHandler(http.server.BaseHTTPRequestHandler):
    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        messages = body.get("messages", [])
        last = messages[-1] if messages else {}
        if last.get("role") == "tool":
            text = "已为你把粘贴延迟改为 350 毫秒。"
            if body.get("stream"):
                data = ("data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": text}, "finish_reason": "stop"}]}) + "\n\ndata: [DONE]\n\n").encode()
            else:
                data = json.dumps({"choices": [{"message": {"content": text}}]}).encode()
        elif "350" in str(last.get("content", "")):
            tool_call = {
                "id": "call_1",
                "type": "function",
                "function": {"name": "update_config", "arguments": json.dumps({"pasteDelayMs": 350})},
            }
            if body.get("stream"):
                data = (
                    "data: " + json.dumps({"choices": [{"index": 0, "delta": {"role": "assistant", "tool_calls": [{"index": 0, **tool_call}]}, "finish_reason": "tool_calls"}]})
                    + "\n\ndata: [DONE]\n\n"
                ).encode()
            else:
                data = json.dumps({"choices": [{"message": {"role": "assistant", "tool_calls": [tool_call]}}]}).encode()
        else:
            if body.get("stream"):
                data = ("data: " + json.dumps({"choices": [{"index": 0, "delta": {"content": "测试回答"}, "finish_reason": "stop"}]}) + "\n\ndata: [DONE]\n\n").encode()
            else:
                data = json.dumps({"choices": [{"message": {"content": "测试回答"}}]}).encode()
        self.send_response(200)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


mock = http.server.ThreadingHTTPServer(("127.0.0.1", 0), LlmHandler)
threading.Thread(target=mock.serve_forever, daemon=True).start()
with socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    port = listener.getsockname()[1]
try:
    with tempfile.TemporaryDirectory(prefix="browser-ui-", dir=temp_root) as temp:
        directory = Path(temp)
        (directory / "resources/misc").mkdir(parents=True)
        shutil.copy(root / "resources/misc/config.json", directory / "resources/misc/config.json")
        (directory / "zenny-data").mkdir()
        (directory / "zenny-data/config.json").write_text(json.dumps({
            "settings": {"llmProviderId": "custom"},
            "llmPresets": {"custom": {
                "endpoint": f"http://127.0.0.1:{mock.server_port}/chat",
                "currentModel": "test", "apiKey": "secret"}}}),
            encoding="utf-8")
        process = subprocess.Popen(
            [str(executable), "--root", str(directory), "--port", str(port),
             "--no-hotkey"],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        try:
            with sync_playwright() as playwright:
                browser = playwright.chromium.launch(channel="chrome", headless=True)
                page = browser.new_page()
                for _ in range(100):
                    if process.poll() is not None:
                        raise RuntimeError(f"service exited: {process.returncode}")
                    try:
                        page.goto(f"http://127.0.0.1:{port}/ui")
                        break
                    except Exception:
                        time.sleep(0.1)
                else:
                    raise RuntimeError("web UI did not load")
                page.locator("#prompt").fill("你好")
                page.locator("#send").click()
                page.get_by_text("AI：测试回答").wait_for(timeout=30000)
                page.locator("#prompt").fill("把粘贴延迟改为 350")
                page.locator("#send").click()
                page.get_by_text("AI：已为你把粘贴延迟改为 350 毫秒。").wait_for(timeout=30000)
                page.locator('[data-tab="config-tab"]').click()
                expect(page.locator("[name=pasteDelayMs]")).to_have_value("350")
                page.locator("[name=triggerHotkey]").fill("Ctrl+Alt+Space")
                page.locator("[name=revisionHotkey]").fill("Ctrl+Alt+R")
                page.locator("[name=useClipboard]").check()
                page.locator("#settings button[type=submit]").click()
                page.get_by_text("设置已保存").wait_for(timeout=10000)
                page.reload()
                page.locator('[data-tab="config-tab"]').click()
                expect(page.locator("[name=pasteDelayMs]")).to_have_value("350")
                expect(page.locator("[name=triggerHotkey]")).to_have_value("Ctrl+Alt+Space")
                expect(page.locator("[name=revisionHotkey]")).to_have_value("Ctrl+Alt+R")
                expect(page.locator("[name=useClipboard]")).to_be_checked()
                expect(page.locator("#provider [name=model]")).to_have_value("test")
                page.locator("#provider [name=model]").fill("new-model")
                page.locator("#provider button").click()
                page.get_by_text("LLM 配置已保存").wait_for(timeout=10000)
                saved = json.loads((directory / "zenny-data/config.json").read_text(encoding="utf-8"))
                assert saved["llmPresets"]["custom"]["currentModel"] == "new-model"
                assert saved["llmPresets"]["custom"]["apiKey"] == "secret"
                assert saved["settings"]["revisionHotkey"] == "Ctrl+Alt+R"
                assert saved["settings"]["pasteDelayMs"] == 350
                browser.close()
        finally:
            process.terminate()
            process.wait(timeout=10)
finally:
    mock.shutdown()
print("browser chat, settings and provider configuration passed")
