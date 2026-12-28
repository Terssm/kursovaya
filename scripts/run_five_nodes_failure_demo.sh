#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-five-nodes.XXXXXX)}"
BASE_PORT=5100
NODE_IDS=(1 2 3 4 5)
declare -A PIDS=()
declare -A RUNNING=()

if [[ ! -x "${BINARY}" ]]; then
    printf 'raft_node executable not found: %s\n' "${BINARY}" >&2
    printf 'Build it with: cmake -S . -B build && cmake --build build\n' >&2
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
    [[ -f "${RUN_DIR}/node-${id}.log" ]] || return 1
    awk '/^state id=/{line=$0} END{if (line != "") print line}' \
        "${RUN_DIR}/node-${id}.log"
}

current_leader() {
    local id state
    for id in "${NODE_IDS[@]}"; do
        [[ "${RUNNING[${id}]:-0}" == 1 ]] || continue
        state="$(latest_state "${id}" || true)"
        if [[ "${state}" =~ ^state\ id=${id}\ role=Leader\ term=[0-9]+\ log=[0-9]+\ commit=[0-9]+\ applied=[0-9]+ ]]; then
            printf '%s\n' "${id}"
            return 0
        fi
    done
    return 1
}

wait_for_leader() {
    local deadline=$((SECONDS + 8))
    local leader
    while (( SECONDS < deadline )); do
        leader="$(current_leader || true)"
        if [[ -n "${leader}" ]]; then
            printf '%s\n' "${leader}"
            return 0
        fi
        sleep 0.1
    done
    return 1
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
        --data "${RUN_DIR}/node-${id}.snapshot" \
        >>"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
    RUNNING[${id}]=1
}

stop_node() {
    local id="$1"
    if [[ "${RUNNING[${id}]:-0}" == 1 ]]; then
        kill -TERM "${PIDS[${id}]}"
        wait "${PIDS[${id}]}" 2>/dev/null || true
        RUNNING[${id}]=0
    fi
}

for id in "${NODE_IDS[@]}"; do
    start_node "${id}"
done

leader="$(wait_for_leader)" || {
    printf 'Initial leader was not elected.\n' >&2
    exit 1
}
printf 'Initial leader: node %s\n' "${leader}"

printf 'Stopping initial leader node %s.\n' "${leader}"
stop_node "${leader}"
new_leader="$(wait_for_leader)" || {
    printf 'A replacement leader was not elected after leader failure.\n' >&2
    exit 1
}
if [[ "${new_leader}" == "${leader}" ]]; then
    printf 'The stopped node was incorrectly reported as leader.\n' >&2
    exit 1
fi
printf 'Replacement leader: node %s\n' "${new_leader}"

printf 'Stopping two followers to remove quorum.\n'
stopped=0
for id in "${NODE_IDS[@]}"; do
    if [[ "${RUNNING[${id}]:-0}" == 1 && "${id}" != "${new_leader}" ]]; then
        stop_node "${id}"
        stopped=$((stopped + 1))
        (( stopped == 2 )) && break
    fi
done

term_before_quorum_loss="$(latest_state "${new_leader}" | awk -F'term=' '{print $2}' | awk '{print $1}')"
[[ "${term_before_quorum_loss}" =~ ^[0-9]+$ ]] || { printf 'Invalid term before quorum loss.\n' >&2; exit 1; }
sleep 1
term_after_quorum_loss="$(latest_state "${new_leader}" | awk -F'term=' '{print $2}' | awk '{print $1}')"
[[ "${term_after_quorum_loss}" =~ ^[0-9]+$ ]] || { printf 'Invalid term after quorum loss.\n' >&2; exit 1; }
if [[ "${term_before_quorum_loss}" != "${term_after_quorum_loss}" ]]; then
    printf 'The remaining leader changed term without quorum: before=%s after=%s\n' \
        "${term_before_quorum_loss}" "${term_after_quorum_loss}" >&2
    exit 1
fi
printf 'Quorum loss observed: two remaining nodes kept the term and no new election was completed.\n'

printf 'Restarting the two stopped followers.\n'
for id in "${NODE_IDS[@]}"; do
    if [[ "${RUNNING[${id}]:-0}" == 0 ]]; then
        start_node "${id}"
    fi
done
recovered_leader="$(wait_for_leader)" || {
    printf 'A leader was not visible after restoring all five nodes.\n' >&2
    exit 1
}
printf 'Leader after recovery: node %s\n' "${recovered_leader}"

printf 'Five-node failure demo completed successfully.\n'
