#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-identity.XXXXXX)}"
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
        [[ "${peer}" == "${id}" ]] || peers+=(--peer "${peer}=127.0.0.1:$((5700 + peer))")
    done
    "${BINARY}" --id "${id}" --bind "127.0.0.1:$((5700 + id))" "${peers[@]}" \
        --data "${RUN_DIR}/node-${id}.snapshot" --http-bind "127.0.0.1:$((5800 + id))" \
        >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
}

for id in "${NODE_IDS[@]}"; do start_node "${id}"; done

find_leader() {
    local id status
    for id in "${NODE_IDS[@]}"; do
        status="$(curl -sS --max-time 1 "http://127.0.0.1:$((5800 + id))/status" || true)"
        [[ "${status}" == *'"role":"Leader"'* ]] && { printf '%s\n' "${id}"; return 0; }
    done
    return 1
}

leader=""
deadline=$((SECONDS + 10))
while [[ -z "${leader}" && SECONDS -lt ${deadline} ]]; do leader="$(find_leader || true)"; sleep 0.1; done
[[ -n "${leader}" ]] || { printf 'Leader was not elected.\n' >&2; exit 1; }

client_id="process-client-unique"
request_id="lost-response-1"
# Send a complete write, then close without reading the response. The server
# has enough time to apply the committed command before the leader is stopped.
python3 - "${leader}" "${client_id}" "${request_id}" <<'PY'
import socket
import sys
import time

leader, client_id, request_id = sys.argv[1:]
port = 5800 + int(leader)
body = b'{"value":"applied-before-response-loss"}'
request = (
    b"PUT /kv/lost-response-key HTTP/1.1\r\n"
    b"Host: localhost\r\n"
    b"Content-Type: application/json\r\n"
    + f"X-Client-Id: {client_id}\r\nX-Request-Id: {request_id}\r\n".encode()
    + f"Content-Length: {len(body)}\r\nConnection: close\r\n\r\n".encode()
    + body
)
sock = socket.create_connection(("127.0.0.1", port), timeout=2)
sock.sendall(request)
time.sleep(0.25)
sock.close()
PY

old_leader="${leader}"
kill -TERM "${PIDS[${old_leader}]}" 2>/dev/null || true
wait "${PIDS[${old_leader}]}" 2>/dev/null || true
PIDS[${old_leader}]=

new_leader=""
deadline=$((SECONDS + 10))
while [[ -z "${new_leader}" && SECONDS -lt ${deadline} ]]; do new_leader="$(find_leader || true)"; sleep 0.1; done
[[ -n "${new_leader}" && "${new_leader}" != "${old_leader}" ]] || { printf 'Leader failover failed.\n' >&2; exit 1; }

retry="$(curl -sS --fail -X PUT -H 'Content-Type: application/json' \
    -H "X-Client-Id: ${client_id}" -H "X-Request-Id: ${request_id}" \
    -d '{"value":"applied-before-response-loss"}' \
    "http://127.0.0.1:$((5800 + new_leader))/kv/lost-response-key")"
[[ "${retry}" == *'"index":'* ]] || { printf 'Same-identity retry failed: %s\n' "${retry}" >&2; exit 1; }

value="$(curl -sS --fail "http://127.0.0.1:$((5800 + new_leader))/kv/lost-response-key")"
[[ "${value}" == *'"value":"applied-before-response-loss"'* ]] || {
    printf 'Unexpected recovered value: %s\n' "${value}" >&2
    exit 1
}
printf 'Lost-response retry after failover passed: node%s -> node%s.\n' "${old_leader}" "${new_leader}"
