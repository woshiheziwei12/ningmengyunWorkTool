"""Real TLS on both sides of a loopback-only proxy. No OS trust changes."""
import asyncio
import datetime
import json
import ssl
import tempfile
import os
import sys
import subprocess
import shutil
import time
from concurrent.futures import ThreadPoolExecutor
from unittest.mock import patch
from pathlib import Path

from cryptography import x509
from cryptography.hazmat.primitives import hashes, serialization
from cryptography.hazmat.primitives.asymmetric import rsa
from cryptography.x509.oid import NameOID
from engine import Options, Reporter, create_master, run_master, local_mode, LIMIT, body, headers
from mitmproxy import http
from mitmproxy.proxy.mode_servers import LocalRedirectorInstance


def check_gui_pipe(folder):
    # Use the real .NET reader, stdin writer and Python entry point together.
    root = Path(__file__).parent.resolve()
    tests = root / "obj" / "CaptureTests.exe"
    if not tests.exists():
        print("GUI PIPE SKIP: build with -Test first")
        return
    scratch = folder / "gui"
    scratch.mkdir()
    program = shutil.copy(tests, scratch)
    wrapper = f"""
import sys
from pathlib import Path
from unittest.mock import patch
sys.path.insert(0, {str(root)!r})
import engine
calls = []
class Device:
    def set_intercept(self, spec):
        calls.append(spec)
async def start(*args):
    return Device()
with patch('mitmproxy_rs.local.start_local_redirector', start):
    engine.main(sys.argv[1:])
assert len(calls) == 2 and calls[0].split(',')[0].isdecimal() and calls[1] == ''
Path(__file__).with_suffix('.ok').touch()
"""
    (scratch / "engine.py").write_text(wrapper, encoding="utf-8")
    subprocess.run([program, "--check-ready-pipe"], env=dict(os.environ, LOCALAPPDATA=str(scratch)),
                   check=True, timeout=30)
    assert (scratch / "engine.ok").exists()


def check_pipe(folder, standby=False, cancel=False):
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
    engine.main(sys.argv[2:-1])
if sys.argv[-1]=="cancel":
    assert not calls, calls
else:
    assert len(calls)==2 and calls[0].startswith("6100,11124,!") and calls[-1]=="", calls
"""
    args = [sys.executable, "-I", "-B", "-u", "-c", code, str(Path(__file__).parent.resolve())]
    args.extend(["--standby"] if standby else ["6100", "11124"])
    args.append("cancel" if cancel else "start")
    directory=folder/"pipe"
    started=time.perf_counter()
    with ThreadPoolExecutor(1) as reader, subprocess.Popen(
            args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
            env=dict(os.environ, LOCALAPPDATA=str(directory)), text=True) as proc:
        def message():
            return reader.submit(proc.stdout.readline).result(timeout=12).strip()
        try:
            if standby:
                assert message()=="LOADED"
                assert not directory.exists() and proc.poll() is None
                if not cancel:
                    started=time.perf_counter()
                    proc.stdin.write("6100 11124\n")
                    proc.stdin.flush()
            if not cancel:
                assert message()=="READY"
                print("PIPE PASS: %s -> READY %.1f ms (mock redirector)" %
                      ("standby" if standby else "cold", (time.perf_counter()-started)*1000))
            proc.stdin.close()
            assert proc.wait(timeout=10)==0, proc.stderr.read()
            if cancel:
                assert not directory.exists() and not proc.stdout.read()
                print("PIPE PASS: idle EOF without CA or redirector")
        finally:
            if proc.poll() is None:
                proc.kill()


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


REQUEST_DATA = b'{"payload":"' + b'x' * (256 * 1024) + b'"}'
RESPONSE_DATA = b'{"result":"ok","token":"fake-token","payload":"' + b'y' * (256 * 1024) + b'"}'


def check_limits():
    message = http.Response.make(200, b'x' * LIMIT, {"Content-Type": "text/plain"})
    assert len(body(message)["text"]) == LIMIT
    message.content += b'x'
    assert body(message) == {"omitted": True}
    for i in range(501):
        message.headers.add(f"X-Large-{i}", "v")
    captured = headers(message)
    assert len(captured) == 500
    message.headers.clear()
    message.headers.add("X-Large-0", "v" * 65537)
    captured = headers(message)
    assert len(next(h["value"] for h in captured if h["name"] == "X-Large-0")) == 65536
    for i in range(20):
        message.headers.add(f"X-Overflow-{i}", "v" * 65536)
    assert "省略" in headers(message)[0]["name"]
    print("LIMITS PASS: 4 MiB body boundary, 500 headers, 64 Ki character header values")


async def serve(reader, writer):
    await reader.readuntil(b"\r\n\r\n")
    assert await reader.readexactly(len(REQUEST_DATA)) == REQUEST_DATA
    data = RESPONSE_DATA
    writer.write(b"HTTP/1.1 200 OK\r\nConnection: close\r\nContent-Type: application/json\r\n"
                 b"Set-Cookie: session=fake-token\r\nX-Custom: response-value\r\n"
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
                     + b"Authorization: Bearer dummy-secret\r\nCookie: session=dummy-secret\r\nX-Custom: request-value\r\nX-Request-ID: test-42\r\nContent-Type: application/json\r\n"
                     + f"Content-Length: {len(REQUEST_DATA)}\r\nConnection: close\r\n\r\n".encode() + REQUEST_DATA)
        result = await asyncio.wait_for(reader.read(), 6)
        assert b'"result":"ok"' in result, result[:200]
        writer.close()
        assert events[-1][0] == "ENTRY", events
        item = events[-1][1]
        assert item["request"]["postData"]["text"] == REQUEST_DATA.decode()
        assert item["request"]["url"].startswith("https://localhost:")
        assert item["response"]["content"]["text"] == RESPONSE_DATA.decode()
        request_headers = {h["name"].lower(): h["value"] for h in item["request"]["headers"]}
        response_headers = {h["name"].lower(): h["value"] for h in item["response"]["headers"]}
        assert request_headers["authorization"] == "Bearer dummy-secret"
        assert request_headers["cookie"] == "session=dummy-secret"
        assert request_headers["x-custom"] == "request-value"
        assert response_headers["set-cookie"] == "session=fake-token"
        assert response_headers["x-custom"] == "response-value"
        assert any(h["value"] == "test-42" for h in item["request"]["headers"])
        print("HTTPS PASS: verified TLS on both legs, request + response JSON and original header values")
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
    check_limits()
    print("SCOPE PASS: invalid and duplicate targets refused")
    with tempfile.TemporaryDirectory() as tmp:
        asyncio.run(asyncio.wait_for(test(Path(tmp)),20))
        asyncio.run(asyncio.wait_for(scope_test(Path(tmp)),15))
        check_pipe(Path(tmp), standby=True, cancel=True)
        check_pipe(Path(tmp), standby=True)
        check_pipe(Path(tmp))
        check_gui_pipe(Path(tmp))
