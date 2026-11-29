"""Python asyncio: who made each request when the write happens in the event loop.
- fetch_users writes its own request with asyncio streams, under its own frame (the easy case).
- fetch_orders and fetch_stock go through a pooled client library (vendor/site-packages/minihttp.py):
  one connection, opened by whichever asks first, then reused; every request is written by a task the
  library creates, with none of the program's frames on that task's stack."""
import asyncio
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "vendor", "site-packages"))
import minihttp  # noqa: E402


async def fetch_users():
    reader, writer = await asyncio.open_connection("127.0.0.1", 9131)
    writer.write(b"GET /users HTTP/1.1\r\nHost: 127.0.0.1:9131\r\nConnection: close\r\n\r\n")
    await writer.drain()
    await reader.readuntil(b"\r\n\r\n")
    writer.close()


async def fetch_orders(session):
    return await session.get("/orders")


async def fetch_stock(session):
    return await session.get("/stock")


async def main():
    await fetch_users()
    session = minihttp.Session("127.0.0.1", 9131)
    # orders, stock, orders, stock: the first opens the connection, the rest reuse it.
    for _ in range(2):
        await fetch_orders(session)
        await fetch_stock(session)
    session.close()


asyncio.run(main())
