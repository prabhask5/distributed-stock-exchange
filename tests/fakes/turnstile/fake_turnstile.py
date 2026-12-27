"""A stand-in for Cloudflare Turnstile's verification (§ Testing): `siteverify` says a token
is good when it is the one the test calls good and the secret is the widget's, once."""

import http.server
import json
import threading
import urllib.parse

SECRET = "FAKETURNSTILESECRET"
SITE_KEY = "0x4AAAAAAAFAKEFAKEFAKEFA"


class FakeTurnstile:
    def __init__(self):
        self.good = set()
        self.asked = []
        fake = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def do_POST(self):
                form = dict(urllib.parse.parse_qsl(self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()))
                fake.asked.append(form)
                good = (
                    self.path == "/turnstile/v0/siteverify"
                    and form.get("secret") == SECRET
                    and form.get("response") in fake.good
                )
                # A token is good once, as Cloudflare's is.
                fake.good.discard(form.get("response"))
                body = {"success": True} if good else {"success": False, "error-codes": ["invalid-input-response"]}
                data = json.dumps(body).encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def stop(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
