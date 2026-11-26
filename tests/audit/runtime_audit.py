import http.client
import json
import os
import pathlib
import socket
import subprocess
import tempfile
import time

ROOT = pathlib.Path(__file__).resolve().parents[2]
AUDIT_BINARY = os.environ.get('RAFT_AUDIT_BINARY', '/tmp/opencode/release_audit_test')

def free_port():
    with socket.socket() as s:
        s.bind(('127.0.0.1', 0))
        return s.getsockname()[1]

raft_ports = [free_port() for _ in range(3)]
http_ports = [free_port() for _ in range(3)]
processes = []
logs = []

def request(i, method, path, body=None):
    connection = http.client.HTTPConnection('127.0.0.1', http_ports[i], timeout=3)
    try:
        connection.request(method, path, body=body, headers={'Content-Type': 'application/json'})
        response = connection.getresponse()
        return response.status, response.read().decode()
    finally:
        connection.close()

with tempfile.TemporaryDirectory(prefix='release-audit-', dir='/tmp/opencode') as temp:
    try:
        for i in range(3):
            args = [str(ROOT/'build/raft_node'), '--id', str(i+1), '--bind', f'127.0.0.1:{raft_ports[i]}',
                    '--http-bind', f'127.0.0.1:{http_ports[i]}', '--data', f'{temp}/{i}.snapshot']
            for j in range(3):
                if j != i:
                    args += ['--peer', f'{j+1}=127.0.0.1:{raft_ports[j]}']
            log = open(f'{temp}/{i}.log', 'w')
            logs.append(log)
            processes.append(subprocess.Popen(args, stdout=log, stderr=log))
        leader = None
        for _ in range(80):
            for i in range(3):
                try:
                    status, body = request(i, 'GET', '/status')
                    if status == 200 and json.loads(body).get('role') == 'Leader':
                        leader = i
                        break
                except (OSError, ValueError):
                    pass
            if leader is not None:
                break
            time.sleep(.1)
        assert leader is not None, 'no leader'
        print('Leader:', leader+1, flush=True)
        for key in ['client-process-a', 'client-process-b']:
            result = subprocess.run([AUDIT_BINARY, '--http-put', str(http_ports[leader]), key], timeout=10)
            print('Independent HttpClient process:', key, 'exit=', result.returncode, flush=True)
        print('Actual first key:', request(leader, 'GET', '/kv/client-process-a'), flush=True)
        print('Actual second key:', request(leader, 'GET', '/kv/client-process-b'), flush=True)
        for index, value in enumerate(['a"b', 'a\\b', 'a\nb']):
            key = f'json-{index}'
            print('JSON roundtrip', repr(value), request(leader, 'PUT', '/kv/'+key, json.dumps({'value':value})),
                  request(leader, 'GET', '/kv/'+key), flush=True)
        body = '{"operations":[{"type":"put","key":"malformed-prefix","expected":"","value":"written"},BROKEN]}'
        print('Malformed transaction:', request(leader, 'POST', '/transactions/commit', body), flush=True)
        print('Malformed transaction side effect:', request(leader, 'GET', '/kv/malformed-prefix'), flush=True)
        victim = (leader+1) % 3
        stalled = socket.create_connection(('127.0.0.1', raft_ports[victim]), timeout=2)
        stalled.sendall(b'\x00')
        time.sleep(.1)
        processes[victim].terminate()
        try:
            processes[victim].wait(timeout=2)
            print('TCP partial frame shutdown: exited', flush=True)
        except subprocess.TimeoutExpired:
            print('TCP partial frame shutdown: HUNG after SIGTERM for >2s', flush=True)
        stalled.close()
    finally:
        for p in processes:
            if p.poll() is None:
                p.terminate()
        for p in processes:
            try:
                p.wait(timeout=3)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        for log in logs:
            log.close()
