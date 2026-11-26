#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-transport.XXXXXX)}"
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
        [[ "${peer}" == "${id}" ]] || peers+=(--peer "${peer}=127.0.0.1:$((5900 + peer))")
    done
    "${BINARY}" --id "${id}" --bind "127.0.0.1:$((5900 + id))" "${peers[@]}" \
        --data "${RUN_DIR}/node-${id}.snapshot" \
        >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
}

for id in "${NODE_IDS[@]}"; do start_node "${id}"; done

python3 - "${RUN_DIR}" <<'PY'
import socket
import struct
import sys
import time

run_dir = sys.argv[1]

def request_vote_payload(term=1, candidate=1, trailing=b""):
    return bytes([1]) + struct.pack(">Q I Q Q", term, candidate, 0, 0) + trailing

def exchange(payload, fragmented=False):
    sock = socket.create_connection(("127.0.0.1", 5902), timeout=2)
    frame = struct.pack(">I", len(payload)) + payload
    if fragmented:
        for byte in frame:
            sock.sendall(bytes([byte]))
            time.sleep(0.001)
    else:
        sock.sendall(frame)
    response = b""
    try:
        while True:
            chunk = sock.recv(4096)
            if not chunk:
                break
            response += chunk
    except socket.timeout:
        pass
    sock.close()
    return response

# A fully fragmented valid frame must still reach the RPC handler.
response = exchange(request_vote_payload(), fragmented=True)
if len(response) != 14:
    raise SystemExit(f"fragmented RPC response has unexpected size: {len(response)}")

# Trailing bytes are rejected, and the next connection must still work.
if exchange(request_vote_payload(trailing=b"garbage")):
    raise SystemExit("trailing RPC payload was accepted")
if len(exchange(request_vote_payload())) != 14:
    raise SystemExit("transport did not recover after malformed RPC")

# Oversized frame is rejected without blocking subsequent traffic.
sock = socket.create_connection(("127.0.0.1", 5902), timeout=2)
sock.sendall(struct.pack(">I", 1024 * 1024 + 1))
sock.close()
if len(exchange(request_vote_payload())) != 14:
    raise SystemExit("transport did not recover after oversized frame")
PY

for id in "${NODE_IDS[@]}"; do
    kill -0 "${PIDS[${id}]}" 2>/dev/null || {
        printf 'Node %s did not remain alive after transport boundary tests.\n' "${id}" >&2
        exit 1
    }
done

printf 'Fragmented, malformed, oversized and reconnect transport boundaries passed.\n'
