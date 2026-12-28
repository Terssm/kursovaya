#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-three-nodes.XXXXXX)}"

if [[ ! -x "${BINARY}" ]]; then
    printf 'raft_node executable not found: %s\n' "${BINARY}" >&2
    printf 'Build it with: cmake -S . -B build && cmake --build build\n' >&2
    exit 1
fi

mkdir -p "${RUN_DIR}"
declare -a PIDS=()

cleanup() {
    for pid in "${PIDS[@]}"; do
        kill -TERM "${pid}" 2>/dev/null || true
    done
    for pid in "${PIDS[@]}"; do
        wait "${pid}" 2>/dev/null || true
    done
    printf 'Logs and snapshots: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

start_node() {
    local id="$1"
    local port="$2"
    local peers=()
    for peer_id in 1 2 3; do
        if [[ "${peer_id}" != "${id}" ]]; then
            peers+=(--peer "${peer_id}=127.0.0.1:$((5000 + peer_id))")
        fi
    done
    "${BINARY}" \
        --id "${id}" \
        --bind "127.0.0.1:${port}" \
        "${peers[@]}" \
        --data "${RUN_DIR}/node-${id}.snapshot" \
        >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS+=("$!")
}

start_node 1 5001
start_node 2 5002
start_node 3 5003

deadline=$((SECONDS + 5))
while (( SECONDS < deadline )); do
    leader_count=0
    for id in 1 2 3; do
        if [[ -f "${RUN_DIR}/node-${id}.log" ]] && grep -q 'role=Leader' "${RUN_DIR}/node-${id}.log"; then
            leader_count=$((leader_count + 1))
        fi
    done
    if (( leader_count > 0 )); then
        printf 'Three-node runtime started successfully.\n'
        for id in 1 2 3; do
            printf '%s\n' "--- node-${id}.log ---"
            sed -n '1,12p' "${RUN_DIR}/node-${id}.log"
        done
        exit 0
    fi
    sleep 0.1
done

printf 'Leader was not elected within 5 seconds.\n' >&2
exit 1
