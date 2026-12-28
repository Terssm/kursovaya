#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-five-nodes-catchup.XXXXXX)}"
BASE_PORT=5200
NODE_IDS=(1 2 3 4 5)
declare -A PIDS=()
declare -A RUNNING=()

if [[ ! -x "${BINARY}" ]]; then
    printf 'raft_node executable not found: %s\n' "${BINARY}" >&2
    exit 1
fi

mkdir -p "${RUN_DIR}"

cleanup() {
    for id in "${NODE_IDS[@]}"; do
        if [[ -n "${PIDS[${id}]:-}" ]]; then
            kill -TERM "${PIDS[${id}]}" 2>/dev/null || true
        fi
    done
    for id in "${NODE_IDS[@]}"; do
        if [[ -n "${PIDS[${id}]:-}" ]]; then
            wait "${PIDS[${id}]}" 2>/dev/null || true
        fi
    done
    printf 'Logs and snapshots: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

latest_state() {
    local id="$1"
    awk '/^state id=/{line=$0} END{if (line != "") print line}' "${RUN_DIR}/node-${id}.log"
}

state_field() {
    local state="$1" field="$2"
    [[ "${state}" =~ (^|[[:space:]])${field}=([0-9]+)($|[[:space:]]) ]] || return 1
    printf '%s\n' "${BASH_REMATCH[2]}"
}

start_node() {
    local id="$1"
    local peers=()
    for peer_id in "${NODE_IDS[@]}"; do
        if [[ "${peer_id}" != "${id}" ]]; then
            peers+=(--peer "${peer_id}=127.0.0.1:$((BASE_PORT + peer_id))")
        fi
    done
    "${BINARY}" \
        --id "${id}" \
        --bind "127.0.0.1:$((BASE_PORT + id))" \
        "${peers[@]}" \
        --demo-put catchup-1=value-1 \
        --demo-put catchup-2=value-2 \
        --demo-put catchup-3=value-3 \
        --data "${RUN_DIR}/node-${id}.snapshot" \
        >>"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
    RUNNING[${id}]=1
}

stop_node() {
    local id="$1"
    kill -TERM "${PIDS[${id}]}"
    wait "${PIDS[${id}]}" 2>/dev/null || true
    RUNNING[${id}]=0
}

for id in "${NODE_IDS[@]}"; do
    start_node "${id}"
done

leader=""
deadline=$((SECONDS + 8))
while [[ -z "${leader}" && SECONDS -lt deadline ]]; do
    for id in "${NODE_IDS[@]}"; do
        if grep -q "state id=${id} role=Leader" "${RUN_DIR}/node-${id}.log" 2>/dev/null; then
            leader="${id}"
            break
        fi
    done
    sleep 0.1
done
[[ -n "${leader}" ]] || { printf 'Leader was not elected.\n' >&2; exit 1; }
printf 'Leader: node %s\n' "${leader}"

deadline=$((SECONDS + 8))
while ! grep -q 'demo-put id='"${leader}"' key=catchup-1' "${RUN_DIR}/node-${leader}.log" && (( SECONDS < deadline )); do
    sleep 0.1
done
grep -q 'demo-put id='"${leader}"' key=catchup-1' "${RUN_DIR}/node-${leader}.log" || {
    printf 'First demo entry was not created.\n' >&2
    exit 1
}

lagging_node=""
for id in "${NODE_IDS[@]}"; do
    if [[ "${id}" != "${leader}" ]]; then
        lagging_node="${id}"
        break
    fi
done
printf 'Stopping follower node %s before later entries.\n' "${lagging_node}"
stop_node "${lagging_node}"

deadline=$((SECONDS + 8))
while ! grep -q 'demo-put id='"${leader}"' key=catchup-3' "${RUN_DIR}/node-${leader}.log" && (( SECONDS < deadline )); do
    sleep 0.1
done
grep -q 'demo-put id='"${leader}"' key=catchup-3' "${RUN_DIR}/node-${leader}.log" || {
    printf 'Later demo entries were not created.\n' >&2
    exit 1
}
printf 'Leader created entries while node %s was offline.\n' "${lagging_node}"

start_node "${lagging_node}"
deadline=$((SECONDS + 8))
while (( SECONDS < deadline )); do
    state="$(latest_state "${lagging_node}" || true)"
    log_index="$(state_field "${state}" log || true)"
    commit_index="$(state_field "${state}" commit || true)"
    applied_index="$(state_field "${state}" applied || true)"
    if [[ "${log_index}" == 3 && "${commit_index}" == 3 && "${applied_index}" == 3 ]]; then
        printf 'Node %s caught up: %s\n' "${lagging_node}" "${state}"
        printf 'Five-node rejoin/catch-up demo completed successfully.\n'
        exit 0
    fi
    sleep 0.1
done

printf 'Node %s did not catch up. Last state: %s\n' "${lagging_node}" "$(latest_state "${lagging_node}" || true)" >&2
exit 1
