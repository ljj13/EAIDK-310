#!/usr/bin/env python3
"""Run isolated WSS cases via SSH. Requires cryptography only on the operator host."""
import datetime as dt
import json
import subprocess
import sys
from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization as ser
from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.x509.oid import ExtendedKeyUsageOID, NameOID

NAME = 'eaidk-wg.internal'
PEM = ser.Encoding.PEM


def issue(name, parent=None, expired=False):
    key = ec.generate_private_key(ec.SECP256R1())
    subject = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, name)])
    now = dt.datetime.now(dt.timezone.utc)
    builder = (x509.CertificateBuilder().subject_name(subject)
               .issuer_name(parent[0].subject if parent else subject)
               .public_key(key.public_key()).serial_number(x509.random_serial_number())
               .not_valid_before(now - dt.timedelta(days=2))
               .not_valid_after(now + dt.timedelta(days=-1 if expired else 1))
               .add_extension(x509.BasicConstraints(ca=not parent, path_length=None), True))
    if parent:
        builder = (builder.add_extension(x509.SubjectAlternativeName([x509.DNSName(name)]), False)
                   .add_extension(x509.ExtendedKeyUsage([ExtendedKeyUsageOID.SERVER_AUTH]), False))
    return builder.sign(parent[1] if parent else key, hashes.SHA256()), key


REMOTE = r'''
import os, pathlib, socket, subprocess, tempfile, time, threading, contextlib, json, sys
os.umask(0o077)
exe = '/usr/local/bin/wstunnel'

def port(family, kind):
    with socket.socket(family, kind) as s:
        s.bind(('::1' if family == socket.AF_INET6 else '127.0.0.1', 0))
        return s.getsockname()[1]

@contextlib.contextmanager
def daemon(args, log):
    with open(log,'wb') as out:
        proc = subprocess.Popen([exe] + args, stdout=out, stderr=out, stdin=subprocess.DEVNULL)
        try:
            time.sleep(.3)
            if proc.poll() is not None:
                raise RuntimeError(pathlib.Path(log).read_text()[-600:])
            yield proc
        finally:
            proc.kill()
            proc.wait()

with tempfile.TemporaryDirectory(dir='/dev/shm') as work, socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as echo:
    os.chdir(work)
    ca, cases = json.load(sys.stdin)
    pathlib.Path('root.pem').write_text(ca)
    os.mkdir('empty')
    os.environ.update(SSL_CERT_FILE=work+'/root.pem', SSL_CERT_DIR=work+'/empty', NO_COLOR='1')
    os.environ.pop('SSLKEYLOGFILE',None)
    echo.bind(('127.0.0.1',0))
    target = '127.0.0.1:'+str(echo.getsockname()[1])
    def respond():
        while True:
            data, addr = echo.recvfrom(2048)
            echo.sendto(data,addr)
    threading.Thread(target=respond,daemon=True).start()
    for label, cert, key, identity, error in cases:
        pathlib.Path('server.pem').write_text(cert)
        pathlib.Path('server.key').write_text(key)
        remote = 'wss://[::1]:'+str(port(socket.AF_INET6,socket.SOCK_STREAM))
        local = port(socket.AF_INET,socket.SOCK_DGRAM)
        with daemon(['server','--restrict-to',target,'--tls-certificate','server.pem','--tls-private-key','server.key',remote],'server.log') as server, daemon(['client','--tls-verify-certificate','--tls-sni-override',identity,'--connection-retry-max-backoff','2s','-L',f'udp://127.0.0.1:{local}:{target}',remote],'client.log') as client, socket.socket(socket.AF_INET,socket.SOCK_DGRAM) as probe:
            nonce = os.urandom(32)
            probe.settimeout(3)
            probe.sendto(nonce,('127.0.0.1',local))
            try:
                ok = probe.recv(128)==nonce
            except socket.timeout:
                ok = False
            if server.poll() is not None or client.poll() is not None:
                raise RuntimeError((label, 'unexpected process exit'))
        logs = pathlib.Path('server.log').read_text()
        if ok != (not error) or error.lower() not in logs.lower():
            raise RuntimeError((label,ok,logs[-1100:]))
        attempts = logs.count('Accepting connection')
        # Each retry must reach a TLS fatal alert, not just the first one.
        if error and (attempts < 2 or attempts != logs.count(error)):
            raise RuntimeError((label,attempts,logs.count(error),'unaccounted retry'))
        print(label, error or 'UDP_ECHO', 'connections', attempts, 'PASS', flush=True)
    os.chdir('/')
'''


def main(host):
    root = issue('ephemeral trusted')
    other = issue('ephemeral unrelated')
    cases = []
    for label, parent, san, identity, error in [
        ('valid', root, NAME, NAME, ''),
        ('wrong_ca', other, NAME, NAME, 'fatal alert: UnknownCA'),
        ('wrong_san', root, 'other.internal', NAME, 'fatal alert: BadCertificate'),
        ('expired', root, NAME, NAME, 'fatal alert: CertificateExpired'),
        ('wrong_identity', root, NAME, 'wrong.internal', 'fatal alert: BadCertificate'),
        ('rotated_leaf', root, NAME, NAME, ''),
    ]:
        cert, key = issue(san, parent, label == 'expired')
        cases.append([label, cert.public_bytes(PEM).decode(),
                      key.private_bytes(PEM, ser.PrivateFormat.PKCS8, ser.NoEncryption()).decode(), identity, error])
    # Only temporary leaves and the public trust anchor travel to the board.
    import shlex
    cmd = ['ssh', '-oBatchMode=yes', '-oStrictHostKeyChecking=yes', host,
           'python3 -I -c ' + shlex.quote(REMOTE)]
    result = subprocess.run(cmd, input=json.dumps([root[0].public_bytes(PEM).decode(), cases]).encode(), timeout=65)
    return result.returncode


if __name__ == '__main__':
    sys.exit(main(sys.argv[1]))
