#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-transaction-http.XXXXXX)}"
NODE_IDS=(1 2 3)
declare -A PIDS=()

if [[ ! -x "${BINARY}" ]]; then
    printf 'raft_node executable not found: %s\n' "${BINARY}" >&2
    exit 1
fi
mkdir -p "${RUN_DIR}"
cleanup() {
    for id in "${NODE_IDS[@]}"; do kill -TERM "${PIDS[${id}]:-}" 2>/dev/null || true; done
    for id in "${NODE_IDS[@]}"; do wait "${PIDS[${id}]:-}" 2>/dev/null || true; done
    printf 'Logs and snapshots: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

for id in "${NODE_IDS[@]}"; do
    peers=()
    for peer_id in "${NODE_IDS[@]}"; do
        [[ "${peer_id}" == "${id}" ]] || peers+=(--peer "${peer_id}=127.0.0.1:$((5500 + peer_id))")
    done
    "${BINARY}" --id "${id}" --bind "127.0.0.1:$((5500 + id))" \
        "${peers[@]}" --data "${RUN_DIR}/node-${id}.snapshot" \
        --http-bind "127.0.0.1:$((5600 + id))" >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
done

leader=""
deadline=$((SECONDS + 8))
while [[ -z "${leader}" && SECONDS -lt deadline ]]; do
    for id in "${NODE_IDS[@]}"; do
        status="$(curl -sS --max-time 1 "http://127.0.0.1:$((5600 + id))/status" || true)"
        [[ "${status}" == *'"role":"Leader"'* ]] && { leader="${id}"; break; }
    done
    sleep 0.1
done
[[ -n "${leader}" ]] || { printf 'Transaction demo leader was not elected.\n' >&2; exit 1; }
base="http://127.0.0.1:$((5600 + leader))"

commit_status="$(curl -sS -o "${RUN_DIR}/commit.response" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    -H 'X-Client-Id: transaction-demo' -H 'X-Request-Id: transaction-1' \
    -d '{"operations":[{"type":"put","key":"transaction-key","expected":"","value":"transaction-value"}],"read_set":[]}' \
    "${base}/transactions/commit")"
[[ "${commit_status}" == 200 ]] || { printf 'Transaction commit returned HTTP %s\n' "${commit_status}" >&2; exit 1; }
value="$(curl -sS --fail "${base}/kv/transaction-key")"
[[ "${value}" == *'"value":"transaction-value"'* ]] || {
    printf 'Committed transaction value is missing: %s\n' "${value}" >&2
    exit 1
}
printf 'HTTP stateless transaction commit and read passed.\n'
