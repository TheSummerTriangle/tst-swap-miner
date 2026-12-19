#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""AUREL bounded downloader and MOCHA-005 proxy controls with real curl.

Uses a local TLS server mapped to the official hostname through a test curl
wrapper (connect-to + test CA). Demonstrates hard transfer/header limits,
process reaping, incomplete-artifact cleanup, --disable against hostile .curlrc,
and that unauthorized redirect destinations are never contacted. Local HTTP and
HTTPS CONNECT proxies exercise authentication, framing, TLS and secret isolation.
"""
import base64
import os
import select
import pathlib
import socket
import socketserver
import ssl
import subprocess
import sys
import tempfile
import threading
import time

helper = str(pathlib.Path(sys.argv[1]).resolve())
checks = 0
base_path = "/compute/cuda/repos/debian13/x86_64"


def check(ok, why):
    global checks
    if not ok:
        raise AssertionError(why)
    checks += 1


def free_port():
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        return sock.getsockname()[1]


class CountingListener(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self):
        self.connections = 0
        self.lock = threading.Lock()
        super().__init__(("127.0.0.1", 0), CountingHandler)
        self.port = self.server_address[1]

    def process_request(self, request, client_address):
        with self.lock:
            self.connections += 1
        super().process_request(request, client_address)


class CountingHandler(socketserver.BaseRequestHandler):
    def handle(self):
        try:
            self.request.settimeout(0.2)
            self.request.recv(4096)
        except OSError:
            pass


class TLSServer(socketserver.ThreadingMixIn, socketserver.TCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, context):
        self.context = context
        self.counts = {}
        self.bytes_sent = {}
        self.lock = threading.Lock()
        super().__init__(("127.0.0.1", 0), RequestHandler)

    def get_request(self):
        sock, address = super().get_request()
        try:
            wrapped = self.context.wrap_socket(sock, server_side=True)
        except Exception:
            sock.close()
            raise
        return wrapped, address


class RequestHandler(socketserver.BaseRequestHandler):
    def record(self, path):
        with self.server.lock:
            self.server.counts[path] = self.server.counts.get(path, 0) + 1

    def send_bytes(self, path, data):
        total = 0
        try:
            view = memoryview(data)
            while view:
                sent = self.request.send(view)
                if sent <= 0:
                    break
                total += sent
                view = view[sent:]
        except OSError:
            pass
        with self.server.lock:
            self.server.bytes_sent[path] = self.server.bytes_sent.get(path, 0) + total
        return total

    def send_all(self, path, data):
        sent = 0
        try:
            self.request.sendall(data)
            sent = len(data)
        except OSError:
            pass
        with self.server.lock:
            self.server.bytes_sent[path] = self.server.bytes_sent.get(path, 0) + sent

    def handle(self):
        try:
            self.request.settimeout(2.0)
            raw = b""
            while b"\r\n\r\n" not in raw and len(raw) < 16384:
                chunk = self.request.recv(4096)
                if not chunk:
                    return
                raw += chunk
            line = raw.split(b"\r\n", 1)[0].decode("latin1")
            parts = line.split()
            if len(parts) < 2:
                return
            method, path = parts[0], parts[1]
            self.record(path)
            base = "https://developer.download.nvidia.com" + base_path
            if path == base_path + "/valid" or path == base_path + "/valid-head":
                body = b"V" * 512
                head = (
                    "HTTP/1.1 200 OK\r\n"
                    f"Content-Length: {len(body)}\r\n"
                    "Connection: close\r\n\r\n"
                ).encode()
                self.send_all(path, head)
                if method != "HEAD":
                    self.send_all(path, body)
            elif path == base_path + "/exact":
                body = b"E" * 1024
                head = (
                    "HTTP/1.1 200 OK\r\n"
                    f"Content-Length: {len(body)}\r\n"
                    "Connection: close\r\n\r\n"
                ).encode()
                self.send_all(path, head + body)
            elif path == base_path + "/no-cl":
                body = b"N" * 512
                head = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                self.send_all(path, head +
                              f"{256:x}\r\n".encode() + body[:256] + b"\r\n" +
                              f"{256:x}\r\n".encode() + body[256:] + b"\r\n" +
                              b"0\r\n\r\n")
            elif path == base_path + "/cl-big":
                head = b"HTTP/1.1 200 OK\r\nContent-Length: 5000\r\nConnection: close\r\n\r\n"
                self.send_all(path, head + b"B" * 100)
            elif path == base_path + "/cl-small":
                head = b"HTTP/1.1 200 OK\r\nContent-Length: 100\r\nConnection: close\r\n\r\n"
                self.send_all(path, head)
                self.send_bytes(path, b"S" * 300)
            elif path == base_path + "/interrupt":
                head = b"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n"
                self.send_all(path, head)
                self.send_bytes(path, b"I" * 200)
            elif path == base_path + "/stall":
                head = b"HTTP/1.1 200 OK\r\nContent-Length: 1000\r\nConnection: close\r\n\r\n"
                self.send_all(path, head)
                self.send_bytes(path, b"T" * 10)
                time.sleep(4.0)
            elif path == base_path + "/oversized-chunked":
                head = b"HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n"
                self.send_all(path, head)
                chunk = b"C" * 16384
                for _ in range(2000):
                    if self.send_bytes(path, f"{len(chunk):x}\r\n".encode() + chunk + b"\r\n") <= 0:
                        return
                    time.sleep(0.001)
                self.send_bytes(path, b"0\r\n\r\n")
            elif path == base_path + "/big-headers":
                head = (
                    "HTTP/1.1 200 OK\r\nX-Big: " + "a" * 5000 + "\r\n"
                    "Content-Length: 16\r\nConnection: close\r\n\r\n"
                ).encode()
                self.send_all(path, head + b"G" * 16)
            elif path == base_path + "/head-big-headers":
                head = (
                    "HTTP/1.1 200 OK\r\nX-Big: " + "a" * 5000 + "\r\n"
                    "Content-Length: 16\r\nConnection: close\r\n\r\n"
                ).encode()
                self.send_all(path, head)
            elif path == base_path + "/redirect-host":
                target = f"https://127.0.0.1:{evil.port}/steal"
                self.send_all(path, f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".encode())
            elif path == base_path + "/redirect-path":
                target = base + "/unauthorized"
                self.send_all(path, f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".encode())
            elif path == base_path + "/redirect-http":
                target = f"http://127.0.0.1:{plain.port}/downgrade"
                self.send_all(path, f"HTTP/1.1 301 Moved Permanently\r\nLocation: {target}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".encode())
            elif path == base_path + "/redirect-loop":
                target = f"https://developer.download.nvidia.com:{https_port}{base_path}/redirect-loop"
                self.send_all(path, f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".encode())
            elif path == base_path + "/redirect-chain":
                target = f"https://127.0.0.1:{evil.port}/intermediate"
                self.send_all(path, f"HTTP/1.1 302 Found\r\nLocation: {target}\r\nContent-Length: 0\r\nConnection: close\r\n\r\n".encode())
            elif path == base_path + "/unauthorized":
                self.send_all(path, b"HTTP/1.1 200 OK\r\nContent-Length: 11\r\nConnection: close\r\n\r\nunauthorized")
            else:
                self.send_all(path, b"HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
        except (OSError, ssl.SSLError):
            pass


class ConnectProxy(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True

    def __init__(self, upstream_port, expected_auth, context=None):
        self.upstream_port = upstream_port
        self.expected_auth = expected_auth
        self.context = context
        self.tunnels = 0
        self.rejected = 0
        super().__init__(("127.0.0.1", 0), ConnectHandler)
        self.port = self.server_address[1]

    def get_request(self):
        sock, address = super().get_request()
        if self.context:
            try:
                sock = self.context.wrap_socket(sock, server_side=True)
            except OSError:
                sock.close()
                raise
        return sock, address


class ConnectHandler(socketserver.BaseRequestHandler):
    def handle(self):
        try:
            self.request.settimeout(5)
            raw = b""
            while b"\r\n\r\n" not in raw and len(raw) < 16384:
                chunk = self.request.recv(4096)
                if not chunk:
                    return
                raw += chunk
            lines = raw.split(b"\r\n")
            expected = b"CONNECT developer.download.nvidia.com:443 HTTP/1.1"
            if lines[0] != expected:
                self.request.sendall(b"HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\n\r\n")
                return
            if self.server.expected_auth not in lines:
                self.server.rejected += 1
                self.request.sendall(b"HTTP/1.1 407 Proxy Authentication Required\r\n"
                                     b"Proxy-Authenticate: Basic realm=fixture\r\nContent-Length: 0\r\n\r\n")
                return
            # The proxy maps the single permitted target to the local TLS
            # fixture. No DNS lookup or external upstream connection occurs.
            with socket.create_connection(("127.0.0.1", self.server.upstream_port), timeout=3) as upstream:
                self.server.tunnels += 1
                self.request.sendall(b"HTTP/1.1 200 Connection established\r\nContent-Length: 0\r\n\r\n")
                peers = [self.request, upstream]
                while True:
                    pending = isinstance(self.request, ssl.SSLSocket) and self.request.pending()
                    readable = [self.request] if pending else select.select(peers, [], [], 5)[0]
                    if not readable:
                        return
                    for peer in readable:
                        data = peer.recv(65536)
                        if not data:
                            return
                        destination = upstream if peer is self.request else self.request
                        destination.sendall(data)
        except OSError:
            pass


with tempfile.TemporaryDirectory(prefix="tst-aurel-r1-dl-") as temporary:
    root = pathlib.Path(temporary)
    os.chmod(root, 0o700)
    cert = root / "cert.pem"
    key = root / "key.pem"
    generated = subprocess.run(
        ["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes",
         "-keyout", str(key), "-out", str(cert), "-days", "2",
         "-subj", "/CN=developer.download.nvidia.com",
         "-addext", "subjectAltName=DNS:developer.download.nvidia.com,IP:127.0.0.1"],
        capture_output=True, text=True, timeout=30)
    check(generated.returncode == 0, "test certificate generation failed: " + generated.stderr)

    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.load_cert_chain(certfile=str(cert), keyfile=str(key))
    server = TLSServer(context)
    https_port = server.server_address[1]
    evil = CountingListener()
    plain = CountingListener()
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    evil_thread = threading.Thread(target=evil.serve_forever, daemon=True)
    plain_thread = threading.Thread(target=plain.serve_forever, daemon=True)
    server_thread.start()
    evil_thread.start()
    plain_thread.start()
    username = "fixture-user"
    password = "fixture-secret@mocha"
    encoded_password = "fixture-secret%40mocha"
    expected_auth = b"Proxy-Authorization: Basic " + base64.b64encode(
        f"{username}:{password}".encode())
    proxy_server = ConnectProxy(https_port, expected_auth)
    tls_proxy = ConnectProxy(https_port, expected_auth, context)
    for proxy in (proxy_server, tls_proxy):
        threading.Thread(target=proxy.serve_forever, daemon=True).start()

    def process_gone(pid):
        try:
            for _ in range(20):
                os.kill(pid, 0)
                time.sleep(0.05)
            return False
        except ProcessLookupError:
            return True
        except PermissionError:
            return False

    def run_fetch(name, path, max_bytes, max_header=65536, timeout=5,
                  head=False, home=None, env_extra=None, via_proxy=False,
                  trust_origin=True, trust_proxy=True, fake_exit=None):
        wrapper = root / f"curl-{name}.sh"
        pidfile = root / f"pid-{name}.txt"
        argsfile = root / f"args-{name}.txt"
        home_line = f"export HOME='{home}'\n" if home else ""
        transport = (
            f"exec /usr/bin/curl --disable "
            + ("" if via_proxy else
               f"--connect-to developer.download.nvidia.com:443:127.0.0.1:{https_port} ")
            + (f"--cacert '{cert}' " if trust_origin else "")
            + (f"--proxy-cacert '{cert}' " if trust_proxy else "")
            + '"$@"\n')
        if fake_exit is not None:
            transport = f'printf "%s\\n" "$https_proxy" >&2\nexit {fake_exit}\n'
        wrapper.write_text(
            "#!/bin/sh\n"
            "if [ \"$1\" != \"--disable\" ]; then\n"
            f"  echo bad-first-arg > '{argsfile}'\n"
            "  exit 97\n"
            "fi\n"
            f"printf '%s\\n' \"$@\" > '{argsfile}'\n"
            f"echo $$ > '{pidfile}'\n"
            # These must never survive the downloader's environment boundary.
            'test -z "$HTTPS_PROXY$HTTP_PROXY$http_proxy$ALL_PROXY$all_proxy$NO_PROXY$no_proxy'
            '$CURL_CA_BUNDLE$SSL_CERT_FILE$SSL_CERT_DIR$SSLKEYLOGFILE$LD_LIBRARY_PATH$TST_PROXY_CANARY$HOME$CURL_HOME" || exit 98\n'
            # If proxy forwarding regresses, do not let curl connect externally.
            + ('case "$https_proxy" in http*://*127.0.0.1:*) ;; *) exit 99 ;; esac\n'
               if via_proxy else "")
            + home_line + transport)
        os.chmod(wrapper, 0o700)
        output = root / f"out-{name}.bin"
        if output.exists():
            output.unlink()
        cmd = [helper, "https://developer.download.nvidia.com" + base_path + path,
               str(output), str(max_bytes), str(max_header), str(timeout), str(wrapper)]
        if head:
            cmd.append("head")
        started = time.monotonic()
        env = {"PATH": "/usr/bin:/bin", "LC_ALL": "C"}
        if env_extra:
            env.update(env_extra)
        completed = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout + 15, env=env)
        secrets = (username, password, encoded_password, "fixture-invalid-secret")
        check(all(secret not in completed.stdout + completed.stderr for secret in secrets),
              f"{name}: proxy credential leaked in helper output")
        if argsfile.exists():
            argv_text = argsfile.read_text()
            check(all(secret not in argv_text for secret in secrets),
                  f"{name}: proxy credential leaked in argv")
        elapsed = time.monotonic() - started
        check(completed.returncode == 0, f"{name}: helper failed: {completed.stderr}")
        values = {}
        for line in completed.stdout.splitlines():
            if "=" in line:
                key_name, value = line.split("=", 1)
                values[key_name] = value
        first_arg = ""
        if argsfile.exists():
            first_arg = argsfile.read_text().splitlines()[0] if argsfile.read_text() else ""
        pid = int(pidfile.read_text().strip()) if pidfile.exists() else None
        reaped = True if pid is None else process_gone(pid)
        return values, output, elapsed, first_arg, reaped

    def expect_ok(values, output, expected_size, name):
        check(values.get("ok") == "1", f"{name}: expected success: {values}")
        check(values.get("requests") == "1" and values.get("accounting_complete") == "1",
              f"{name}: accounting not complete: {values}")
        check(values.get("body") == str(expected_size), f"{name}: body count mismatch: {values}")
        check(output.exists() and output.stat().st_size == expected_size,
              f"{name}: output size mismatch")

    def expect_failure(values, output, reasons, name, reaped, incomplete=False):
        check(values.get("ok") == "0", f"{name}: expected failure: {values}")
        check(values.get("reason") in reasons, f"{name}: wrong reason: {values}")
        check(not output.exists(), f"{name}: incomplete artifact not removed")
        check(reaped, f"{name}: download subprocess not reaped")
        if incomplete:
            check(values.get("accounting_complete") == "0",
                  f"{name}: incomplete transfer not marked incomplete: {values}")

    # Valid GET and HEAD through the real curl wrapper; --disable is first.
    values, output, elapsed, first_arg, reaped = run_fetch("valid", "/valid", 1024)
    expect_ok(values, output, 512, "valid")
    check(first_arg == "--disable", "curl --disable is not first argument")
    check(int(values["headers"]) > 0, "response header bytes not measured")
    check(output.read_text() == "V" * 512, "valid body content mismatch")
    check(reaped, "valid transfer process reaped")

    values, output, elapsed, first_arg, reaped = run_fetch("valid-head", "/valid", 1024, head=True)
    check(values.get("ok") == "1" and values.get("body") == "0" and
          values.get("content_length") == "512" and int(values.get("headers", "0")) > 0,
          "HEAD request bounds/accounting failed: " + str(values))
    check(not output.exists() and reaped, "HEAD request left artifact or process")
    check(first_arg == "--disable", "HEAD curl --disable is not first argument")

    # A real authenticated CONNECT proxy with deliberately conflicting
    # CONNECT/origin lengths. Only the final origin length governs the body.
    isolated_env = {
        "ALL_PROXY": f"http://127.0.0.1:{evil.port}",
        "http_proxy": f"http://127.0.0.1:{evil.port}",
        "HTTP_PROXY": f"http://127.0.0.1:{evil.port}",
        "NO_PROXY": "*", "no_proxy": "*",
        "SSL_CERT_FILE": "/nonexistent", "SSL_CERT_DIR": "/nonexistent",
        "CURL_CA_BUNDLE": "/nonexistent", "HOME": "/nonexistent",
        "CURL_HOME": "/nonexistent", "TST_PROXY_CANARY": "never-inherit",
        "LD_LIBRARY_PATH": "/nonexistent", "SSLKEYLOGFILE": str(root / "tls-keylog"),
    }
    before_evil = evil.connections
    values, output, _, _, reaped = run_fetch(
        "direct-isolation", "/valid", 1024, env_extra=isolated_env)
    expect_ok(values, output, 512, "direct-isolation")
    check(evil.connections == before_evil, "unapproved proxy was contacted")
    proxy_url = f"http://{username}:{encoded_password}@127.0.0.1:{proxy_server.port}"
    proxy_env = dict(isolated_env, HTTPS_PROXY=proxy_url)
    values, output, _, _, reaped = run_fetch(
        "https-proxy-uppercase", "/valid", 1024, env_extra=proxy_env, via_proxy=True)
    expect_ok(values, output, 512, "https-proxy-uppercase")
    check(proxy_server.tunnels == 1 and reaped, "HTTP CONNECT proxy and cleanup")
    check(int(values["headers"]) > 100, "CONNECT and origin headers not accounted")
    proxy_env["https_proxy"] = proxy_url + "/"
    proxy_env["HTTPS_PROXY"] = "invalid-uppercase-ignored"
    values, output, _, _, reaped = run_fetch(
        "proxy-head", "/valid", 1024, head=True, env_extra=proxy_env, via_proxy=True)
    check(values["ok"] == "1" and values["content_length"] == "512"
          and values["body"] == "0" and not output.exists() and reaped,
          "proxy HEAD length or cleanup incorrect")
    check(proxy_server.tunnels == 2, "lowercase HTTPS proxy did not take precedence")
    check(not (root / "tls-keylog").exists(), "TLS key logging environment escaped isolation")
    values, output, _, _, reaped = run_fetch(
        "proxy-bounds", "/oversized-chunked", 4096, env_extra=proxy_env, via_proxy=True)
    expect_failure(values, output, {"download_limit_exceeded"}, "proxy-bounds", reaped, incomplete=True)
    values, output, _, _, reaped = run_fetch(
        "proxy-headers", "/valid", 1024, max_header=80, env_extra=proxy_env, via_proxy=True)
    expect_failure(values, output, {"download_headers_exceeded"}, "proxy-headers", reaped, incomplete=True)
    before_evil = evil.connections
    values, output, _, _, reaped = run_fetch(
        "proxy-redirect", "/redirect-host", 1024, env_extra=proxy_env, via_proxy=True)
    expect_failure(values, output, {"download_redirect_rejected"}, "proxy-redirect", reaped)
    check(evil.connections == before_evil, "proxy redirect contacted forbidden destination")
    values, output, _, _, reaped = run_fetch(
        "proxy-auth-rejected", "/valid", 1024, via_proxy=True,
        env_extra={"HTTPS_PROXY": f"http://127.0.0.1:{proxy_server.port}"})
    expect_failure(values, output, {"download_proxy_authentication_failed"}, "proxy-auth", reaped)
    check(proxy_server.rejected == 1 and "credentials" in values["detail"],
          "HTTP 407 missing actionable feedback")
    tls_env = {"https_proxy": f"https://{username}:{encoded_password}@127.0.0.1:{tls_proxy.port}"}
    values, output, _, _, reaped = run_fetch(
        "tls-proxy", "/valid", 1024, via_proxy=True, env_extra=tls_env)
    expect_ok(values, output, 512, "tls-proxy")
    check(tls_proxy.tunnels == 1 and reaped, "TLS CONNECT proxy and cleanup")
    values, output, _, _, reaped = run_fetch(
        "untrusted-proxy-tls", "/valid", 1024, via_proxy=True, env_extra=tls_env, trust_proxy=False)
    expect_failure(values, output, {"download_tls_failed"}, "untrusted-proxy-tls", reaped)
    values, output, _, _, reaped = run_fetch(
        "untrusted-origin-tls", "/valid", 1024, via_proxy=True, env_extra=tls_env, trust_origin=False)
    expect_failure(values, output, {"download_tls_failed"}, "untrusted-origin-tls", reaped)

    # Malformed/unsupported values fail before resolving a proxy or starting
    # a helper; a synthetic exit wrapper avoids any real DNS/connect attempt.
    for i, invalid in enumerate((
        "proxy.example:3128", "socks5://proxy.example", "http://", "http://proxy.example:0",
        "http://proxy.example:65536", "http://proxy.example:", "http://proxy.example/path",
        "https://proxy.example?query", "https://proxy.example#fragment",
        "http://user:fixture-invalid-secret@host@proxy.example",
        "http://user:fixture-invalid-secret%0d%0a@proxy.example",
        "http://user:fixture-invalid-secret%00@proxy.example",
        "http://user:fixture-invalid-secret%zz@proxy.example",
        "http://user:fixture-invalid-secret @proxy.example",
        "http://proxy.example\n", "http://proxy..example",
        "http://[not-ipv6]:443", "http://proxy.example:" + "9" * 2048,
    )):
        values, output, _, first_arg, reaped = run_fetch(
            f"invalid-proxy-{i}", "/valid", 1024, env_extra={"https_proxy": invalid},
            fake_exit=6)
        expect_failure(values, output, {"download_proxy_invalid"}, "invalid-proxy", reaped)
        check(values["requests"] == "0" and values["attempted"] == "0" and not first_arg,
              "invalid proxy launched downloader")
    values, output, _, first_arg, reaped = run_fetch(
        "invalid-lowercase-precedence", "/valid", 1024, fake_exit=6,
        env_extra={"https_proxy": "socks5://proxy.example", "HTTPS_PROXY": proxy_url})
    expect_failure(values, output, {"download_proxy_invalid"}, "invalid lowercase precedence", reaped)
    check(values["requests"] == "0" and not first_arg,
          "invalid selected lowercase proxy silently fell back to uppercase")
    # Deterministic curl exit categories, with stderr deliberately containing
    # raw proxy credentials. Only static messages and numeric codes escape.
    for exit_code, reason in ((5, "download_proxy_dns_failed"), (7, "download_proxy_connection_failed"),
                              (28, "download_timeout"), (60, "download_tls_failed")):
        values, output, _, _, reaped = run_fetch(
            f"proxy-exit-{exit_code}", "/valid", 1024, env_extra=proxy_env, fake_exit=exit_code)
        expect_failure(values, output, {reason}, "proxy exit", reaped)
        check(values["requests"] == "1", "failed proxy attempt not accounted")
    for i, proxy_value in enumerate(("http://proxy.example", "https://[::1]:443", "http://proxy.example:3128/")):
        values, output, _, _, reaped = run_fetch(
            f"valid-syntax-{i}", "/valid", 1024,
            env_extra={"https_proxy": proxy_value}, fake_exit=5)
        expect_failure(values, output, {"download_proxy_dns_failed"}, "valid proxy syntax", reaped)
    values, output, _, _, reaped = run_fetch("dns-exit", "/valid", 1024, fake_exit=6)
    expect_failure(values, output, {"download_dns_failed"}, "DNS", reaped)
    check("DNS" in values["detail"] and "HTTPS_PROXY" in values["detail"],
          "DNS failure missing recovery guidance")

    # Exact-limit success and missing Content-Length.
    values, output, elapsed, first_arg, reaped = run_fetch("exact", "/exact", 1024)
    expect_ok(values, output, 1024, "exact-limit")
    values, output, elapsed, first_arg, reaped = run_fetch("no-cl", "/no-cl", 1024)
    expect_ok(values, output, 512, "missing-content-length")

    # Oversized chunked response is terminated during transfer.
    oversize_path = base_path + "/oversized-chunked"
    before_sent = server.bytes_sent.get(oversize_path, 0)
    values, output, elapsed, first_arg, reaped = run_fetch(
        "oversized-chunked", "/oversized-chunked", 4096, timeout=10)
    expect_failure(values, output, {"download_limit_exceeded"}, "oversized-chunked",
                   reaped, incomplete=True)
    sent = server.bytes_sent.get(oversize_path, 0) - before_sent
    check(0 < sent < 4 * 1024 * 1024,
          f"oversized chunked transfer was not curtailed early: sent={sent}")
    check(elapsed < 6.0, f"oversized chunked transfer was too slow: {elapsed:.2f}s")
    check(int(values.get("body", "0")) >= 4096, "observed limit bytes not reported")

    values, output, elapsed, first_arg, reaped = run_fetch("no-cl-oversized", "/no-cl", 256)
    expect_failure(values, output, {"download_limit_exceeded"}, "no-cl-oversized",
                   reaped, incomplete=True)

    # Oversized response headers (GET and HEAD) are rejected during transfer.
    values, output, elapsed, first_arg, reaped = run_fetch(
        "big-headers", "/big-headers", 1024, max_header=512)
    expect_failure(values, output, {"download_headers_exceeded"}, "big-headers",
                   reaped, incomplete=True)
    values, output, elapsed, first_arg, reaped = run_fetch(
        "head-big-headers", "/head-big-headers", 1024, max_header=512, head=True)
    expect_failure(values, output, {"download_headers_exceeded"}, "head-big-headers",
                   reaped, incomplete=True)

    # Incorrect Content-Length variants.
    values, output, elapsed, first_arg, reaped = run_fetch("cl-big", "/cl-big", 10000)
    expect_failure(values, output, {"download_failed", "download_content_length_mismatch"},
                   "cl-big", reaped)
    check(int(values.get("failed_attempt_bytes", "0")) > 0,
          "failed Content-Length transfer bytes not accounted")

    values, output, elapsed, first_arg, reaped = run_fetch("cl-small-limit", "/cl-small", 50)
    expect_failure(values, output, {"download_limit_exceeded"}, "cl-small-limit",
                   reaped, incomplete=True)
    values, output, elapsed, first_arg, reaped = run_fetch("cl-small", "/cl-small", 1000)
    if values.get("ok") == "1":
        check(output.exists() and output.stat().st_size <= 100 and
              int(values.get("body", "0")) <= 100,
              "small Content-Length response exceeded declared framing")
    else:
        check(not output.exists() and reaped, "small Content-Length failure cleanup")

    # Interrupted transfer: partial bytes measured, artifact removed.
    values, output, elapsed, first_arg, reaped = run_fetch("interrupt", "/interrupt", 2000)
    expect_failure(values, output, {"download_failed", "download_content_length_mismatch"},
                   "interrupt", reaped)
    check(0 < int(values.get("body", "0")) <= 200,
          "interrupted transfer partial body bytes not measured: " + str(values))
    check(int(values.get("failed_attempt_bytes", "0")) > 0,
          "interrupted transfer not marked as failed attempt bytes")

    # Slow/stalled transfer: parent timeout kills and reaps child.
    values, output, elapsed, first_arg, reaped = run_fetch(
        "stall", "/stall", 2000, timeout=1)
    expect_failure(values, output, {"download_timeout"}, "stall", reaped, incomplete=True)
    check(elapsed < 4.0, f"stalled transfer timeout not enforced promptly: {elapsed:.2f}s")

    # Parent-side timeout kills/reaps a helper that ignores curl --max-time.
    stalled_curl = root / "fake-stalled-curl.sh"
    stalled_pidfile = root / "fake-stalled-curl.pid"
    stalled_curl.write_text(
        "#!/bin/sh\n"
        f"echo $$ > '{stalled_pidfile}'\n"
        "sleep 30\n")
    os.chmod(stalled_curl, 0o700)
    stalled_out = root / "fake-stalled-output"
    started = time.monotonic()
    completed = subprocess.run(
        [helper, "https://developer.download.nvidia.com" + base_path + "/valid",
         str(stalled_out), "1024", "65536", "1", str(stalled_curl)],
        capture_output=True, text=True, timeout=15)
    stalled_elapsed = time.monotonic() - started
    stalled_values = {}
    for line in completed.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            stalled_values[k] = v
    check(completed.returncode == 0, "parent timeout helper failed")
    check(stalled_values.get("ok") == "0" and
          stalled_values.get("reason") == "download_timeout" and
          stalled_values.get("accounting_complete") == "0",
          "parent timeout did not kill/reap stalled helper: " + str(stalled_values))
    stalled_pid = int(stalled_pidfile.read_text().strip())
    check(process_gone(stalled_pid), "parent timeout left stalled helper unreaped")
    check(not stalled_out.exists(), "parent timeout left output artifact")
    check(stalled_elapsed < 5.0, f"parent timeout too slow: {stalled_elapsed:.2f}s")

    # Hostile .curlrc is ignored because --disable is the first curl argument.
    hostile = root / "hostile-home"
    hostile.mkdir(mode=0o700)
    hostile_rc = hostile / ".curlrc"
    hostile_out = root / "curlrc-output"
    hostile_rc.write_text(
        f'proxy = "http://127.0.0.1:{evil.port}"\n'
        f'url = "https://127.0.0.1:{https_port}/should-not-be-used"\n'
        f'output = "{hostile_out}"\n')
    before_evil = evil.connections
    values, output, elapsed, first_arg, reaped = run_fetch(
        "curlrc", "/valid", 1024, home=hostile)
    expect_ok(values, output, 512, "hostile-curlrc")
    check(first_arg == "--disable", "hostile curlrc run lost --disable first")
    check(evil.connections == before_evil, "hostile .curlrc proxy destination was contacted")
    check(not hostile_out.exists(), "hostile .curlrc output directive was honored")

    # Redirects are never followed; unauthorized destinations are never contacted.
    before_evil = evil.connections
    values, output, elapsed, first_arg, reaped = run_fetch(
        "redirect-host", "/redirect-host", 1024)
    expect_failure(values, output, {"download_redirect_rejected"}, "redirect-host", reaped)
    check(evil.connections == before_evil, "redirect to unauthorized host was contacted")

    before_evil = evil.connections
    values, output, elapsed, first_arg, reaped = run_fetch(
        "redirect-head", "/redirect-host", 1024, head=True)
    expect_failure(values, output, {"download_redirect_rejected"}, "redirect-head", reaped)
    check(evil.connections == before_evil, "HEAD redirect to unauthorized host was contacted")

    before_path = server.counts.get(base_path + "/unauthorized", 0)
    values, output, elapsed, first_arg, reaped = run_fetch(
        "redirect-path", "/redirect-path", 1024)
    expect_failure(values, output, {"download_redirect_rejected"}, "redirect-path", reaped)
    check(server.counts.get(base_path + "/unauthorized", 0) == before_path,
          "redirect to unauthorized official-path destination was contacted")

    before_plain = plain.connections
    values, output, elapsed, first_arg, reaped = run_fetch(
        "redirect-http", "/redirect-http", 1024)
    expect_failure(values, output, {"download_redirect_rejected"}, "redirect-http", reaped)
    check(plain.connections == before_plain, "HTTP downgrade redirect was contacted")

    before_loop = server.counts.get(base_path + "/redirect-loop", 0)
    values, output, elapsed, first_arg, reaped = run_fetch(
        "redirect-loop", "/redirect-loop", 1024)
    expect_failure(values, output, {"download_redirect_rejected"}, "redirect-loop", reaped)
    check(server.counts.get(base_path + "/redirect-loop", 0) == before_loop + 1,
          "redirect loop destination was contacted more than once")

    before_evil = evil.connections
    values, output, elapsed, first_arg, reaped = run_fetch(
        "redirect-chain", "/redirect-chain", 1024)
    expect_failure(values, output, {"download_redirect_rejected"}, "redirect-chain", reaped)
    check(evil.connections == before_evil, "redirect chain intermediate destination was contacted")

    for proxy in (proxy_server, tls_proxy):
        proxy.shutdown()
        proxy.server_close()
    server.shutdown()
    evil.shutdown()
    plain.shutdown()
    server.server_close()
    evil.server_close()
    plain.server_close()

print(f"PASS: {checks} Aurel bounded downloader/proxy/redirect/curlrc adversarial assertions (real curl, local TLS)")
