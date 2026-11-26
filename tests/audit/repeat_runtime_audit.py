#!/usr/bin/env python3
"""Isolated diagnostic audit; prints observations, not a passing safety gate."""
import http.client as http_client
import json
import os
from pathlib import Path
import signal
import socket
import struct
import subprocess
import tempfile
import time

BINARY = os.environ.get("RAFT_NODE_BINARY", "/tmp/opencode/repeat-audit-debug/raft_node")


def port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


def request_http(p, method, path, body=None, identity="audit"):
    connection = http_client.HTTPConnection("127.0.0.1", p, timeout=3)
    try:
        connection.request(method, path, body, {"X-Client-Id": "repeat", "X-Request-Id": identity})
        response = connection.getresponse()
        return response.status, response.read()
    finally:
        connection.close()


def raw(p, data):
    with socket.create_connection(("127.0.0.1", p), timeout=3) as sock:
        sock.sendall(data)
        result = b""
        while part := sock.recv(4096):
            result += part
        return result.split(b"\r\n", 1)[0].decode(errors="replace")


def rpc(p, payload):
    with socket.create_connection(("127.0.0.1", p), timeout=3) as sock:
        sock.sendall(struct.pack("!I", len(payload)) + payload)
        data = b""
        while len(data) < 14:
            part = sock.recv(14 - len(data))
            if not part:
                break
            data += part
        return data.hex()


def main():
    processes = []
    with tempfile.TemporaryDirectory(prefix="repeat-security-audit-") as temporary:
        root = Path(temporary)
        raft = {i: port() for i in (1, 2, 3)}
        web = {i: port() for i in (1, 2, 3)}

        def start(i, data=None, raft_port=None, http_port=None):
            args = [BINARY, "--id", str(i), "--bind", f"127.0.0.1:{raft_port or raft[i]}",
                    "--data", str(data or root / f"{i}.snapshot"),
                    "--http-bind", f"127.0.0.1:{http_port or web[i]}"]
            for peer in (1, 2, 3):
                if peer != i:
                    args += ["--peer", f"{peer}=127.0.0.1:{raft[peer]}"]
            log = open(root / f"process-{len(processes)}.log", "wb")
            process = subprocess.Popen(args, stdout=log, stderr=log)
            log.close()
            processes.append(process)
            return process

        try:
            for i in (1, 2, 3):
                start(i)
            deadline = time.monotonic() + 10
            leader = None
            while time.monotonic() < deadline:
                for i in (1, 2, 3):
                    try:
                        if json.loads(request_http(web[i], "GET", "/status")[1])["role"] == "Leader":
                            leader = i
                            break
                    except (OSError, ValueError):
                        pass
                if leader:
                    break
                time.sleep(0.1)
            assert leader, "no leader"
            p = web[leader]
            observations = {"leader": leader}
            observations["literal_cas_put"] = request_http(p, "PUT", "/kv/alias/cas", '{"value":"literal"}', "route")[0]
            observations["base_key_after_literal_cas_put"] = request_http(p, "GET", "/kv/alias")[1].decode()

            malformed = 'NOT_JSON "operations":[{"type":"put","key":"malformed","expected":"","value":"applied"}],"read_set":[]}TRAILING'
            observations["malformed_transaction"] = request_http(p, "POST", "/transactions/commit", malformed, "malformed")[0]
            observations["malformed_transaction_value"] = request_http(p, "GET", "/kv/malformed")[1].decode()
            observations["control_put"] = request_http(p, "PUT", "/kv/control", '{"value":"a\\u0001b"}', "control")[0]
            observations["control_get"] = request_http(p, "GET", "/kv/control")[1].decode()
            observations["surrogate_put"] = request_http(p, "PUT", "/kv/emoji", '{"value":"\\ud83d\\ude00"}', "emoji")[0]
            observations["surrogate_get_hex"] = request_http(p, "GET", "/kv/emoji")[1].hex()
            observations["transaction_brace_in_string"] = request_http(p, "POST", "/transactions/commit",
                json.dumps({"operations": [{"type": "put", "key": "brace", "expected": "", "value": "a}b"}], "read_set": []}), "brace")[0]
            observations["transfer_encoding_accepted"] = raw(p,
                b"GET /status HTTP/1.1\r\nHost: localhost\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n")
            observations["content_length_garbage_accepted"] = raw(p,
                b"GET /status HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0garbage\r\n\r\n")

            slow = socket.create_connection(("127.0.0.1", p), timeout=3)
            for chunk in (b"G", b"E", b"T", b" /status", b" HTTP/1.1\r\nHost: localhost\r\n\r\n"):
                slow.sendall(chunk)
                time.sleep(0.2)
            observations["slow_headers_over_500ms"] = slow.recv(4096).split(b"\r\n")[0].decode()
            slow.close()

            # A second process is allowed to open the same persistent state.
            clone_port = port()
            clone = start(leader, data=root / f"{leader}.snapshot", raft_port=port(), http_port=clone_port)
            time.sleep(0.12)
            observations["duplicate_data_owner_alive"] = clone.poll() is None
            clone.send_signal(signal.SIGTERM)
            clone.wait(timeout=5)

            # Inspect resource growth without exhausting the machine.
            follower = next(i for i in (1, 2, 3) if i != leader)
            pid = processes[follower - 1].pid
            def memory():
                return {line.split(':')[0]: line.split(':', 1)[1].strip()
                        for line in Path(f"/proc/{pid}/status").read_text().splitlines()
                        if line.startswith(("VmSize:", "VmRSS:", "Threads:"))}
            observations["tcp_resources_before"] = memory()
            for _ in range(300):
                rpc(raft[follower], struct.pack("!BQIQQ", 1, 0, 999, 0, 0))
            observations["tcp_resources_after_300_rpcs"] = memory()

            # A non-member can inject committed data into a follower.
            target_status = json.loads(request_http(web[follower], "GET", "/status")[1])
            term = target_status["term"] + 100
            index = target_status["last_log_index"] + 1
            prev_term = target_status["term"]
            def string(value):
                value = value.encode()
                return struct.pack("!I", len(value)) + value
            payload = struct.pack("!BQIQQI", 2, term, 999, index - 1, prev_term, 1)
            payload += struct.pack("!QQB", term, index, 0)
            payload += string("injected") + string("forged") + string("") + string("") + string("")
            payload += struct.pack("!IIQ", 0, 0, index)
            observations["nonmember_append_reply"] = rpc(raft[follower], payload)
            observations["nonmember_append_status"] = json.loads(request_http(web[follower], "GET", "/status")[1])

            # Separate cluster to measure oversized HTTP admission without forged log interference.
            print(json.dumps(observations, indent=2))
        finally:
            for process in processes:
                if process.poll() is None:
                    process.terminate()
            for process in processes:
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


if __name__ == "__main__":
    main()
