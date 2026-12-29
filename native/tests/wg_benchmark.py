"""Exercise actual iperf3 in unshare -n. Arguments: iperf3 [emulator ...] wg-probes-test."""
import socket
import subprocess
import sys
import time


def listener():
    return subprocess.check_output(['ss', '-Hln4t', 'sport = :35215'], text=True, timeout=2)


if {name for _, name in socket.if_nameindex()} != {'lo'} or listener():
    raise SystemExit('requires a clean loopback namespace')
cmd = [*sys.argv[2:], sys.argv[1]]
for direction in ['up', 'down']:
    with subprocess.Popen([*cmd, 'server'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True) as server:
        try:
            deadline = time.monotonic()+5
            while server.poll() is None and time.monotonic() < deadline:
                if '127.0.0.1%lo:35215' in listener():
                    break
                time.sleep(.05)
            else:
                raise RuntimeError('no interface-bound listener', listener(), server.poll())
            client = subprocess.run([*cmd, direction], timeout=30, text=True, capture_output=True)
            report = server.communicate(timeout=15)[0]
            assert client.returncode == server.returncode == 0, (client, report)
            server_role = 'receiver' if direction == 'up' else 'sender'
            assert server_role in report and not listener(), (report, listener())
            assert 'sender' in client.stdout and 'receiver' in client.stdout, client
            print(direction, next(line for line in client.stdout.splitlines() if 'receiver' in line))
        finally:
            if server.poll() is None:
                server.terminate()
                server.wait(timeout=5)
