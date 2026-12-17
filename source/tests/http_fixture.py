# LumaCore - Steam client hook layer for SteaMidra.
# Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
# Distributed under the GNU General Public License v3 or later.
# See <https://www.gnu.org/licenses/> for the full license text.
import argparse
import http.server
import subprocess
import threading
import time


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        try:
            if self.path == "/cross-origin":
                self.send_response(302)
                self.send_header("Location", "http://localhost:18765/large")
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif self.path == "/large":
                self.send_response(200)
                self.send_header("Content-Length", "100")
                self.end_headers()
                self.wfile.write(b"x" * 100)
            else:
                self.send_response(200)
                self.send_header("Content-Length", "100")
                self.end_headers()
                for _ in range(100):
                    self.wfile.write(b"x")
                    self.wfile.flush()
                    time.sleep(0.025)
        except (BrokenPipeError, ConnectionResetError, ConnectionAbortedError):
            pass


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description="Run manifest contracts against bounded local HTTP fixtures")
    parser.add_argument("executable")
    parser.add_argument("directory")
    args = parser.parse_args()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 18765), Handler)
    worker = threading.Thread(target=server.serve_forever)
    worker.start()
    try:
        result = subprocess.run([args.executable, args.directory, "http"], timeout=120)
    finally:
        server.shutdown()
        server.server_close()
        worker.join()
    raise SystemExit(result.returncode)
