"""Visitors who mean harm, on one side; on the other one honest customer whose orders are timed."""
import http.client, json, os, random, socket, struct, sys, threading, time, re, urllib.request
sys.path.insert(0, 'tests/fix'); from wsclient import WebSocket
PORT = int(os.environ['HTTP']); FIX = 28945; W = sys.argv[3]; ORIGIN = f'http://127.0.0.1:{PORT}'; R = random.Random(5); out = []
def rss(n): return int(re.search(r'VmRSS:\s+(\d+)', open(f'/proc/{open(f"{W}/{n}.pid").read().strip()}/status').read())[1]) // 1024
def fds(): return len(os.listdir(f'/proc/{open(f"{W}/gateway.pid").read().strip()}/fd'))
def raw(data, port=PORT, wait=3, chunks=None):
    s = socket.create_connection(('127.0.0.1', port), timeout=wait)
    try:
        if chunks: 
            for c in chunks: s.sendall(c)
        else: s.sendall(data)
        got = b''
        while len(got) < 65536:
            c = s.recv(65536)
            if not c: break
            got += c
        return got
    except (OSError, socket.timeout): return got if 'got' in dir() else b''
    finally: s.close()
dumped = []
def dump():
    if dumped: return
    dumped.append(1); import subprocess
    for n in ('data', 'gateway'): print('STACKS', n, subprocess.run(['gdb', '-p', open(f'{W}/{n}.pid').read().strip(), '-batch', '-ex', 'set pagination off', '-ex', 'thread apply all bt 12'], capture_output=True, text=True).stdout[-16000:], flush=True)
def guest():
    c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=20); c.request('POST', '/api/v1/auth/guest', '{}', {'Origin': ORIGIN, 'Content-Type': 'application/json'}); r = c.getresponse(); r.read(); return r.getheader('Set-Cookie').split(';')[0]
class Honest(threading.Thread):
    def __init__(s, n): super().__init__(daemon=True); s.n = n; s.times = []; s.go = True; s.bad = 0; s.heard = []
    def open(s):
        while True:
            try:
                ws = WebSocket(PORT, {'Origin': ORIGIN, 'Cookie': guest()}); ws.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': ['account', 'stats:QUILO', 'market:main']}); ws.until(lambda m: m['type'] == 'account'); return ws
            except Exception as e: print('   again', type(e).__name__, e, flush=True); time.sleep(1)
    def run(s):
        ws = s.open(); n = 0
        while s.go:
            n += 1; t = time.time()
            try: ws.send({'type': 'order.new', 'v': 1, 'id': f'h{n}', 'client_id': f'h{n}', 'symbol': 'QUILO', 'side': 'buy', 'order_type': 'limit', 'time_in_force': 'ioc', 'quantity': 1, 'price': '44.00'})
            except OSError as e: print('   could not send', s.n, e)
            def mine(m): s.heard = s.heard[-5:] + [(round(time.time(), 2), m)]; return m['type'] == 'exec' and m.get('client_id') == f'h{n}'
            m = ws.until(mine, timeout=15)
            if m is None:
                s.bad += 1; dump(); print('   UNANSWERED customer', s.n, 'order', n, 'at', time.strftime('%H:%M:%S', time.gmtime(t)), 'closed' if ws.closed else 'silent', json.dumps(s.heard)[-1500:], flush=True)
                for x in ('gateway', 'engine', 'data'): print('   LOG', x, ' || '.join(open(f'{W}/{x}.log').read().splitlines()[-4:])[-1000:], flush=True)
                ws = s.open()
            else: s.times.append((time.time() - t) * 1000)
            time.sleep(.15)
crowd = [Honest(n) for n in range(6)]; honest = crowd[0]; [h.start() for h in crowd]; time.sleep(4)
def attack(name, f):
    k = len(honest.times); b = honest.bad; before = (rss('gateway'), fds()); t = time.time(); r = ''
    try: r = f()
    except Exception as e: r = f'{type(e).__name__}: {e}'
    time.sleep(1.5); own = sorted(honest.times[k:]) or [0]
    st = urllib.request.urlopen(f'http://127.0.0.1:{PORT}/api/v1/status', timeout=10).status
    print(f'ATTACK {name}: {time.time() - t:.1f}s status={st} rss {before[0]}->{rss("gateway")} fds {before[1]}->{fds()} honest p50={own[len(own) // 2]:.0f}ms max={own[-1]:.0f}ms unanswered={honest.bad - b} | {str(r)[:300]}', flush=True)
