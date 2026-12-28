#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPOSE=(docker compose -f "${ROOT_DIR}/docker-compose.yml")
NETWORK="kursovaya_default"

cleanup() {
    "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

"${COMPOSE[@]}" up --build -d >/dev/null

container_name() {
    printf 'kursovaya-node%s-1\n' "$1"
}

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

wait_for_value() {
    local id="$1" key="$2" expected="$3" deadline=$((SECONDS + 30)) value
    while (( SECONDS < deadline )); do
        value="$(request "${id}" GET "/kv/${key}" || true)"
        if [[ "${value}" == *"\"value\":\"${expected}\""* ]]; then return 0; fi
        sleep 1
    done
    printf 'Value %s=%s was not visible on node%s.\n' "${key}" "${expected}" "${id}" >&2
    return 1
}

field_number() {
    local payload="$1" field="$2"
    printf '%s\n' "${payload}" | sed -n "s/.*\"${field}\":\([0-9][0-9]*\).*/\1/p"
}

wait_for_applied_index() {
    local id="$1" expected="$2" deadline=$((SECONDS + 30)) status applied
    while (( SECONDS < deadline )); do
        status="$(status_of "${id}")"
        applied="$(field_number "${status}" last_applied)"
        if [[ -n "${applied}" && "${applied}" -ge "${expected}" ]]; then return 0; fi
        sleep 1
    done
    printf 'Node%s did not apply index %s. Last status: %s\n' "${id}" "${expected}" "${status}" >&2
    return 1
}

leader="$(wait_for_leader)"
printf 'Initial leader: node%s\n' "${leader}"
request "${leader}" PUT /kv/before-partition '{"value":"before"}' >/dev/null
wait_for_value "${leader}" before-partition before

# Isolate two nodes from the Compose bridge. The remaining three retain quorum.
minority=""
for id in 1 2 3 4 5; do
    if [[ "${id}" != "${leader}" && -z "${minority}" ]]; then minority="${id}"; continue; fi
    if [[ "${id}" != "${leader}" && "${minority}" != "${id}" && -z "${minority_second:-}" ]]; then minority_second="${id}"; fi
done
: "${minority_second:?failed to select partition minority}"

for id in "${minority}" "${minority_second}"; do
    docker network disconnect "${NETWORK}" "$(container_name "${id}")"
done
printf 'Partitioned minority: node%s,node%s\n' "${minority}" "${minority_second}"

leader_after_partition="$(wait_for_leader)"
[[ -n "${leader_after_partition}" ]] || exit 1
request "${leader_after_partition}" PUT /kv/during-partition '{"value":"majority"}' >/dev/null
wait_for_value "${leader_after_partition}" during-partition majority
expected_applied="$(field_number "$(status_of "${leader_after_partition}")" last_applied)"
[[ -n "${expected_applied}" ]] || { printf 'Could not read leader last_applied.\n' >&2; exit 1; }
printf 'Majority continued writes with leader node%s.\n' "${leader_after_partition}"

# The disconnected nodes cannot reach quorum and should not successfully write.
for id in "${minority}" "${minority_second}"; do
    if request "${id}" PUT /kv/minority-write '{"value":"must-fail"}' >/dev/null 2>&1; then
        printf 'Minority node%s unexpectedly committed a write.\n' "${id}" >&2
        exit 1
    fi
done

for id in "${minority}" "${minority_second}"; do
    # Re-add the Compose service alias so peers can resolve node{id} again.
    docker network connect --alias "node${id}" "${NETWORK}" "$(container_name "${id}")"
done
printf 'Partition healed. Waiting for catch-up.\n'

for id in 1 2 3 4 5; do
    wait_for_applied_index "${id}" "${expected_applied}"
done

printf 'Docker process-level partition demo completed successfully.\n'
