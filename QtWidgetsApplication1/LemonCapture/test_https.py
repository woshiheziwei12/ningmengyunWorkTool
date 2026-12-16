"""Real TLS on both sides of a loopback-only proxy. No OS trust changes."""
import asyncio
import datetime
import json
import ssl
import tempfile
import os
import sys
import subprocess
from unittest.mock import patch
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import NameOID
from engine import Options, Reporter, create_master, run_master, local_mode
from mitmproxy.proxy.mode_servers import LocalRedirectorInstance


def check_pipe(folder):
    # Same isolated interpreter and redirected streams as the GUI. The OS
    # redirector is substituted before any proxy instance is created.
    code = """
import sys, asyncio
from unittest.mock import patch
sys.path.insert(0, sys.argv[1])
import engine
calls = []
class Device:
    def set_intercept(self, spec):
        calls.append(spec)
async def create(*args):
    return Device()
with patch('mitmproxy_rs.local.start_local_redirector', create):
    asyncio.run(engine.run(6100,11124))
assert len(calls)==2 and calls[0].startswith("6100,11124,!") and calls[-1]=="", calls
"""
    args = [sys.executable, "-I", "-B", "-u", "-c", code, str(Path(__file__).parent.resolve())]
    with subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                          env=dict(os.environ, LOCALAPPDATA=str(folder)), text=True) as proc:
        try:
            assert proc.stdout.readline().strip() == "READY"
            proc.stdin.close()
            assert proc.wait(timeout=10)==0, proc.stderr.read()
        finally:
            if proc.poll() is None:
                proc.kill()
    print("PIPE PASS: ready -> GUI pipe closed -> detached and exited")


async def scope_test(folder):
    # Run mitmproxy's real LocalMode parser and lifecycle with a fake OS device.
    specs = []
    class FakeRedirector:
        def set_intercept(self, value):
            specs.append(value)

    async def fake_start(*args):
        return FakeRedirector()

    ready = asyncio.Event()
    def receive(name, data=None):
        if name == "READY":
            ready.set()

    with patch("mitmproxy_rs.local.start_local_redirector", fake_start), \
         patch.object(LocalRedirectorInstance, "_server", None):
        options = Options(mode=[local_mode(12345)], confdir=str(folder/"scope-ca"))
        master = create_master(options, Reporter(receive))
        task = asyncio.create_task(run_master(master))
        try:
            await asyncio.wait_for(ready.wait(), 8)
            assert specs == [f"12345,!{os.getpid()}"], specs
            assert not master.addons.get("proxyserver").listen_addrs()
        finally:
            master.shutdown()
            await task
        assert specs == [f"12345,!{os.getpid()}", ""], specs
        print("SCOPE PASS: selected PID only, no listener, explicit release (mock redirector)")


def make_server(folder):
    key = rsa.generate_private_key(public_exponent=65537, key_size=2048)
    name = x509.Name([x509.NameAttribute(NameOID.COMMON_NAME, "localhost")])
    now = datetime.datetime.now(datetime.timezone.utc)
    cert = (x509.CertificateBuilder().subject_name(name).issuer_name(name)
            .public_key(key.public_key()).serial_number(1)
            .not_valid_before(now-datetime.timedelta(hours=1))
            .not_valid_after(now+datetime.timedelta(hours=1))
            .add_extension(x509.SubjectAlternativeName([x509.DNSName("localhost")]), False)
            .sign(key, hashes.SHA256()))
    crt, pem = folder/"test.crt", folder/"test.key"
    crt.write_bytes(cert.public_bytes(serialization.Encoding.PEM))
    pem.write_bytes(key.private_bytes(serialization.Encoding.PEM,
                                      serialization.PrivateFormat.PKCS8, serialization.NoEncryption()))
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(crt, pem)
    return context, crt


async def serve(reader, writer):
    await reader.readuntil(b"\r\n\r\n")
    assert await reader.readexactly(7) == b'{"a":1}'
    data = b'{"result":"ok","token":"fake-token"}'
    writer.write(b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/json\r\n"
                 b"Content-Length: %d\r\n\r\n" % len(data) + data)
    await writer.drain()
    writer.close()


async def test(folder):
    context, crt = make_server(folder)
    server = await asyncio.start_server(serve, "127.0.0.1", 0, ssl=context)
    origin = server.sockets[0].getsockname()[1]
    options = Options(mode=["regular"], listen_host="127.0.0.1", listen_port=0,
                      confdir=str(folder/"ca"), ssl_verify_upstream_trusted_ca=str(crt))
    events = []
    ready = asyncio.Event()

    def receive(name, data=None):
        if name == "READY":
            ready.set()
        events.append((name,data))

    master = create_master(options, Reporter(receive))
    task = asyncio.create_task(run_master(master))
    try:
        await asyncio.wait_for(ready.wait(), 10)
        port = master.addons.get("proxyserver").listen_addrs()[0][1]
        reader, writer = await asyncio.open_connection("127.0.0.1",port)
        writer.write(f"CONNECT localhost:{origin} HTTP/1.1\r\nHost: localhost:{origin}\r\n\r\n".encode())
        assert b"200" in await reader.readuntil(b"\r\n\r\n")
        trust = ssl.create_default_context(cafile=str(folder/"ca"/"mitmproxy-ca-cert.pem"))
        await writer.start_tls(trust,server_hostname="localhost")
        writer.write(f"POST /demo?x=1 HTTP/1.1\r\nHost: localhost:{origin}\r\n".encode()
                     + b"Authorization: Bearer dummy-secret\r\nX-Request-ID: test-42\r\nContent-Type: application/json\r\n"
                       b"Content-Length: 7\r\nConnection: close\r\n\r\n"+b'{"a":1}')
        result = await asyncio.wait_for(reader.read(), 6)
        assert b'"result":"ok"' in result, result[:200]
        writer.close()
        assert events[-1][0] == "ENTRY", events
        item = events[-1][1]
        assert item["request"]["postData"]["text"] == '{"a":1}'
        assert item["request"]["url"].startswith("https://localhost:")
        assert '"result":"ok"' in item["response"]["content"]["text"]
        assert "dummy-secret" not in json.dumps(item)
        assert any(h["value"] == "test-42" for h in item["request"]["headers"])
        print("HTTPS PASS: verified TLS on both legs, request + response JSON, credential header masked")
    finally:
        master.shutdown()
        await task
        server.close()
        await server.wait_closed()


if __name__ == "__main__":
    for bad in ((0,), (5,5), (12,-1), (123,""), (7,os.getpid())):
        try:
            local_mode(*bad)
        except ValueError:
            continue
        raise AssertionError("invalid process scope accepted")
    print("SCOPE PASS: invalid and duplicate targets refused")
    with tempfile.TemporaryDirectory() as tmp:
        asyncio.run(asyncio.wait_for(test(Path(tmp)),20))
        asyncio.run(asyncio.wait_for(scope_test(Path(tmp)),15))
        check_pipe(Path(tmp))
