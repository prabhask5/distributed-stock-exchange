"""balance.py <port> <port of a gateway>...: each connection to the next gateway that answers, as a load balancer does."""
import asyncio, itertools, sys
port, *behind = map(int, sys.argv[1:]); turn = itertools.count()
async def pipe(r, w):
    try:
        while data := await r.read(65536): w.write(data); await w.drain()
    except (OSError, asyncio.CancelledError): pass
    finally:
        try: w.close()
        except OSError: pass
async def serve(r, w):
    for _ in behind:
        try: r2, w2 = await asyncio.wait_for(asyncio.open_connection('127.0.0.1', behind[next(turn) % len(behind)]), 2); break
        except (OSError, asyncio.TimeoutError): continue
    else: w.close(); return
    await asyncio.gather(pipe(r, w2), pipe(r2, w))
async def main():
    async with await asyncio.start_server(serve, '127.0.0.1', port) as s: await s.serve_forever()
asyncio.run(main())
