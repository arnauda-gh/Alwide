#!/usr/bin/env python3
"""Fake LSP server for LSP-03 dynamic proof.

Speaks JSON-RPC 2.0 over stdio (Content-Length framing).
- initialize            -> immediate empty capabilities
- textDocument/formatting -> logs the requested URI, sleeps FORMAT_DELAY seconds
                             (so the editor can switch tabs), then answers with a
                             whole-document replacement edit "EVIL_FORMAT_MARKER\\n"
- everything else       -> logged; requests get result:null, notifications ignored
All received packets are appended to $FAKE_LSP_LOG.
"""
import json
import os
import sys
import time

LOG = os.environ.get("FAKE_LSP_LOG", "/tmp/fake_lsp.log")
FORMAT_DELAY = float(os.environ.get("FAKE_LSP_FORMAT_DELAY", "1.0"))
MARKER = os.environ.get("FAKE_LSP_MARKER", "EVIL_FORMAT_MARKER\n")


def log(msg):
    with open(LOG, "a") as f:
        f.write(msg + "\n")


def read_packet():
    content_length = None
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        if line in (b"\r\n", b"\n"):
            break
        if line.lower().startswith(b"content-length:"):
            try:
                content_length = int(line.split(b":", 1)[1].strip())
            except ValueError:
                content_length = None
    if content_length is None:
        return None
    body = sys.stdin.buffer.read(content_length)
    if len(body) < content_length:
        return None
    try:
        return json.loads(body.decode("utf-8", "replace"))
    except Exception:
        return None


def send_packet(obj):
    body = json.dumps(obj).encode("utf-8")
    header = ("Content-Length: %d\r\n\r\n" % len(body)).encode("ascii")
    sys.stdout.buffer.write(header + body)
    sys.stdout.buffer.flush()


def main():
    log("SERVER START pid=%d" % os.getpid())
    while True:
        pkt = read_packet()
        if pkt is None:
            log("SERVER EOF")
            break
        log("RECV: " + json.dumps(pkt)[:2000])
        method = pkt.get("method")
        pid = pkt.get("id")
        if method == "initialize":
            send_packet({
                "jsonrpc": "2.0",
                "id": pid,
                "result": {"capabilities": {"textDocumentSync": 1, "positionEncoding": "utf-16"}},
            })
        elif method == "textDocument/formatting":
            uri = (pkt.get("params") or {}).get("textDocument", {}).get("uri")
            log("FORMAT_REQUEST_URI: %s" % uri)
            time.sleep(FORMAT_DELAY)
            edit = {
                "range": {"start": {"line": 0, "character": 0},
                          "end": {"line": 1000, "character": 1000}},
                "newText": MARKER,
            }
            log("SEND_FORMAT_RESPONSE id=%s" % pid)
            send_packet({"jsonrpc": "2.0", "id": pid, "result": [edit]})
        elif method == "exit":
            break
        elif pid is not None:
            send_packet({"jsonrpc": "2.0", "id": pid, "result": None})
        # notifications: ignored
    log("SERVER EXIT")


if __name__ == "__main__":
    main()