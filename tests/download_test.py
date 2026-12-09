#!/usr/bin/env python3
"""Exercise the core downloader with a local HTTP server."""

import http.server
import pathlib
import subprocess
import sys
import tempfile
import threading


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/redirect":
            self.send_response(302)
            self.send_header("Location", "/file")
            self.end_headers()
        elif self.path == "/file":
            self.send_response(200)
            self.send_header("Content-Length", "5")
            self.end_headers()
            self.wfile.write(b"hello")
        else:
            self.send_error(404)

    def log_message(self, *_):
        pass


def main():
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory(prefix="zenny-download-") as directory:
            path = pathlib.Path(directory) / "model.tar"
            base = f"http://127.0.0.1:{server.server_port}"
            subprocess.run([sys.argv[1], base + "/redirect", str(path), "success"], check=True)
            assert path.read_bytes() == b"hello"
            subprocess.run([sys.argv[1], base + "/missing", str(path), "failure"], check=True)
            assert path.read_bytes() == b"hello"
            assert sorted(p.name for p in pathlib.Path(directory).iterdir()) == ["model.tar"]
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
