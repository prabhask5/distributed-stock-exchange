"""A stand-in for GitHub's OAuth (§ Testing): the three requests a sign-in makes, held to what
GitHub holds them to. A code is good once, for the client and redirect it was made for, and
only with the verifier whose SHA-256 came with the request for it (PKCE, RFC 7636)."""

import base64
import hashlib
import http.server
import json
import secrets
import threading
import urllib.parse

CLIENT_ID = "FAKECLIENTID"
CLIENT_SECRET = "FAKECLIENTSECRET"


class FakeGitHub:
    """Listens on a free loopback port. `user` is who the next person to authorize is."""

    def __init__(self):
        self.user = {"id": 583231, "login": "octocat"}
        self.codes = {}
        self.tokens = {}
        self.exchanges = []
        fake = self

        class Handler(http.server.BaseHTTPRequestHandler):
            def log_message(self, *_):
                pass

            def answer(self, status, body, headers=None):
                data = json.dumps(body).encode()
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                for name, value in (headers or {}).items():
                    self.send_header(name, value)
                self.end_headers()
                self.wfile.write(data)

            def do_GET(self):
                url = urllib.parse.urlsplit(self.path)
                query = dict(urllib.parse.parse_qsl(url.query))
                if url.path == "/login/oauth/authorize":
                    if query.get("client_id") != CLIENT_ID or query.get("code_challenge_method") != "S256":
                        return self.answer(404, {"message": "Not Found"})
                    code = secrets.token_hex(10)
                    fake.codes[code] = {
                        "challenge": query.get("code_challenge", ""),
                        "redirect_uri": query.get("redirect_uri", ""),
                        "user": dict(fake.user),
                    }
                    back = query["redirect_uri"] + "?" + urllib.parse.urlencode({"code": code, "state": query.get("state", "")})
                    return self.answer(302, {}, {"Location": back})
                if url.path == "/user":
                    user = fake.tokens.get(self.headers.get("Authorization", "").removeprefix("Bearer "))
                    if user is None:
                        return self.answer(401, {"message": "Bad credentials"})
                    return self.answer(200, {**user, "avatar_url": "https://avatars.example.com/u/1", "name": None})
                return self.answer(404, {"message": "Not Found"})

            def do_POST(self):
                form = dict(urllib.parse.parse_qsl(self.rfile.read(int(self.headers.get("Content-Length", 0))).decode()))
                if urllib.parse.urlsplit(self.path).path != "/login/oauth/access_token":
                    return self.answer(404, {"message": "Not Found"})
                fake.exchanges.append(form)
                made = fake.codes.pop(form.get("code"), None)
                digest = hashlib.sha256(form.get("code_verifier", "").encode()).digest()
                challenge = base64.urlsafe_b64encode(digest).rstrip(b"=").decode()
                good = (
                    made is not None
                    and form.get("client_id") == CLIENT_ID
                    and form.get("client_secret") == CLIENT_SECRET
                    and form.get("redirect_uri") == made["redirect_uri"]
                    and challenge == made["challenge"]
                )
                if not good:
                    # As GitHub does: 200, and an error in the body.
                    return self.answer(200, {"error": "bad_verification_code"})
                token = "gho_FAKE" + secrets.token_hex(12)
                fake.tokens[token] = made["user"]
                return self.answer(200, {"access_token": token, "token_type": "bearer", "scope": ""})

        self.server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.url = f"http://127.0.0.1:{self.server.server_address[1]}"
        self.thread = threading.Thread(target=self.server.serve_forever, daemon=True)
        self.thread.start()

    def stop(self):
        self.server.shutdown()
        self.server.server_close()
        self.thread.join()
