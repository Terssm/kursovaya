#!/usr/bin/env bash

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BINARY="${RAFT_NODE_BINARY:-${ROOT_DIR}/build/raft_node}"
RUN_DIR="${RAFT_RUN_DIR:-$(mktemp -d /tmp/raft-kv-http.XXXXXX)}"
NODE_IDS=(1 2 3)
declare -A PIDS=()

if [[ ! -x "${BINARY}" ]]; then
    printf 'raft_node executable not found: %s\n' "${BINARY}" >&2
    exit 1
fi

mkdir -p "${RUN_DIR}"
cleanup() {
    for id in "${NODE_IDS[@]}"; do
        kill -TERM "${PIDS[${id}]:-}" 2>/dev/null || true
    done
    for id in "${NODE_IDS[@]}"; do
        wait "${PIDS[${id}]:-}" 2>/dev/null || true
    done
    printf 'Logs and snapshots: %s\n' "${RUN_DIR}"
}
trap cleanup EXIT INT TERM

start_node() {
    local id="$1"
    local raft_port=$((5300 + id))
    local http_port=$((5400 + id))
    local peers=()
    for peer_id in "${NODE_IDS[@]}"; do
        if [[ "${peer_id}" != "${id}" ]]; then
            peers+=(--peer "${peer_id}=127.0.0.1:$((5300 + peer_id))")
        fi
    done
    "${BINARY}" --id "${id}" --bind "127.0.0.1:${raft_port}" \
        "${peers[@]}" --data "${RUN_DIR}/node-${id}.snapshot" \
        --http-bind "127.0.0.1:${http_port}" \
        >"${RUN_DIR}/node-${id}.log" 2>&1 &
    PIDS[${id}]="$!"
}

for id in "${NODE_IDS[@]}"; do start_node "${id}"; done

leader=""
deadline=$((SECONDS + 8))
while [[ -z "${leader}" && SECONDS -lt deadline ]]; do
    for id in "${NODE_IDS[@]}"; do
        status="$(curl -sS --max-time 1 "http://127.0.0.1:$((5400 + id))/status" || true)"
        if [[ "${status}" == *'"role":"Leader"'* ]]; then
            leader="${id}"
            break
        fi
    done
    sleep 0.1
done
[[ -n "${leader}" ]] || { printf 'HTTP status did not expose a leader.\n' >&2; exit 1; }
printf 'HTTP leader: node %s\n' "${leader}"

health="$(curl -sS --fail "http://127.0.0.1:$((5400 + leader))/health")"
[[ "${health}" == '{"status":"ok"}' ]] || { printf 'Unexpected health response: %s\n' "${health}" >&2; exit 1; }

put_status="$(curl -sS -o "${RUN_DIR}/put.response" -w '%{http_code}' \
    -X PUT -H 'Content-Type: application/json' \
    -H 'X-Client-Id: http-demo' -H 'X-Request-Id: put-1' \
    -d '{"value":"http-value"}' "http://127.0.0.1:$((5400 + leader))/kv/http-key")"
[[ "${put_status}" == 200 ]] || { printf 'PUT failed with HTTP %s\n' "${put_status}" >&2; exit 1; }

get_response="$(curl -sS --fail "http://127.0.0.1:$((5400 + leader))/kv/http-key")"
[[ "${get_response}" == *'"value":"http-value"'* ]] || {
    printf 'Unexpected GET response: %s\n' "${get_response}" >&2
    exit 1
}

delete_status="$(curl -sS -o "${RUN_DIR}/delete.response" -w '%{http_code}' \
    -X DELETE -H 'X-Client-Id: http-demo' -H 'X-Request-Id: delete-1' \
    "http://127.0.0.1:$((5400 + leader))/kv/http-key")"
[[ "${delete_status}" == 200 ]] || { printf 'DELETE failed with HTTP %s\n' "${delete_status}" >&2; exit 1; }

printf 'HTTP health, status, PUT, GET and DELETE passed.\n'

cas_status="$(curl -sS -o "${RUN_DIR}/cas.response" -w '%{http_code}' \
    -X POST -H 'Content-Type: application/json' \
    -H 'X-Client-Id: http-demo' -H 'X-Request-Id: cas-1' \
    -d '{"expected":"","value":"cas-value"}' \
    "http://127.0.0.1:$((5400 + leader))/kv/cas-key/cas")"
[[ "${cas_status}" == 200 ]] || { printf 'CAS failed with HTTP %s\n' "${cas_status}" >&2; exit 1; }
cas_get="$(curl -sS --fail "http://127.0.0.1:$((5400 + leader))/kv/cas-key")"
[[ "${cas_get}" == *'"value":"cas-value"'* ]] || {
    printf 'Unexpected CAS GET response: %s\n' "${cas_get}" >&2
    exit 1
}
printf 'HTTP CAS passed.\n'

follower=""
for id in "${NODE_IDS[@]}"; do
    if [[ "${id}" != "${leader}" ]]; then
        follower="${id}"
        break
    fi
done
follower_status="$(curl -sS -o "${RUN_DIR}/follower-put.response" -w '%{http_code}' \
    -X PUT -H 'Content-Type: application/json' -d '{"value":"must-fail"}' \
    -H 'X-Client-Id: http-demo' -H 'X-Request-Id: follower-put-1' \
    "http://127.0.0.1:$((5400 + follower))/kv/follower-key")"
[[ "${follower_status}" == 503 ]] || {
    printf 'Follower write unexpectedly returned HTTP %s\n' "${follower_status}" >&2
    exit 1
}

kill -TERM "${PIDS[${leader}]}"
wait "${PIDS[${leader}]}" 2>/dev/null || true
PIDS[${leader}]=

new_leader=""
deadline=$((SECONDS + 8))
while [[ -z "${new_leader}" && SECONDS -lt deadline ]]; do
    for id in "${NODE_IDS[@]}"; do
        [[ "${id}" == "${leader}" ]] && continue
        status="$(curl -sS --max-time 1 "http://127.0.0.1:$((5400 + id))/status" || true)"
        if [[ "${status}" == *'"role":"Leader"'* ]]; then
            new_leader="${id}"
            break
        fi
    done
    sleep 0.1
done
[[ -n "${new_leader}" ]] || { printf 'HTTP failover did not elect a new leader.\n' >&2; exit 1; }
failover_get="$(curl -sS --fail "http://127.0.0.1:$((5400 + new_leader))/kv/cas-key")"
[[ "${failover_get}" == *'"value":"cas-value"'* ]] || {
    printf 'Value was not readable after HTTP leader failover: %s\n' "${failover_get}" >&2
    exit 1
}
printf 'HTTP follower rejection and leader failover passed.\n'
