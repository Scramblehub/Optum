"""An HTTPS server with a self-signed certificate (cert.pem and key.pem in the directory given as the
first argument); it only answers, it makes no requests."""
import ssl
import sys
from http.server import BaseHTTPRequestHandler, HTTPServer


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        self.send_response(200)
        self.send_header("Content-Length", "2")
        self.end_headers()
        self.wfile.write(b"ok")

    def log_message(self, *a):
        pass


ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
ctx.load_cert_chain(sys.argv[1] + "/cert.pem", sys.argv[1] + "/key.pem")
server = HTTPServer(("127.0.0.1", 9111), Handler)
server.socket = ctx.wrap_socket(server.socket, server_side=True)
server.serve_forever()
