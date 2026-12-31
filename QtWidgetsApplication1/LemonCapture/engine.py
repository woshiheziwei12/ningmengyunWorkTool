"""One local application, optionally including its browser network service."""
import asyncio
import datetime
import json
import os
import queue
import sys
import threading
from pathlib import Path

from mitmproxy.options import Options
from mitmproxy.tools.dump import DumpMaster

# Keep these bounds in sync with CaptureLimits in src/Records.cs.
LIMIT = 4 * 1024 * 1024
HEADER_COUNT = 500
HEADER_NAME = 1024
HEADER_VALUE = 64 * 1024
HEADER_TOTAL = 1024 * 1024
URL_LIMIT = 64 * 1024


def headers(message):
    result = []
    total = 0
    for k, v in message.headers.items(multi=True):
        if len(result) >= HEADER_COUNT:
            break
        k, v = k[:HEADER_NAME], v[:HEADER_VALUE]
        total += len(k) + len(v) + 4
        # Bound the pipe entry too, so oversized headers cannot discard a body.
        if total > HEADER_TOTAL:
            return [{"name": "[头部超过 1 Mi 字符，省略]", "value": ""}]
        result.append({"name": k, "value": v})
    return result


def body(message):
    mime = message.headers.get("content-type", "").split(";")[0].lower()
    if message.raw_content is None or len(message.raw_content) > LIMIT:
        return {"omitted": True}
    if not message.raw_content:
        return {}
    if mime and not any(t in mime for t in ("json", "form-urlencoded", "text/", "javascript", "xml")):
        return {"omitted": True}
    try:
        text = message.get_text(strict=True)
    except (ValueError, UnicodeError, LookupError):
        return {"omitted": True}
    if not text or len(text) > LIMIT:
        return {"omitted": True}
    return {"mimeType": mime, "text": text}


def entry(flow):
    req, res = flow.request, flow.response
    start = req.timestamp_start
    end = (res.timestamp_end if res else None) or start
    return {
        "startedDateTime": datetime.datetime.fromtimestamp(start).isoformat(timespec="milliseconds"),
        "time": round((end - start)*1000, 1),
        "request": {"method": req.method, "url": req.pretty_url[:URL_LIMIT],
                    "headers": headers(req), "postData": body(req)},
        "response": {"status": res.status_code, "headers": headers(res),
                     "content": body(res)} if res else {"status": "失败"},
    }


class Reporter:
    def __init__(self, send):
        self.send = send

    def running(self):
        self.send("READY")

    def response(self, flow):
        self.send("ENTRY", entry(flow))

    def error(self, flow):
        if flow.request and not flow.response:
            self.send("ENTRY", entry(flow))

    def tls_failed_client(self, data):
        self.send("CLIENT_TLS")

    def tls_failed_server(self, data):
        self.send("SERVER_TLS")


def create_master(options, reporter):
    master = DumpMaster(options, with_termlog=False, with_dumper=False)
    options.update(stream_large_bodies=str(LIMIT), onboarding=False)
    master.addons.add(reporter)
    return master


async def run_master(master):
    try:
        await master.run()
    finally:
        # Explicitly detach the selected process before the helper exits.
        await master.addons.get("proxyserver").servers.update([])


def local_mode(pid, network=None):
    pids = [pid] if network is None else [pid, network]
    if any(type(p) is not int or not 4 < p <= 0xffffffff or p == os.getpid() for p in pids):
        raise ValueError("Invalid target PID")
    if len(set(pids)) != len(pids):
        raise ValueError("Duplicate PID")
    return "local:" + ",".join(map(str, pids))


async def run(pid, network=None):
    directory = Path(os.environ["LOCALAPPDATA"]) / "LemonCapture" / "engine"
    options = Options(mode=[local_mode(pid, network)], confdir=str(directory))
    outgoing = queue.Queue(maxsize=40)
    dropped = threading.Event()

    def send(event, value=None):
        try:
            outgoing.put_nowait((event, value))
        except queue.Full:
            dropped.set()

    master = create_master(options, Reporter(send))

    def writer():
        while True:
            event, value = outgoing.get()
            if event == "END":
                return
            try:
                if dropped.is_set():
                    print("DROPPED", flush=True)
                    dropped.clear()
                print(event if value is None else event+" "+json.dumps(value, ensure_ascii=True), flush=True)
            except (BrokenPipeError, OSError):
                master.shutdown()
                return

    def monitor():
        try:
            os.read(sys.stdin.fileno(), 1)  # stop command or closed GUI
        finally:
            master.shutdown()

    worker = threading.Thread(target=writer, daemon=True)
    worker.start()
    threading.Thread(target=monitor, daemon=True).start()
    try:
        await run_master(master)
    finally:
        send("END")
        worker.join(timeout=1)


def main(args):
    if args == ["--standby"]:
        # Imports are complete. No CA, listener or redirector exists yet.
        # This process accepts one target, then EOF still means stop.
        print("LOADED", flush=True)
        line = sys.stdin.buffer.readline(64)
        if not line:
            return
        if not line.endswith(b"\n") or not line.isascii():
            raise SystemExit("Invalid target command")
        args = line.decode("ascii").rstrip("\r\n").split(" ")
    if len(args) not in (1, 2) or not all(arg.isdecimal() for arg in args):
        raise SystemExit("Expected application PID and optional browser network PID")
    asyncio.run(run(*map(int, args)))


if __name__ == "__main__":
    main(sys.argv[1:])
