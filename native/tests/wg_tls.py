"""Run inside a fresh unshare -n with only lo up; ephemeral PKI only."""
import os
from pathlib import Path
import socket
import ssl
import subprocess
import sys
import tempfile
import threading


def openssl(*args):
    return subprocess.run(['openssl', *args], check=True, capture_output=True,
                          timeout=10, text=True).stdout.strip()


def issue(label, days):
    openssl('req', '-new', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
            '-nodes', '-subj', '/CN=test.internal', '-out', label+'.csr', '-keyout', label+'.key')
    openssl('x509', '-req', '-in', label+'.csr', '-CA', 'ca.pem', '-CAkey', 'ca.key',
            '-CAcreateserial', '-days', str(days), '-extfile', 'extensions', '-out', label+'.pem')


def serve(listener, ctx):
    with listener.accept()[0] as client:
        client.settimeout(8)
        try:
            with ctx.wrap_socket(client, server_side=True) as tls:
                tls.recv(1)
        except ssl.SSLError:
            pass  # Negative tests send fatal alerts.


def check(role, label, expected, name='test.internal', ca='ca.pem'):
    pem = label+'.pem'
    with socket.socket(socket.AF_INET6) as listener:
        listener.bind(('::1', 0))
        listener.listen(1)
        listener.settimeout(8)
        endpoint = f'[::1]:{listener.getsockname()[1]}'
        sni = []
        if role == 'board':
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(pem, label+'.key')
            ctx.set_servername_callback(lambda sock, host, context: sni.append(host))
            worker = threading.Thread(target=serve, args=(listener, ctx))
            worker.start()
        p = subprocess.run([*sys.argv[1:], name, endpoint, ca, pem, role],
                           text=True, capture_output=True, timeout=9,
                           env=dict(os.environ, SSL_CERT_FILE=str(Path('ca.pem').resolve())))
        if role == 'board':
            worker.join(9)
            assert not worker.is_alive() and sni == [name], (sni, p)
    if expected == 'reject':
        output = 'tls_live=failed-or-unreachable\n' if role == 'board' else 'tls_disk=invalid\n'
    else:
        output = ('tls_live' if role == 'board' else 'tls_disk')+'=verified\n'
        for kind, path in [('leaf', pem), ('ca', ca)]:
            date = openssl('x509', '-in', path, '-noout', '-enddate').split('=', 1)[1]
            output += f'{kind}_expiry={date}\n'
        output += f'expiry_warning_30d={int(expected == "warn")}\n'
    assert p.returncode == int(expected != 'ok') and p.stdout == output, (p, output)


if {name for _, name in socket.if_nameindex()} != {'lo'}:
    raise SystemExit('isolated loopback namespace required')
with tempfile.TemporaryDirectory() as tmp:
    os.chdir(tmp)
    for ca in ['ca', 'other']:
        openssl('req', '-x509', '-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:P-256',
                '-nodes', '-days', '365', '-subj', '/CN='+ca, '-addext', 'basicConstraints=critical,CA:TRUE',
                '-out', ca+'.pem', '-keyout', ca+'.key')
    Path('extensions').write_text('subjectAltName=DNS:test.internal\nextendedKeyUsage=serverAuth\n')
    issue('good', 90)
    issue('short', 7)
    issue('expired', -1)
    Path('extensions').write_text('subjectAltName=DNS:test.internal\nextendedKeyUsage=clientAuth\n')
    issue('client', 90)
    for side in ['board', 'server']:
        check(side, 'good', 'ok')
        check(side, 'short', 'warn')
        check(side, 'expired', 'reject')
        check(side, 'client', 'reject')
        check(side, 'good', 'reject', name='wrong.internal')
        check(side, 'good', 'reject', ca='other.pem')
        print(side, '6/6')
