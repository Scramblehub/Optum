"""The Python side over TLS: posts an order to an HTTPS service (ssl module: SSL_write_ex), and writes it
to Postgres with TLS required (libpq: SSL_write). Run as: client.py CERT_DIR"""
import json
import ssl
import sys
import urllib.request

import psycopg2

CTX = ssl.create_default_context(cafile=sys.argv[1] + "/cert.pem")


def push_order(order):
    req = urllib.request.Request("https://127.0.0.1:9111/api/invoices", data=json.dumps(order).encode(),
                                 headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req, context=CTX) as r:
        return r.read()


def record_order(conn, order):
    with conn.cursor() as cur:
        cur.execute("insert into orders (total) values (%s)", (order["total"],))
    conn.commit()


def main():
    conn = psycopg2.connect(host="127.0.0.1", dbname="shopx", user="lab", password="lab", sslmode="require")
    for total in (10, 20, 30):
        order = {"total": total}
        push_order(order)
        record_order(conn, order)


if __name__ == "__main__":
    main()
