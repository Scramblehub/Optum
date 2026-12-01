"""The ledger: a Python service the Node service posts to."""
from http.server import BaseHTTPRequestHandler, HTTPServer


class Ledger(BaseHTTPRequestHandler):
    def do_POST(self):
        self.rfile.read(int(self.headers["Content-Length"]))
        self.send_response(200)
        self.end_headers()

    def log_message(self, *a):
        pass


HTTPServer(("127.0.0.1", 8902), Ledger).serve_forever()
