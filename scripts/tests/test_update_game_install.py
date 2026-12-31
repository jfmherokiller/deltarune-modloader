#!/usr/bin/env python3
"""The updater sends the GitHub token to the GitHub API only.

    python3 -m unittest discover -s scripts/tests -v
"""
import http.server, os, sys, threading, unittest
from unittest import mock

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
import update_game_install as up  # noqa: E402


class TokenTest(unittest.TestCase):
    def setUp(self):
        seen = self.seen = {}

        class Handler(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                seen[self.path] = self.headers.get("Authorization")
                if self.path == "/start":
                    self.send_response(302)
                    self.send_header("Location", "/cdn")
                    self.end_headers()
                else:
                    self.send_response(200)
                    self.end_headers()
                    self.wfile.write(b"x")

            def log_message(self, *args):
                pass

        self.server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        env = mock.patch.dict(os.environ, {"GITHUB_TOKEN": "test-token", "no_proxy": "127.0.0.1", "NO_PROXY": "127.0.0.1"})
        env.start()
        self.addCleanup(env.stop)

    def get(self):
        return up.http_get(f"http://127.0.0.1:{self.server.server_port}/start")

    def test_other_hosts_get_no_token(self):
        self.assertEqual(self.get(), b"x")
        self.assertEqual(self.seen, {"/start": None, "/cdn": None})

    def test_api_token_is_not_forwarded_on_redirect(self):
        with mock.patch.object(up, "API_HOST", "127.0.0.1"):
            self.get()
        self.assertEqual(self.seen, {"/start": "Bearer test-token", "/cdn": None})


if __name__ == "__main__":
    unittest.main()