H = f'Host: 127.0.0.1:{PORT}\r\n'.encode()
def odd_requests():
    r = {}
    for n, d in {'path up': b'GET /../../../../etc/passwd HTTP/1.1\r\n' + H + b'\r\n', 'encoded up': b'GET /%2e%2e/%2e%2e/etc/passwd HTTP/1.1\r\n' + H + b'\r\n', 'nul': b'GET /\x00 HTTP/1.1\r\n' + H + b'\r\n', 'no host': b'GET /api/v1/markets HTTP/1.1\r\n\r\n', 'http 0.9': b'GET /\r\n\r\n', 'huge header': b'GET / HTTP/1.1\r\n' + H + b'X: ' + b'a' * 200000 + b'\r\n\r\n', '10k headers': b'GET / HTTP/1.1\r\n' + H + b'X: a\r\n' * 10000 + b'\r\n', 'both lengths': b'POST /api/v1/auth/guest HTTP/1.1\r\n' + H + b'Content-Type: application/json\r\nContent-Length: 4\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\nGET /api/v1/account HTTP/1.1\r\n\r\n', 'negative length': b'POST /api/v1/auth/guest HTTP/1.1\r\n' + H + b'Content-Length: -5\r\n\r\n', 'huge length': b'POST /api/v1/auth/guest HTTP/1.1\r\n' + H + b'Content-Length: 99999999999999999999\r\n\r\n', 'crlf': b'GET /%0d%0aSet-Cookie:a=b HTTP/1.1\r\n' + H + b'\r\n', 'trace': b'TRACE / HTTP/1.1\r\n' + H + b'\r\n', 'noise': bytes(R.randrange(256) for _ in range(5000)), 'tls': b'\x16\x03\x01\x02\x00\x01\x00\x01\xfc\x03\x03' + b'a' * 400}.items():
        g = raw(d, wait=2); r[n] = g[9:12].decode(errors='replace') if g.startswith(b'HTTP') else ('closed' if not g else g[:20]); 
        if b'root:' in g or b'\r\nSet-Cookie: a=b' in g or b'\r\nSet-Cookie:a=b' in g: r[n] = '!!! ' + str(g[:200])
    return r
def odd_queries():
    r = {}
    for q in ['candles', 'candles?symbol=', 'candles?symbol=QUILO&interval=0', 'candles?symbol=QUILO&interval=-1', 'candles?symbol=QUILO&interval=99999999999999999999', 'candles?symbol=QUILO&before=-1', 'candles?symbol=QUILO&before=abc', 'candles?symbol=QUILO&from=9999-99-99T99:99:99Z', "candles?symbol=QUILO'%20OR%201=1--", 'candles?symbol=' + 'A' * 5000, 'trades?symbol=%00', 'trades?symbol=QUILO&before=18446744073709551616', 'leaderboard?period=week', 'leaderboard?period=', 'markets?x=' + 'y' * 3000, 'orders', 'executions', 'credentials/fix', 'topology', 'config', 'account?x']:
        c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10); c.request('GET', '/api/v1/' + q); a = c.getresponse(); b = a.read(); r[q[:40]] = a.status
        if a.status >= 500: r[q[:40]] = f'!!! {a.status} {b[:80]}'
    return r
def odd_bodies():
    k = guest(); r = {}
    for p, m in [('/account/settings', 'PATCH'), ('/auth/merge', 'POST'), ('/credentials/tokens', 'POST'), ('/credentials/fix', 'POST'), ('/account/reset', 'POST'), ('/auth/guest', 'POST')]:
        for b in [b'', b'{', b'[]', b'null', b'"x"', b'{"self_trade":7}', b'{"self_trade":"' + b'a' * 60000 + b'"}', b'{"label":"\xff\xfe"}', b'{"label":"\\u0000<script>"}', b'{"label":"' + b'x' * 65 + b'"}', b'[' * 60000, b'{"keep":"all"}', b'{"scope":"admin"}', b'a' * 70000]:
            c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10)
            try: c.request(m, '/api/v1' + p, b, {'Origin': ORIGIN, 'Content-Type': 'application/json', 'Cookie': k}); a = c.getresponse(); a.read(); s = a.status
            except Exception as e: s = type(e).__name__
            r[f'{s}'] = r.get(f'{s}', 0) + 1
            if s in (500, 502, 503, 504): r[f'!!! {p} {b[:20]}'] = s
    return r
