#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
COMPOSE=(docker compose -f "${ROOT_DIR}/docker-compose.yml")

cleanup() {
    "${COMPOSE[@]}" down --volumes --remove-orphans >/dev/null 2>&1 || true
}
trap cleanup EXIT INT TERM

"${COMPOSE[@]}" up --build -d

wait_for_url() {
    local url="$1"
    local deadline=$((SECONDS + 45))
    while (( SECONDS < deadline )); do
        if curl --fail --silent --show-error "${url}" >/dev/null; then
            return 0
        fi
        sleep 1
    done
    printf 'Timed out waiting for %s\n' "${url}" >&2
    return 1
}

wait_for_url http://127.0.0.1:5900/health
wait_for_url http://127.0.0.1:8080/

cluster_json="$(curl --fail --silent http://127.0.0.1:5900/api/cluster)"
python3 - "${cluster_json}" <<'PY'
import json
import sys
payload = json.loads(sys.argv[1])
assert isinstance(payload["nodes"], list) and payload["nodes"]
assert isinstance(payload["healthy_count"], int)
assert isinstance(payload["quorum"], bool)
assert isinstance(payload["ready"], bool)
assert payload["healthy_count"] == sum(1 for node in payload["nodes"] if node["healthy"])
assert payload["ready"] == (payload["quorum"] and payload["leader_id"] is not None)
for node in payload["nodes"]:
    if node["healthy"]:
        for field in ("node_id", "term", "role", "commit_index", "last_applied", "last_log_index"):
            assert field in node["status"]
PY

printf 'Docker Compose demo completed successfully.\n'
printf 'Dashboard: http://127.0.0.1:8080/\n'
printf 'Backend:   http://127.0.0.1:5900/api/cluster\n'
