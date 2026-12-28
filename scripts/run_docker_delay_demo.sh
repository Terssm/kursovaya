#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPOSE=(docker compose -f "${ROOT_DIR}/docker-compose.yml" -f "${ROOT_DIR}/docker-compose.delay.yml")

cleanup() {
    "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

"${COMPOSE[@]}" up --build -d >/dev/null

status_of() {
    local id="$1"
    "${COMPOSE[@]}" exec -T "node${id}" wget -qO- "http://127.0.0.1:600${id}/status" || true
}

find_leader() {
    local id status
    for id in 1 2 3 4 5; do
        status="$(status_of "${id}")"
        if [[ "${status}" == *'"role":"Leader"'* ]]; then
            printf '%s\n' "${id}"
            return 0
        fi
    done
    return 1
}

deadline=$((SECONDS + 60))
leader=""
while [[ -z "${leader}" && SECONDS -lt deadline ]]; do
    leader="$(find_leader || true)"
    [[ -n "${leader}" ]] || sleep 1
done
[[ -n "${leader}" ]] || { printf 'Leader was not elected with delay.\n' >&2; exit 1; }
printf 'Leader with 25 ms peer delay: node%s\n' "${leader}"

request() {
    local method="$1" path="$2" body="$3"
    "${COMPOSE[@]}" exec -T "node${leader}" wget -qO- --method="${method}" \
        --header='Content-Type: application/json' --body-data="${body}" \
        "http://127.0.0.1:600${leader}${path}"
}

start_ns="$(date +%s%N)"
request PUT /kv/delay-key '{"value":"delayed"}' >/dev/null
end_ns="$(date +%s%N)"
printf 'Delayed PUT latency: %s ms\n' "$(( (end_ns - start_ns) / 1000000 ))"

response="$(request GET /kv/delay-key '')"
[[ "${response}" == *'"value":"delayed"'* ]] || {
    printf 'Delayed GET returned unexpected response: %s\n' "${response}" >&2
    exit 1
}

printf 'Docker process-level delay demo completed successfully.\n'
