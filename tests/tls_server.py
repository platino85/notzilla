#!/usr/bin/env python3
"""Local HTTPS server for tests/test_net.c (TLS 1.2+, test CA in tests/data/tls)."""
import http.server, ssl, sys, time, os

class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    def log_message(self, *a): pass
    def send(self, code, body, headers=()):
        self.send_response(code)
        for k, v in headers: self.send_header(k, v)
        self.end_headers()
        if body: self.wfile.write(body)
    def do_GET(self):
        p = self.path
        if p == "/plain":
            b = "<html><head><title>Prova</title></head><body><p>Caffè ciao</p></body></html>".encode()
            self.send(200, b, [("Content-Type", "text/html; charset=utf-8"), ("Content-Length", str(len(b))), ("Connection", "close")])
        elif p == "/chunked":
            self.send_response(200)
            self.send_header("Content-Type", "text/html"); self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close"); self.end_headers()
            for part in [b"<p>uno", b"</p><p>due", b"</p>" + b"x" * 5000]:
                self.wfile.write(b"%X;ext=1\r\n" % len(part) + part + b"\r\n"); self.wfile.flush(); time.sleep(0.05)
            self.wfile.write(b"0\r\n\r\n")
        elif p == "/redir":
            self.send(302, b"", [("Location", "/plain"), ("Content-Length", "0"), ("Connection", "close")])
        elif p == "/big":
            self.send_response(200); self.send_header("Content-Type", "text/plain"); self.send_header("Connection", "close"); self.end_headers()
            self.wfile.write(b"a" * 300000); self.close_connection = True
        elif p == "/slow":
            self.send_response(200); self.send_header("Content-Type", "text/plain"); self.send_header("Content-Length", "10"); self.end_headers()
            self.wfile.write(b"12"); self.wfile.flush(); time.sleep(20)
        elif p == "/gzip":
            self.send(200, b"\x1f\x8b", [("Content-Encoding", "gzip"), ("Content-Length", "2"), ("Connection", "close")])
        else:
            self.send(404, b"no", [("Content-Length", "2"), ("Connection", "close")])

    def do_POST(self):
        n = int(self.headers.get("Content-Length", "0"))
        data = self.rfile.read(n)
        if self.path == "/postredir":
            self.send(303, b"", [("Location", "/plain"), ("Content-Length", "0"), ("Connection", "close")])
            return
        b = b"POST " + self.headers.get("Content-Type", "").encode() + b" [" + data + b"]"
        self.send(200, b, [("Content-Type", "text/plain"), ("Content-Length", str(len(b))), ("Connection", "close")])

d = os.path.join(os.path.dirname(os.path.abspath(__file__)), "data", "tls")
srv = http.server.ThreadingHTTPServer(("127.0.0.1", int(sys.argv[1])), H)
ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(os.path.join(d, "server.pem"), os.path.join(d, "server.key"))
srv.socket = ctx.wrap_socket(srv.socket, server_side=True)
srv.serve_forever()
