#!/usr/bin/env python3
import http.client
import json
import os
import pathlib
import random
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[1]
BINARY = pathlib.Path(os.environ.get("RAFT_NODE_BINARY", ROOT / "build" / "raft_node"))
SEED = int(os.environ.get("RAFT_R11_SEED", "20261126"))
random.seed(SEED)
RAFT_BASE = 6400
HTTP_BASE = 6500
IDS = [1, 2, 3, 4, 5]
processes = {}
trace = []


def status(node):
    connection = http.client.HTTPConnection("127.0.0.1", HTTP_BASE + node, timeout=1)
    try:
        connection.request("GET", "/status")
        response = connection.getresponse()
        body = response.read().decode()
        if response.status != 200:
            return None
        return json.loads(body)
    except (OSError, ValueError, http.client.HTTPException):
        return None
    finally:
        connection.close()


def request(node, method, path, body=None, client="r11", request_id="1"):
    connection = http.client.HTTPConnection("127.0.0.1", HTTP_BASE + node, timeout=3)
    headers = {"Content-Type": "application/json", "X-Client-Id": client, "X-Request-Id": request_id}
    try:
        connection.request(method, path, body=body, headers=headers)
        response = connection.getresponse()
        return response.status, response.read().decode()
    finally:
        connection.close()


def leader():
    candidates = []
    for node in IDS:
        value = status(node)
        if value and value.get("role") == "Leader":
            candidates.append((value.get("term", -1), node))
    return max(candidates)[1] if candidates else None


def wait_leader(timeout=12):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        value = leader()
        if value is not None:
            return value
        time.sleep(0.1)
    raise RuntimeError("leader election timeout")


def start(node, directory):
    peers = []
    for peer in IDS:
        if peer != node:
            peers += ["--peer", f"{peer}=127.0.0.1:{RAFT_BASE + peer}"]
    log = open(directory / f"node-{node}.log", "w")
    processes[node] = subprocess.Popen([
        str(BINARY), "--id", str(node), "--bind", f"127.0.0.1:{RAFT_BASE + node}",
        *peers, "--data", str(directory / f"node-{node}.snapshot"),
        "--http-bind", f"127.0.0.1:{HTTP_BASE + node}"], stdout=log, stderr=log)


def stop(node):
    process = processes.get(node)
    if process and process.poll() is None:
        process.send_signal(signal.SIGTERM)
        try:
            process.wait(timeout=4)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=2)


def put(node, key, value, identity):
    status_code, body = request(node, "PUT", "/kv/" + key, json.dumps({"value": value}), "r11", identity)
    if status_code != 200:
        raise RuntimeError(f"PUT failed {status_code}: {body}")
    payload = json.loads(body)
    if not isinstance(payload.get("index"), int):
        raise RuntimeError(f"PUT response has no index: {body}")
    return payload["index"]


def get(node, key):
    status_code, body = request(node, "GET", "/kv/" + key, None, "r11-read", key)
    if status_code != 200:
        raise RuntimeError(f"GET failed {status_code}: {body}")
    return json.loads(body)["value"]


def raw_lost_response(node, key, value, identity):
    body = json.dumps({"value": value}).encode()
    payload = (f"PUT /kv/{key} HTTP/1.1\r\nHost: localhost\r\n"
               f"Content-Type: application/json\r\nX-Client-Id: r11\r\n"
               f"X-Request-Id: {identity}\r\nContent-Length: {len(body)}\r\n"
               "Connection: close\r\n\r\n").encode() + body
    sock = socket.create_connection(("127.0.0.1", HTTP_BASE + node), timeout=3)
    sock.sendall(payload)
    time.sleep(0.3)
    sock.close()


def main():
    if not BINARY.exists():
        raise RuntimeError(f"binary missing: {BINARY}")
    with tempfile.TemporaryDirectory(prefix="raft-r11-") as temporary:
        directory = pathlib.Path(temporary)
        try:
            for node in IDS:
                start(node, directory)
            current = wait_leader()
            trace.append({"event": "initial_leader", "node": current, "seed": SEED})

            expected = {}
            for index in range(12):
                key = f"history-{index}"
                value = f"value-{index}"
                put(current, key, value, f"put-{index}")
                expected[key] = value
                if get(current, key) != value:
                    raise RuntimeError("history read mismatch")
            trace.append({"event": "mixed_history", "operations": 12})

            old = current
            stop(old)
            current = wait_leader()
            trace.append({"event": "leader_failover", "old": old, "new": current})
            for key, value in expected.items():
                if get(current, key) != value:
                    raise RuntimeError(f"recovery value mismatch: {key}")

            minority = next(node for node in IDS if node not in (current, old))
            stop(minority)
            trace.append({"event": "follower_failure", "node": minority})
            put(current, "during-failure", "ok", "during-failure")
            if get(current, "during-failure") != "ok":
                raise RuntimeError("majority write/read failed")
            start(minority, directory)
            time.sleep(1.0)

            lost_key = "lost-response"
            raw_lost_response(current, lost_key, "once", "lost-1")
            stop(current)
            replacement = wait_leader()
            status_code, body = request(replacement, "PUT", "/kv/" + lost_key,
                                        json.dumps({"value": "once"}), "r11", "lost-1")
            if status_code != 200 or not isinstance(json.loads(body).get("index"), int):
                raise RuntimeError(f"lost response retry failed: {status_code} {body}")
            if get(replacement, lost_key) != "once":
                raise RuntimeError("lost response value mismatch")
            trace.append({"event": "lost_response_retry", "old": current, "new": replacement})

            for node in IDS:
                if processes.get(node) and processes[node].poll() not in (None, 0):
                    raise RuntimeError(f"worker exited with failure: node {node}")
            (directory / "trace.json").write_text(json.dumps(trace, indent=2))
            print(json.dumps({"seed": SEED, "events": len(trace), "result": "passed"}))
        finally:
            for node in IDS:
                stop(node)


if __name__ == "__main__":
    try:
        main()
    except Exception as error:
        print(f"R11 gate failed: {error}", file=sys.stderr)
        sys.exit(1)
