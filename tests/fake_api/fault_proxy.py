#!/usr/bin/env python3
"""A fault injecting HTTP proxy in front of the fake in-game API (failure tests).

    fault_proxy.py --port 8800 --upstream http://127.0.0.1:64300 [--ip 127.0.0.1]

The game server talks to the proxy, the proxy forwards to the fake API (plain http, localhost).
Every forwarded request carries `X-Forwarded-For: <ip>`, and the address can be changed at run time, which is how
the "ip change" test moves a server to another address.

The behaviour is switched through the control path of the proxy itself (never forwarded):

    POST /_proxy/mode  {"mode": "...", "path": "records/submit", "param": 3, "count": 5}
    POST /_proxy/ip    {"ip": "203.0.113.9"}
    GET  /_proxy/log   every request seen: [{"path", "mode", "status"}]
    POST /_proxy/reset clears the log and the mode

modes (the optional "path" is a substring: only requests whose path contains it are faulty, the
rest passes; the optional "count" limits the mode to that many faulty requests, then it is
"pass" again):

    pass          forward and answer as the fake API did
    down          accept the connection and close it without a byte (connection reset / empty reply)
    slow          wait "param" seconds, then forward (the game gives up after 5 s; the fake API
                  still processes the request: the lost answer case)
    status        answer with HTTP status "param" (default 503) and the spec's error body, without
                  forwarding; "retry_after" in the control body adds a Retry-After header
    garbage       answer 200 with a body that is not JSON
    truncate      forward, then send the headers with the full Content-Length but only the first
                  half of the body and close (a transfer closed early)
    truncjson     forward, then answer 200 with a correct Content-Length but a body cut in half
                  (invalid JSON in a well formed response)
    lost          forward (the fake API processes the request), then close without answering
"""

import argparse
import http.client
import json
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit

HOP = {"connection", "keep-alive", "transfer-encoding", "proxy-connection", "content-length", "host"}


class State:
    def __init__(self, upstream: str, ip: str) -> None:
        parts = urlsplit(upstream)
        self.host = parts.hostname
        self.port = parts.port or 80
        self.ip = ip
        self.lock = threading.Lock()
        self.mode = {"mode": "pass"}
        self.log: list[dict] = []

    def take_mode(self, path: str) -> dict:
        """The mode that applies to this request; a counted mode decrements."""
        with self.lock:
            mode = self.mode
            if mode["mode"] == "pass":
                return mode
            if mode.get("path") and mode["path"] not in path:
                return {"mode": "pass"}
            if "count" in mode:
                mode["count"] -= 1
                if mode["count"] <= 0:
                    self.mode = {"mode": "pass"}
            return mode


def make_handler(state: State):
    class Handler(BaseHTTPRequestHandler):
        server_version = "faultproxy"

        def log_message(self, *args) -> None:  # the test scripts read /_proxy/log instead
            pass

        def _body(self) -> bytes:
            length = int(self.headers.get("Content-Length") or 0)
            return self.rfile.read(length) if length else b""

        def _reply(self, status: int, body: bytes, headers: dict | None = None) -> None:
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            for key, value in (headers or {}).items():
                self.send_header(key, value)
            self.end_headers()
            self.wfile.write(body)

        def _control(self, body: bytes) -> bool:
            if not self.path.startswith("/_proxy/"):
                return False
            what = self.path[len("/_proxy/") :]
            if what == "log":
                with state.lock:
                    data = json.dumps(state.log).encode()
                self._reply(200, data)
            elif what == "mode":
                new = json.loads(body or b"{}")
                with state.lock:
                    state.mode = new
                self._reply(200, b"{}")
            elif what == "ip":
                state.ip = json.loads(body)["ip"]
                self._reply(200, b"{}")
            elif what == "reset":
                with state.lock:
                    state.mode = {"mode": "pass"}
                    state.log = []
                self._reply(200, b"{}")
            else:
                self._reply(404, b"{}")
            return True

        def _forward(self, body: bytes) -> tuple[int, dict, bytes]:
            headers = {k: v for k, v in self.headers.items() if k.lower() not in HOP}
            headers["X-Forwarded-For"] = state.ip
            connection = http.client.HTTPConnection(state.host, state.port, timeout=60)
            try:
                connection.request(self.command, self.path, body=body or None, headers=headers)
                response = connection.getresponse()
                return response.status, dict(response.getheaders()), response.read()
            finally:
                connection.close()

        def _record(self, mode: str, status: int) -> None:
            with state.lock:
                state.log.append({"path": self.path, "mode": mode, "status": status, "t": time.time()})

        def _handle(self) -> None:
            body = self._body()
            if self._control(body):
                return
            mode = state.take_mode(self.path)
            name = mode["mode"]
            if name == "down":
                self._record(name, 0)
                self.close_connection = True
                return
            if name == "status":
                code = int(mode.get("param", 503))
                extra = {"Retry-After": str(mode["retry_after"])} if "retry_after" in mode else {}
                payload = json.dumps({"error": {"code": "unavailable", "text": "injected"}}).encode()
                self._record(name, code)
                self._reply(code, payload, extra)
                return
            if name == "garbage":
                self._record(name, 200)
                self._reply(200, b"<html>this is not json {")
                return
            if name == "slow":
                time.sleep(float(mode.get("param", 8)))
            status, headers, payload = self._forward(body)
            if name == "lost":
                self._record(name, 0)
                self.close_connection = True
                return
            if name == "truncate":
                self._record(name, status)
                self.send_response(status)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload[: max(1, len(payload) // 2)])
                self.wfile.flush()
                self.close_connection = True
                return
            if name == "truncjson":
                self._record(name, status)
                self._reply(200, payload[: max(1, len(payload) // 2)])
                return
            self._record(name, status)
            extra = {k: v for k, v in headers.items() if k.lower() in ("retry-after", "date", "x-ingame-api")}
            self._reply(status, payload, extra)

        do_GET = do_POST = do_PUT = do_DELETE = _handle

    return Handler


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawTextHelpFormatter)
    parser.add_argument("--port", type=int, required=True)
    parser.add_argument("--upstream", required=True)
    parser.add_argument("--ip", default="127.0.0.1", help="the X-Forwarded-For address")
    args = parser.parse_args()
    state = State(args.upstream, args.ip)
    server = ThreadingHTTPServer(("127.0.0.1", args.port), make_handler(state))
    server.daemon_threads = True
    print("listening", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
