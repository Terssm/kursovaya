#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
NODE_BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
DASH_BINARY="${DASHBOARD_BINARY:-${ROOT_DIR}/build/dashboard_backend}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-dashboard.XXXXXX)}"
PIDS=()

if [[ ! -x "${NODE_BINARY}" || ! -x "${DASH_BINARY}" ]]; then
    printf 'Build raft_node and dashboard_backend first.\n' >&2
    exit 1
fi
mkdir -p "${RUN_DIR}"
cleanup() {
    for pid in "${PIDS[@]}"; do kill -TERM "${pid}" 2>/dev/null || true; done
    for pid in "${PIDS[@]}"; do wait "${pid}" 2>/dev/null || true; done
    printf 'Logs and snapshots: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

for id in 1 2 3; do
    peers=()
    for peer_id in 1 2 3; do
        [[ "${peer_id}" == "${id}" ]] || peers+=(--peer "${peer_id}=127.0.0.1:$((5700 + peer_id))")
    done
    "${NODE_BINARY}" --id "${id}" --bind "127.0.0.1:$((5700 + id))" \
        "${peers[@]}" --data "${RUN_DIR}/node-${id}.snapshot" \
        --http-bind "127.0.0.1:$((5800 + id))" >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS+=("$!")
done

"${DASH_BINARY}" --bind 127.0.0.1:5900 \
    --node 1=127.0.0.1:5801 --node 2=127.0.0.1:5802 --node 3=127.0.0.1:5803 \
    >"${RUN_DIR}/dashboard.log" 2>&1 &
PIDS+=("$!")

deadline=$((SECONDS + 8))
response=""
while (( SECONDS < deadline )); do
    response="$(curl -sS --max-time 1 http://127.0.0.1:5900/api/cluster || true)"
    [[ "${response}" == *'"leader_id":'* && "${response}" != *'"leader_id":null'* ]] && break
    sleep 0.1
done
printf '%s\n' "${response}" | grep -q '"nodes"' || { printf 'Dashboard cluster response missing nodes: %s\n' "${response}" >&2; exit 1; }
if printf '%s\n' "${response}" | grep -q '"leader_id":null'; then
    printf 'Dashboard cluster response missing leader: %s\n' "${response}" >&2
    exit 1
fi
printf '%s\n' "${response}" | grep -q '"healthy":true' || { printf 'Dashboard did not observe healthy node: %s\n' "${response}" >&2; exit 1; }
metrics_response="$(curl -sS --max-time 1 http://127.0.0.1:5900/api/metrics)"
printf '%s\n' "${metrics_response}" | grep -q '"requests_total":' || { printf 'Dashboard metrics response missing request count: %s\n' "${metrics_response}" >&2; exit 1; }
printf '%s\n' "${metrics_response}" | grep -q '"node_polls_total":' || { printf 'Dashboard metrics response missing poll count: %s\n' "${metrics_response}" >&2; exit 1; }
stream_response="$(curl -sS --max-time 3 -N http://127.0.0.1:5900/api/events || true)"
printf '%s\n' "${stream_response}" | grep -q 'event: snapshot' || { printf 'Dashboard SSE response missing snapshot event: %s\n' "${stream_response}" >&2; exit 1; }
printf 'Dashboard backend cluster status passed.\n'
