"""Verify the normal first run and caller prompt on an isolated FreeBSD install."""

import argparse
from contextlib import closing
import http.client
import json
from pathlib import Path
import re
import secrets
import socket
import subprocess
import time
from urllib.parse import parse_qs, urlsplit


def verify_caller(port, version):
    received = bytearray()
    answered_challenge = False
    deadline = time.monotonic() + 15
    banner = rb"SPITFIRE-X Bulletin Board System - Version " + re.escape(version.encode()) + rb"(?![-.\w])"
    with socket.create_connection(("127.0.0.1", port), timeout=5) as client:
        client.settimeout(1)
        while time.monotonic() < deadline and len(received) < 65536:
            try:
                chunk = client.recv(4096)
            except TimeoutError:
                continue
            if not chunk:
                break
            received.extend(chunk)
            display = re.sub(rb"\x1b\[[0-?]*[ -/]*[@-~]", b"", received)
            if not answered_challenge and b"Press ESC or * twice if human" in display:
                client.sendall(b"**")
                answered_challenge = True
            if re.search(banner, display) and b"Your choice [1/2/3/4/5 or ? for help]" in display:
                print(f"Caller received the {version} banner and graphics choice over local Telnet.")
                return
    raise RuntimeError(f"Expected the {version} caller banner and graphics choice over local Telnet: {bytes(received[-900:])!r}")


def verify_board(board):
    version = json.loads((board / ".sfx-installed.json").read_text())["version"]
    launcher = board / "spitfire-x"
    url = urlsplit(subprocess.check_output([launcher, "--print-url"], text=True, timeout=20).strip())
    if url.scheme != "http" or url.hostname != "127.0.0.1" or not url.port:
        raise RuntimeError("Expected a loopback-only Control Panel URL.")
    headers = {"Origin": f"http://127.0.0.1:{url.port}", "Content-Type": "application/json"}

    def request(path, payload=None):
        with closing(http.client.HTTPConnection("127.0.0.1", url.port, timeout=15)) as client:
            client.request("GET" if payload is None else "POST", path,
                           None if payload is None else json.dumps(payload), headers)
            response = client.getresponse()
            result = json.loads(response.read())
            if response.status != 200:
                raise RuntimeError(f"{path} returned HTTP {response.status}: {result.get('diagnostic', '')}")
            return result, response.getheader("Set-Cookie", "")

    started = False
    try:
        token, = parse_qs(url.fragment, strict_parsing=True)["launch"]
        session, cookie = request("/api/launch", {"token": token})
        headers.update({"Cookie": cookie.split(";", 1)[0], "X-SFX-CSRF": session["csrf"]})
        setup, _ = request("/api/setup")
        if not setup["required"]:
            raise RuntimeError("Expected an uninitialized board after fresh installation.")
        with socket.socket() as available:
            available.bind(("127.0.0.1", 0))
            port = available.getsockname()[1]
        setup["defaults"].update({
            "bbs_name": "FreeBSD CI",
            "nodes": 1,
            "bind_address": "127.0.0.1",
            "telnet_port": port,
            "ssh_enabled": False,
            "strong_passwords": True,
            "sysop_name": "Fixture Sysop",
            "sysop_password": "Aa1!" + secrets.token_hex(12),
            "system_password": "Aa1!" + secrets.token_hex(12),
        })
        result, _ = request("/api/setup", setup["defaults"])
        if not result["ok"]:
            raise RuntimeError("First-run setup did not complete.")
        result, _ = request("/api/start", {})
        started = result["ok"]
        if not started:
            raise RuntimeError("The BBS did not start.")
        verify_caller(port, version)
    finally:
        try:
            if started:
                result, _ = request("/api/stop", {})
                if result["confirmation"]:
                    result, _ = request("/api/stop", {"confirmation": result["confirmation"]})
                if not result["ok"]:
                    raise RuntimeError("The smoke-test board did not stop.")
        finally:
            subprocess.run([launcher, "--stop-management"], check=True, timeout=20)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("board", type=Path)
    verify_board(parser.parse_args().board.resolve())
