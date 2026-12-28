#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPOSE=(docker compose -f "${ROOT_DIR}/docker-compose.yml")

cleanup() {
    "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

"${COMPOSE[@]}" up --build -d >/dev/null

wait_for_leader() {
    local deadline=$((SECONDS + 45)) id status
    while (( SECONDS < deadline )); do
        for id in 1 2 3 4 5; do
            status="$("${COMPOSE[@]}" exec -T "node${id}" wget -qO- "http://127.0.0.1:600${id}/status" || true)"
            if [[ "${status}" == *'"role":"Leader"'* ]]; then
                printf '%s\n' "${id}"
                return 0
            fi
        done
        sleep 1
    done
    printf 'Leader was not elected.\n' >&2
    return 1
}

leader="$(wait_for_leader)"
printf 'Stress leader: node%s\n' "${leader}"

worker() {
    local worker_id="$1" index key
    for index in $(seq 1 25); do
        key="stress-${worker_id}-${index}"
        "${COMPOSE[@]}" exec -T "node${leader}" wget -qO- \
            --method=PUT --header='Content-Type: application/json' \
            --body-data="{\"value\":\"${worker_id}-${index}\"}" \
            "http://127.0.0.1:600${leader}/kv/${key}" >/dev/null
    done
}

start_ns="$(date +%s%N)"
for worker_id in 1 2 3 4 5 6 7 8; do worker "${worker_id}" & done
wait
end_ns="$(date +%s%N)"
elapsed_ms=$(( (end_ns - start_ns) / 1000000 ))
operations=200
rate_ms="${elapsed_ms}"
if (( rate_ms == 0 )); then rate_ms=1; fi
printf 'Process stress: %s PUTs in %s ms, throughput: %s ops/s\n' \
    "${operations}" "${elapsed_ms}" "$(( operations * 1000 / rate_ms ))"

for worker_id in 1 2 3 4 5 6 7 8; do
    for index in $(seq 1 25); do
        key="stress-${worker_id}-${index}"
        value="$("${COMPOSE[@]}" exec -T "node${leader}" wget -qO- "http://127.0.0.1:600${leader}/kv/${key}")"
        [[ "${value}" == *"${worker_id}-${index}"* ]] || {
            printf 'Value verification failed for %s: %s\n' "${key}" "${value}" >&2
            exit 1
        }
    done
done

printf 'Docker process stress demo completed successfully.\n'
