#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPOSE=(docker compose -f "${ROOT_DIR}/docker-compose.yml")

cleanup() {
    "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

"${COMPOSE[@]}" up --build -d

wait_for_node() {
    local id="$1"
    local deadline=$((SECONDS + 45))
    while (( SECONDS < deadline )); do
        if "${COMPOSE[@]}" exec -T "node${id}" wget -qO- "http://127.0.0.1:600${id}/health" >/dev/null; then
            return 0
        fi
        sleep 1
    done
    printf 'Timed out waiting for node%s\n' "${id}" >&2
    return 1
}

for id in 1 2 3 4 5; do wait_for_node "${id}"; done

find_leader() {
    local id status
    for id in 1 2 3 4 5; do
        status="$("${COMPOSE[@]}" exec -T "node${id}" wget -qO- "http://127.0.0.1:600${id}/status" || true)"
        if [[ "${status}" == *'"role":"Leader"'* ]]; then
            printf '%s\n' "${id}"
            return 0
        fi
    done
    return 1
}

wait_for_leader() {
    local deadline=$((SECONDS + 45)) leader
    while (( SECONDS < deadline )); do
        leader="$(find_leader || true)"
        if [[ -n "${leader}" ]]; then printf '%s\n' "${leader}"; return 0; fi
        sleep 1
    done
    printf 'Leader was not elected.\n' >&2
    return 1
}

request() {
    local id="$1" method="$2" path="$3" body="${4:-}"
    if [[ -n "${body}" ]]; then
        "${COMPOSE[@]}" exec -T "node${id}" wget -qO- --method="${method}" \
            --header='Content-Type: application/json' --body-data="${body}" \
            "http://127.0.0.1:600${id}${path}"
    else
        "${COMPOSE[@]}" exec -T "node${id}" wget -qO- --method="${method}" \
            "http://127.0.0.1:600${id}${path}"
    fi
}

leader="$(wait_for_leader)"
printf 'Initial leader: node%s\n' "${leader}"

start_ns="$(date +%s%N)"
request "${leader}" PUT /kv/demo-key '{"value":"demo-value"}' >/dev/null
request_ns="$(date +%s%N)"
printf 'PUT latency: %s ms\n' "$(( (request_ns - start_ns) / 1000000 ))"

get_response="$(request "${leader}" GET /kv/demo-key)"
[[ "${get_response}" == *'"value":"demo-value"'* ]] || {
    printf 'GET returned unexpected response: %s\n' "${get_response}" >&2
    exit 1
}

request "${leader}" POST /kv/demo-key/cas '{"expected":"demo-value","value":"cas-value"}' >/dev/null

start_ns="$(date +%s%N)"
for index in $(seq 1 20); do
    request "${leader}" PUT "/kv/measurement-${index}" "{\"value\":\"${index}\"}" >/dev/null
done
request_ns="$(date +%s%N)"
elapsed_ms=$(( (request_ns - start_ns) / 1000000 ))
throughput_ms="${elapsed_ms}"
if (( throughput_ms == 0 )); then throughput_ms=1; fi
printf '20 PUTs: %s ms, throughput: %s ops/s\n' "${elapsed_ms}" "$(( 20000 / throughput_ms ))"

old_leader="${leader}"
"${COMPOSE[@]}" stop "node${old_leader}" >/dev/null
start_ns="$(date +%s%N)"
new_leader="$(wait_for_leader)"
request_ns="$(date +%s%N)"
printf 'Failover: node%s -> node%s, recovery time: %s ms\n' "${old_leader}" "${new_leader}" \
    "$(( (request_ns - start_ns) / 1000000 ))"
[[ "${new_leader}" != "${old_leader}" ]] || { printf 'Leader did not change.\n' >&2; exit 1; }

recovered="$(request "${new_leader}" GET /kv/demo-key)"
[[ "${recovered}" == *'"value":"cas-value"'* ]] || {
    printf 'Value was not preserved after failover: %s\n' "${recovered}" >&2
    exit 1
}

printf 'Docker client demo completed successfully.\n'
