#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BACKEND="${DASHBOARD_BACKEND_BINARY:-${ROOT_DIR}/build/dashboard_backend}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raftkv-dashboard-fixture.XXXXXX)}"
BACKEND_PORT=6300
NODE_PORTS=(6311 6312 6313)
BACKEND_PID=""

cleanup() {
    if [[ -n "${BACKEND_PID}" ]]; then kill -TERM "${BACKEND_PID}" 2>/dev/null || true; wait "${BACKEND_PID}" 2>/dev/null || true; fi
    if [[ -n "${FIXTURE_PID:-}" ]]; then kill "${FIXTURE_PID}" 2>/dev/null || true; wait "${FIXTURE_PID}" 2>/dev/null || true; fi
    printf 'Fixture logs: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

python3 - "${RUN_DIR}" "${NODE_PORTS[@]}" <<'PY' &
import json
import pathlib
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from threading import Thread

run_dir = pathlib.Path(sys.argv[1])
ports = [int(value) for value in sys.argv[2:]]
payloads = [
    {"node_id": 1, "term": 4, "role": "Leader", "leader_id": 1,
     "commit_index": 8, "last_applied": 8, "last_log_index": 8},
    {"node_id": 2, "term": 4, "role": "Follower", "leader_id": 1,
     "commit_index": 7, "last_applied": 6, "last_log_index": 8},
]

def handler_for(index):
    payload = payloads[index] if index < len(payloads) else None
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.0"
        def do_GET(self):
            if payload is None:
                self.send_response(503)
                self.end_headers()
                return
            body = json.dumps(payload, separators=(",", ":")).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Connection", "close")
            self.end_headers()
            self.wfile.write(body)
        def log_message(self, *_):
            pass
    return Handler

servers = []
for index, port in enumerate(ports):
    server = ThreadingHTTPServer(("127.0.0.1", port), handler_for(index))
    servers.append(server)
    Thread(target=server.serve_forever, daemon=True).start()
pathlib.Path(run_dir / "servers.ready").write_text("ready")
try:
    for server in servers:
        server.serve_forever()
finally:
    for server in servers:
        server.shutdown()
PY
FIXTURE_PID=$!
while [[ ! -f "${RUN_DIR}/servers.ready" ]]; do sleep 0.05; done

"${BACKEND}" --bind "127.0.0.1:${BACKEND_PORT}" \
    --node "1=127.0.0.1:${NODE_PORTS[0]}" \
    --node "2=127.0.0.1:${NODE_PORTS[1]}" \
    --node "3=127.0.0.1:${NODE_PORTS[2]}" >"${RUN_DIR}/backend.log" 2>&1 &
BACKEND_PID=$!
sleep 1

python3 - <<'PY'
import json
import urllib.request

with urllib.request.urlopen("http://127.0.0.1:6300/api/cluster", timeout=3) as response:
    payload = json.load(response)
assert payload["leader_id"] == 1
assert payload["healthy_count"] == 2
assert payload["quorum"] is True
assert payload["ready"] is True
assert len(payload["nodes"]) == 3
assert payload["nodes"][2]["healthy"] is False
assert payload["nodes"][1]["status"]["last_applied"] == 6
print("Dashboard schema, quorum, readiness and lag fixture passed.")
PY

kill "${FIXTURE_PID}" 2>/dev/null || true
wait "${FIXTURE_PID}" 2>/dev/null || true
