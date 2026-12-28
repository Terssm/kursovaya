#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROJECT="raftkv-scenario-lab-${$}"
COMPOSE=(docker compose -p "${PROJECT}" -f "${ROOT_DIR}/docker-compose.yml")
export RAFT_CONTAINER_PREFIX="${PROJECT}-node"
export RAFT_NETWORK_NAME="${PROJECT}_raft_transport"
export MANAGEMENT_NETWORK_NAME="${PROJECT}_management"
export DASHBOARD_BACKEND_PORT="5901"
export DASHBOARD_PORT="8081"
API="http://127.0.0.1:${DASHBOARD_BACKEND_PORT}"
MAJORITY="${SCENARIO_LAB_MAJORITY:-1,2,3}"
IFS=',' read -r MAJORITY_A MAJORITY_B MAJORITY_C <<<"${MAJORITY}"
MAJORITY_JSON="[${MAJORITY_A},${MAJORITY_B},${MAJORITY_C}]"

cleanup() {
    "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

require_tools() {
    command -v docker >/dev/null
    command -v curl >/dev/null
    command -v python3 >/dev/null
}

json_field() {
    local field="$1"
    python3 -c 'import json,sys; value=json.load(sys.stdin); print(value[sys.argv[1]])' "${field}"
}

wait_for_cluster() {
    local deadline=$((SECONDS + 90)) payload first
    while (( SECONDS < deadline )); do
        payload="$(curl --fail --silent "${API}/api/cluster" || true)"
        if [[ -n "${payload}" ]] && python3 -c 'import json,sys; p=json.load(sys.stdin); raise SystemExit(0 if p.get("healthy_count") == 5 and p.get("quorum") and p.get("leader_id") is not None else 1)' <<<"${payload}"; then
            sleep 3
            payload="$(curl --fail --silent "${API}/api/cluster" || true)"
            if [[ -n "${payload}" ]] && python3 -c 'import json,sys; p=json.load(sys.stdin); raise SystemExit(0 if p.get("healthy_count") == 5 and p.get("quorum") and p.get("leader_id") is not None else 1)' <<<"${payload}"; then return 0; fi
        fi
        sleep 1
    done
    return 1
}

wait_for_phase() {
    local expected="$1" deadline=$((SECONDS + 90)) payload phase
    while (( SECONDS < deadline )); do
        payload="$(curl --fail --silent "${API}/api/scenarios/status" || true)"
        phase="$(printf '%s' "${payload}" | json_field phase 2>/dev/null || true)"
        [[ "${phase}" == "${expected}" ]] && return 0
        sleep 1
    done
    printf 'Scenario did not reach phase %s. Last status: %s\n' "${expected}" "${payload}" >&2
    return 1
}

select_stable_follower() {
    local deadline=$((SECONDS + 30)) first second follower
    while (( SECONDS < deadline )); do
        first="$(curl --fail --silent "${API}/api/cluster" || true)"
        sleep 2
        second="$(curl --fail --silent "${API}/api/cluster" || true)"
        follower="$(printf '%s' "${second}" | python3 -c 'import json,sys; p=json.load(sys.stdin); print(next((n["node_id"] for n in p["nodes"] if n.get("healthy") and n.get("status",{}).get("role") == "Follower"), ""))' 2>/dev/null || true)"
        if [[ -n "${follower}" ]] && printf '%s' "${first}" | python3 -c 'import json,sys; p=json.load(sys.stdin); node=int(sys.argv[1]); raise SystemExit(0 if any(n.get("node_id") == node and n.get("healthy") and n.get("status", {}).get("role") == "Follower" for n in p["nodes"]) else 1)' "${follower}"; then
            printf '%s\n' "${follower}"
            return 0
        fi
        sleep 1
    done
    return 1
}

start_scenario() {
    local scenario="$1" body="$2"
    local attempts=0
    while true; do
        curl --fail --silent -X POST "${API}/api/scenarios/${scenario}/start" -H 'Content-Type: application/json' -d "${body}" >/dev/null
        if wait_for_phase Completed; then break; fi
        if [[ "${scenario}" != "stop-follower" || "${attempts}" -ge 2 ]]; then return 1; fi
        attempts=$((attempts + 1))
        follower="$(select_stable_follower)"
        body="{\"node\":${follower}}"
    done
    curl --fail --silent "${API}/api/scenarios/status" | python3 -c 'import json,sys; p=json.load(sys.stdin); checks=p.get("verification", []); raise SystemExit(0 if checks and all(v.get("result") == "Passed" for v in checks) else 1)'
}

restore_scenario() {
    curl --fail --silent -X POST "${API}/api/scenarios/restore" >/dev/null
    wait_for_phase Restored
    wait_for_cluster
    curl --fail --silent "${API}/api/scenarios/status" | python3 -c 'import json,sys; p=json.load(sys.stdin); checks=p.get("verification", []); raise SystemExit(0 if p.get("phase") == "Restored" and checks and checks[-1].get("result") == "Passed" else 1)'
}

require_tools
"${COMPOSE[@]}" up --build -d >/dev/null
until curl --fail --silent "${API}/health" >/dev/null; do sleep 1; done
wait_for_cluster

printf 'Scenario Lab integration: Kill Leader\n'
start_scenario kill-leader '{}'
restore_scenario

printf 'Scenario Lab integration: Stop Follower\n'
follower="$(select_stable_follower)"
start_scenario stop-follower "{\"node\":${follower}}"
restore_scenario

printf 'Scenario Lab integration: Lose Quorum\n'
start_scenario lose-quorum '{"nodes":[1,2,3]}'
restore_scenario

printf 'Scenario Lab integration: Network Partition\n'
start_scenario network-partition "{\"majority\":${MAJORITY_JSON}}"
restore_scenario

printf 'Scenario Lab integration completed successfully for project %s.\n' "${PROJECT}"
