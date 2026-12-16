"""Opt-in local integration check. Uses a disposable Chrome profile, not a logged-in browser."""
import asyncio
import os
from pathlib import Path
import re
import sys
import tempfile

from engine import Options, Reporter, create_master, local_mode, run_master
from test_https import make_server


async def check(folder, explicit):
    ready = asyncio.Event()
    opened = asyncio.Event()
    matched = asyncio.Event()
    served = asyncio.Event()
    events = []
    context, crt = make_server(folder)
    data = b'{"result":"lemon-capture-local-test"}'

    async def api(reader, writer):
        head = await reader.readuntil(b"\r\n\r\n")
        if head.startswith(b"GET /capture-test "):
            served.set()
        writer.write(b"HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n"
                     b"Content-Length: %d\r\n\r\n" % len(data)+data)
        await writer.drain()
        writer.close()

    server = await asyncio.start_server(api, "127.0.0.1", 0, ssl=context)
    endpoint = "https://localhost:%d/capture-test" % server.sockets[0].getsockname()[1]

    async def wait_for_scope(reader, writer):
        # Chrome may close a speculative preconnect before sending a request.
        if not await reader.readline():
            writer.close()
            return
        while await reader.readline() not in (b"", b"\r\n"):
            pass
        opened.set()
        await ready.wait()
        await asyncio.sleep(0.6)
        writer.write(b"HTTP/1.1 302 Found\r\nLocation: "+endpoint.encode()+
                     b"\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
        await writer.drain()
        writer.close()

    def receive(name, item=None):
        events.append(name)
        if name == "READY":
            ready.set()
        if name == "ENTRY" and item["request"]["url"] == endpoint:
            if item["response"]["content"].get("text") == data.decode():
                matched.set()

    initial = await asyncio.start_server(wait_for_scope, "127.0.0.1", 0)
    url = "http://127.0.0.1:%d/" % initial.sockets[0].getsockname()[1]
    chrome = Path(os.environ["ProgramFiles"])/"Google/Chrome/Application/chrome.exe"
    directory = Path(os.environ["LOCALAPPDATA"])/"LemonCapture"/"engine"
    assert (directory/"mitmproxy-ca-cert.cer").exists()
    task = None
    flags = []
    if explicit:
        options = Options(mode=["regular"], listen_host="127.0.0.1", listen_port=0,
                          confdir=str(directory), ssl_verify_upstream_trusted_ca=str(crt),
                          allow_hosts=[r"^localhost:\d+$"])
        master = create_master(options, Reporter(receive))
        task = asyncio.create_task(run_master(master))
        await asyncio.wait_for(ready.wait(), 10)
        port = master.addons.get("proxyserver").listen_addrs()[0][1]
        flags = [f"--proxy-server=http://127.0.0.1:{port}", "--proxy-bypass-list=<-loopback>;127.0.0.1"]
    browser = await asyncio.create_subprocess_exec(
        chrome, "--headless", "--no-first-run", "--no-default-browser-check", "--disable-sync",
        "--disable-background-networking", "--user-data-dir="+str(folder/"profile"), "--dump-dom",
        *flags, url, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL)
    try:
        await asyncio.wait_for(opened.wait(), 12)
        validator = Path(__file__).parent/"bin"/"CaptureTests.exe"
        probe = await asyncio.create_subprocess_exec(validator, "--check-chrome", str(browser.pid),
                                                     stdout=asyncio.subprocess.PIPE)
        out, _ = await probe.communicate()
        found = re.search(rb"Network PID (\d+)",out)
        assert probe.returncode == 0 and found, "no network service"
        scope = local_mode(browser.pid,int(found[1]))
        print("Disposable Chrome fixture:", scope, flush=True)
        if not explicit:
            options = Options(mode=[scope], confdir=str(directory), ssl_verify_upstream_trusted_ca=str(crt))
            master = create_master(options, Reporter(receive))
            task = asyncio.create_task(run_master(master))
            await asyncio.wait_for(ready.wait(), 120)
        content, _ = await asyncio.wait_for(browser.communicate(), 18)
        print("Local HTTPS served:", served.is_set(), "Chrome received JSON:", data in content,
              "Captured JSON:", matched.is_set(), "Events:", sorted(set(events)))
        assert matched.is_set() and data in content
    finally:
        if task:
            master.shutdown()
            await task
        if browser.returncode is None:
            browser.terminate()
            await browser.wait()
        initial.close()
        server.close()
        await initial.wait_closed()
        await server.wait_closed()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="LemonCapture-check-",ignore_cleanup_errors=True) as tmp:
        asyncio.run(check(Path(tmp), "--explicit" in sys.argv))
