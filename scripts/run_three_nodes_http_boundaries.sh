#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-http-boundaries.XXXXXX)}"
NODE_IDS=(1 2 3)
declare -A PIDS=()

cleanup() {
    for id in "${NODE_IDS[@]}"; do kill -TERM "${PIDS[${id}]:-}" 2>/dev/null || true; done
    for id in "${NODE_IDS[@]}"; do wait "${PIDS[${id}]:-}" 2>/dev/null || true; done
    printf 'Logs and snapshots: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

start_node() {
    local id="$1" peers=()
    for peer in "${NODE_IDS[@]}"; do
        [[ "${peer}" == "${id}" ]] || peers+=(--peer "${peer}=127.0.0.1:$((6100 + peer))")
    done
    "${BINARY}" --id "${id}" --bind "127.0.0.1:$((6100 + id))" "${peers[@]}" \
        --data "${RUN_DIR}/node-${id}.snapshot" --http-bind "127.0.0.1:$((6200 + id))" \
        >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
}

for id in "${NODE_IDS[@]}"; do start_node "${id}"; done

python3 - "${RUN_DIR}" <<'PY'
import http.client
import json
import socket
import sys
import time

ports = [6201, 6202, 6203]

def request(port, method, target, body=None, headers=None):
    connection = http.client.HTTPConnection("127.0.0.1", port, timeout=3)
    try:
        connection.request(method, target, body=body, headers=headers or {})
        response = connection.getresponse()
        return response.status, response.read().decode()
    finally:
        connection.close()

leader = None
for _ in range(100):
    for port in ports:
        try:
            status, body = request(port, "GET", "/status")
            if status == 200 and json.loads(body).get("role") == "Leader":
                leader = port
                break
        except (OSError, ValueError):
            pass
    if leader is not None:
        break
    time.sleep(0.1)
if leader is None:
    raise SystemExit("leader was not elected")

headers = {"Content-Type": "application/json", "X-Client-Id": "r7", "X-Request-Id": "unicode-1"}
value = 'quote=" slash=\\ newline=\n tab=\t unicode=Привет'
status, _ = request(leader, "PUT", "/kv/r7-key", json.dumps({"value": value}), headers)
if status != 200:
    raise SystemExit(f"escaped PUT failed: {status}")
status, body = request(leader, "GET", "/kv/r7-key")
if status != 200 or json.loads(body)["value"] != value:
    raise SystemExit(f"escaped roundtrip failed: {status} {body!r}")

def raw(payload):
    sock = socket.create_connection(("127.0.0.1", leader), timeout=3)
    sock.settimeout(1)
    sock.sendall(payload)
    result = b""
    try:
        while True:
            part = sock.recv(4096)
            if not part:
                break
            result += part
    except socket.timeout:
        pass
    sock.close()
    return result

bad_identity_body = b'{"value":"x"}'
bad_identity = (
    b"PUT /kv/no-identity HTTP/1.1\r\nHost: localhost\r\n"
    + f"Content-Type: application/json\r\nContent-Length: {len(bad_identity_body)}\r\n\r\n".encode()
    + bad_identity_body
)
if b"400 Bad Request" not in raw(bad_identity):
    raise SystemExit("missing identity was accepted")

bad_json_body = b'{"value":"prefix"}x'
bad_json = (
    b"PUT /kv/bad-json HTTP/1.1\r\nHost: localhost\r\n"
    b"X-Client-Id: r7\r\nX-Request-Id: bad-json\r\n"
    + f"Content-Type: application/json\r\nContent-Length: {len(bad_json_body)}\r\n\r\n".encode()
    + bad_json_body
)
if b"400 Bad Request" not in raw(bad_json):
    raise SystemExit("trailing JSON garbage was accepted")

duplicate_length = (
    b"GET /status HTTP/1.1\r\nHost: localhost\r\n"
    b"Content-Length: 0\r\nContent-Length: 1\r\n\r\n"
)
if b"200 OK" in raw(duplicate_length):
    raise SystemExit("conflicting Content-Length was accepted")

unsupported_version = b"GET /status HTTP/2\r\nHost: localhost\r\n\r\n"
if b"200 OK" in raw(unsupported_version):
    raise SystemExit("unsupported HTTP version was accepted")

status, _ = request(leader, "PUT", "/kv/key/cas", json.dumps({"value": "literal"}),
                    {**headers, "X-Request-Id": "cas-key"})
if status != 200:
    raise SystemExit(f"literal /cas key route failed: {status}")
status, body = request(leader, "GET", "/kv/key/cas")
if status != 200 or json.loads(body)["value"] != "literal":
    raise SystemExit("literal /cas key was routed as CAS")

print("HTTP JSON, DTO, route and framing boundaries passed.")
PY
