"""The Python side: posts an order to the Node service, and records it in Postgres."""
import json
import urllib.request

import psycopg2


def push_order(order):
    req = urllib.request.Request("http://127.0.0.1:8901/api/invoices", data=json.dumps(order).encode(),
                                 headers={"Content-Type": "application/json"}, method="POST")
    with urllib.request.urlopen(req) as r:
        return json.load(r)


def record_order(conn, order):
    with conn.cursor() as cur:
        cur.execute("insert into orders (total) values (%s)", (order["total"],))
    conn.commit()


def main():
    # sslmode=disable: the probe reads SQL from the socket; over TLS it would come from SSL_write (to do).
    conn = psycopg2.connect(host="127.0.0.1", dbname="shopx", user="lab", password="lab", sslmode="disable")
    for total in (10, 20, 30):
        order = {"total": total}
        push_order(order)
        record_order(conn, order)


if __name__ == "__main__":
    main()
