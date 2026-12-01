"""A real, stripped extension (psycopg2's _psycopg, as packaged): its C functions named by the Python
names its method tables register them under."""
import psycopg2


def save(conn, total):
    cur = conn.cursor()
    cur.execute("insert into orders (total) values (%s)", (total,))
    conn.commit()


def run():
    conn = psycopg2.connect(host="127.0.0.1", dbname="shopx", user="lab", password="lab", sslmode="disable")
    save(conn, 1)
    save(conn, 2)


run()