def forged():
    k = guest(); r = {}
    for n, h in {'other origin': {'Origin': 'https://evil.example.com', 'Content-Type': 'application/json', 'Cookie': k}, 'no origin': {'Content-Type': 'application/json', 'Cookie': k}, 'form': {'Origin': ORIGIN, 'Content-Type': 'text/plain', 'Cookie': k}, 'null': {'Origin': 'null', 'Content-Type': 'application/json', 'Cookie': k}, 'tampered': {'Origin': ORIGIN, 'Content-Type': 'application/json', 'Cookie': k[:-3] + 'AAA'}}.items():
        c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=10); c.request('POST', '/api/v1/account/reset', '{}', h); a = c.getresponse(); a.read(); r[n] = a.status
    w = WebSocket(PORT, {'Origin': 'https://evil.example.com', 'Cookie': k}); w.send({'type': 'subscribe', 'v': 1, 'id': 'a', 'channels': ['account']}); m = w.receive(5); r['ws other origin'] = (m or {}).get('code', str(m)[:80]); return r
def odd_orders():
    w = WebSocket(PORT, {'Origin': ORIGIN, 'Cookie': guest()}); w.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': ['account']}); w.until(lambda m: m['type'] == 'account'); base = {'type': 'order.new', 'v': 1, 'symbol': 'QUILO', 'side': 'buy', 'order_type': 'limit', 'time_in_force': 'day', 'quantity': 1, 'price': '44.00'}; r = {}
    for n, c in enumerate([{'quantity': 0}, {'quantity': -1}, {'quantity': 2 ** 63}, {'quantity': 1.5}, {'quantity': 1e300}, {'quantity': '1'}, {'quantity': 1000001}, {'price': '0'}, {'price': '-1'}, {'price': '1e5'}, {'price': 'NaN'}, {'price': '44.00001'}, {'price': '44.001'}, {'price': '99999999999999999999'}, {'price': 44}, {'price': '٤٤'}, {'price': ''}, {'symbol': 'NOPE'}, {'symbol': ''}, {'symbol': 'quilo'}, {'symbol': 'A' * 9}, {'symbol': 'QUI\u0000'}, {'side': 'short'}, {'time_in_force': 'gtd'}, {'time_in_force': 'gtd', 'expire_time': '2001-01-01T00:00:00.000000Z'}, {'time_in_force': 'gtd', 'expire_time': '9999-12-31T23:59:59.999999Z'}, {'order_type': 'market', 'price': None}, {'order_type': 'stop'}, {'order_type': 'stop', 'stop_price': '0.0001', 'price': None}, {'client_id': 'x' * 33}, {'client_id': ''}, {'client_id': '<img src=x>'}, {'v': 2}, {'v': None}, {'self_trade': 'x'}, {'quantity': 1000000, 'price': '43.00'}]):
        m = {**base, 'id': f'q{n}', **c}; m = {k: v for k, v in m.items() if v is not None}; w.send(m); a = w.until(lambda x: x.get('id') == f'q{n}' or x['type'] in ('kick',), timeout=8); e = None
        if a and a['type'] == 'ack': e = w.until(lambda x: x['type'] == 'exec', timeout=8)
        r[str(c)[:46]] = (a or {}).get('code') or (e or {}).get('reason') or (e or {}).get('status') or f'!!! {a}'; time.sleep(.12)
    print('  ORDERS', json.dumps(r, ensure_ascii=True)); return sum('!!!' in str(v) for v in r.values())
