#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPOSE=(docker compose -f "${ROOT_DIR}/docker-compose.yml")

cleanup() { "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true; }
trap cleanup EXIT INT TERM

"${COMPOSE[@]}" up --build -d >/dev/null

status_of() { "${COMPOSE[@]}" exec -T "node$1" wget -qO- "http://127.0.0.1:600$1/status" || true; }
find_leader() {
    local id status
    for id in 1 2 3 4 5; do
        status="$(status_of "$id")"
        [[ "${status}" == *'"role":"Leader"'* ]] && { printf '%s\n' "$id"; return 0; }
    done
    return 1
}
wait_for_leader() {
    local deadline=$((SECONDS + 45)) leader=""
    while [[ -z "${leader}" && SECONDS -lt deadline ]]; do
        leader="$(find_leader || true)"
        [[ -n "${leader}" ]] || sleep 1
    done
    [[ -n "${leader}" ]] || { printf 'Leader was not elected.\n' >&2; return 1; }
    printf '%s\n' "${leader}"
}

leader="$(wait_for_leader)"
client_id="failover-demo-client"
request_id="lost-response-1"
body='{"value":"committed-once"}'

# Ignore the first response to model a client losing it after the server
# accepted the request. The same identity is retried after leader failover.
"${COMPOSE[@]}" exec -T "node${leader}" wget -qO- --method=PUT \
    --header='Content-Type: application/json' \
    --header="X-Client-Id: ${client_id}" --header="X-Request-Id: ${request_id}" \
    --body-data="${body}" "http://127.0.0.1:600${leader}/kv/failover-key" >/dev/null

old_leader="${leader}"
"${COMPOSE[@]}" stop "node${old_leader}" >/dev/null
new_leader="$(wait_for_leader)"
[[ "${new_leader}" != "${old_leader}" ]] || { printf 'Leader did not change.\n' >&2; exit 1; }

response="$("${COMPOSE[@]}" exec -T "node${new_leader}" wget -qO- --method=PUT \
    --header='Content-Type: application/json' \
    --header="X-Client-Id: ${client_id}" --header="X-Request-Id: ${request_id}" \
    --body-data="${body}" "http://127.0.0.1:600${new_leader}/kv/failover-key")"
[[ "${response}" == *'"index":'* ]] || { printf 'Retry failed: %s\n' "${response}" >&2; exit 1; }

value="$("${COMPOSE[@]}" exec -T "node${new_leader}" wget -qO- "http://127.0.0.1:600${new_leader}/kv/failover-key")"
[[ "${value}" == *'"value":"committed-once"'* ]] || { printf 'Unexpected value: %s\n' "${value}" >&2; exit 1; }
printf 'Request ID retry after failover completed successfully: node%s -> node%s.\n' "${old_leader}" "${new_leader}"