def odd_frames():
    r = {}
    def open_(): 
        w = WebSocket(PORT, {'Origin': ORIGIN}); return w
    for n, d in {'unmasked': b'\x81\x05hello', 'reserved bits': b'\xf1\x80abcd', 'bad opcode': b'\x83\x80abcd', 'huge': b'\x81\xff' + struct.pack('!Q', 2 ** 62) + b'abcd', 'too big': b'\x81\xff' + struct.pack('!Q', 20000) + b'\0\0\0\0' + b'a' * 20000, 'fragments': b'\x01\x81\0\0\0\0{' + b'\x00\x81\0\0\0\0 ' * 3000, 'ping flood': b'\x89\x80\0\0\0\0' * 20000, 'binary': b'\x82\x84\0\0\0\0abcd', 'bad utf8': b'\x81\x82\0\0\0\0\xff\xfe', 'close code': b'\x88\x82\0\0\0\0\x00\x01', 'deep': None}.items():
        w = open_()
        if d is None: d = b'\x81\xfe' + struct.pack('!H', 16000) + b'\0\0\0\0' + b'[' * 16000
        try: w.socket.sendall(d)
        except OSError: pass
        m = w.receive(3); r[n] = 'closed' if w.closed or m is None else m.get('code', m['type']); w.close()
    return r
def slow(n=800):
    ss = []
    for _ in range(n):
        try: s = socket.create_connection(('127.0.0.1', PORT), timeout=3); s.sendall(b'GET / HTTP/1.1\r\nHost: x\r\nX-a: '); ss.append(s)
        except OSError: break
    t = time.time(); alive = len(ss)
    while time.time() - t < 25:
        time.sleep(5)
        for s in ss:
            try: s.sendall(b'b')
            except OSError: pass
    dead = 0
    for s in ss:
        s.setblocking(False)
        try: dead += s.recv(1) == b''
        except BlockingIOError: pass
        except OSError: dead += 1
        s.close()
    return f'{alive} opened, {dead} shut by the exchange'
def many_ws(n=1500):
    ws = []; refused = 0
    for _ in range(n):
        try: w = WebSocket(PORT, {'Origin': ORIGIN}); w.send({'type': 'subscribe', 'v': 1, 'id': 'a', 'channels': [f'book:{s}:50' for s in ('QUILO', 'MIRRW', 'BRISK')] + ['trades:QUILO']}); ws.append(w)
        except OSError: refused += 1
    peak = rss('gateway'); time.sleep(20); peak = max(peak, rss('gateway'))  # nobody reads
    for w in ws: w.close()
    time.sleep(3); return f'{len(ws)} that never read, {refused} refused, gateway peak {peak} MB'
def many_guests():
    n = 0; codes = {}
    for _ in range(1200):
        c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=20); c.request('POST', '/api/v1/auth/guest', '{}', {'Origin': ORIGIN, 'Content-Type': 'application/json'}); a = c.getresponse(); a.read(); codes[a.status] = codes.get(a.status, 0) + 1
    return codes
def fix_noise():
    r = []
    for d in [b'8=FIX.4.4\x019=5\x0135=A\x0110=000\x01', b'8=FIX.4.4\x019=99999999\x0135=A\x01' + b'a' * 100000, bytes(R.randrange(256) for _ in range(20000)), b'8=FIX.4.4\x01' * 5000, b'GET / HTTP/1.1\r\n\r\n']:
        r.append(raw(d, port=FIX, wait=3)[:40])
    ss = [socket.create_connection(('127.0.0.1', FIX)) for _ in range(600)]; time.sleep(12); dead = 0
    for s in ss:
        s.setblocking(False)
        try: dead += s.recv(1) == b''
        except BlockingIOError: pass
        except OSError: dead += 1
        s.close()
    return r, f'600 that say nothing: {dead} shut after 12 s'
for n, f in [('nothing', lambda: time.sleep(100)), ('fix noise', fix_noise), ('guests', many_guests), ('fix noise', fix_noise), ('nothing', lambda: time.sleep(140)), ('fix noise', fix_noise), ('slow requests', slow), ('fix noise', fix_noise), ('nothing', lambda: time.sleep(120))]: attack(n, f)
for h in crowd: h.go = False
print('HONEST', sum(len(h.times) for h in crowd), 'orders, unanswered', sum(h.bad for h in crowd))
