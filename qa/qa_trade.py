"""An exchange's customers that keep their own books, and check the exchange's against them."""
import shutil, http.client, json, os, random, sys, threading, time, sqlite3, glob, collections, signal, subprocess
from decimal import Decimal as D
sys.path.insert(0, 'tests/fix')
from wsclient import WebSocket
PORT = int(os.environ['HTTP']); ORIGIN = f'http://127.0.0.1:{PORT}'
problems = collections.OrderedDict(); lock = threading.Lock()
def bad(kind, *what):
    with lock:
        n, first = problems.get(kind, (0, None)); problems[kind] = (n + 1, first or ' '.join(map(str, what))[:900])
def http_(method, path, cookie=None, body=None, headers=None, timeout=15):
    c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=timeout); h = {'Host': f'127.0.0.1:{PORT}', 'Origin': ORIGIN, 'Content-Type': 'application/json'}
    if cookie: h['Cookie'] = cookie
    h.update(headers or {}); c.request(method, path, body=body, headers=h); r = c.getresponse(); data = r.read(); c.close()
    return r.status, dict(r.getheaders()), data
def patient(*a, **k):
    end = time.time() + 90
    while True:
        try:
            s, h, d = http_(*a, **k)
            if s not in (503, 429): return s, h, d
        except (OSError, http.client.HTTPException): s = 'no connection'
        if time.time() > end: bad('no answer for 90 s', a[:2], s); return 0, {}, b'{}'
        time.sleep(.3)
class Customer(threading.Thread):
    def __init__(s, n, stop):
        super().__init__(daemon=True); s.n = n; s.stop = stop; s.rnd = random.Random(1000 + n); s.trades = {}; s.orders = {}; s.lost = 0; s.acks = {}; s.ws = None; s.last_account = None; s.count = collections.Counter(); s.names = 0; s.seen_exec = set(); s.tape = collections.deque(maxlen=200)
        st, h, d = patient('POST', '/api/v1/auth/guest', body='{}'); s.cookie = h['Set-Cookie'].split(';')[0]; s.start_cash = D(json.loads(d)['cash']); s.id = json.loads(d)['account']['id']
    def connect(s):
        while time.time() < s.stop + 1500:
            try:
                s.ws = WebSocket(PORT, {'Origin': ORIGIN, 'Cookie': s.cookie})
                if s.ws.status == 101:
                    s.ws.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': ['account', f'stats:{SYMS[s.n % len(SYMS)]}']}); return True
            except OSError: pass
            time.sleep(.5)
        bad('could not connect again', s.n); return False
    def on(s, m):
        t = m['type']; s.count[t] += 1; s.tape.append((time.strftime('%T'), round(time.time() % 1, 3), 'two' if m.get('_two') else 'one', t, m.get('exec_type'), m.get('order_id'), m.get('client_id'), m.get('side'), m.get('order_type'), m.get('price'), m.get('leaves'), m.get('last_quantity'), m.get('last_price'), m.get('cash'), m.get('buying_power'), m.get('reason'), m.get('status')))
        if t == 'exec':
            s.count[m['exec_type']] += 1
            if m['exec_type'] == 'rejected': s.count['why ' + str(m.get('reason'))] += 1
            if m['exec_type'] == 'trade':
                k = m['trade_id'], m['order_id']; v = (m['symbol'], m['side'], D(m['last_price']), m['last_quantity'])
                if k in s.trades and s.trades[k] != v: bad('a fill told twice and differently', k, v, s.trades[k])
                s.trades[k] = v
                if m.get('price') and ((m['side'] == 'buy' and v[2] > D(m['price'])) or (m['side'] == 'sell' and v[2] < D(m['price']))): bad('filled at a worse price than the limit', m)
            if m['filled'] + m['leaves'] > m['quantity']: bad('filled and leaves exceed the quantity', m)
            if m['status'] == 'filled' and m['leaves']: bad('filled with some left', m)
            if m.get('order_id'):
                if m['status'] in ('open', 'partially_filled'): s.orders[m['order_id']] = m
                elif m['exec_type'] not in ('cancel_rejected',): s.orders.pop(m['order_id'], None)
        elif t == 'account':
            s.last_account = m
            if s.gone: s.waits.append((round(time.time() - s.gone, 1), s.why)); time.time() - s.gone > 3 and print('LONG', s.n, time.strftime('%T', time.localtime(s.gone)), round(time.time() - s.gone, 1), s.why, flush=True); s.gone = 0; s.why = ''
            over = D(m['buying_power']) < 0 or any(p['reserved'] > p['quantity'] for p in m['positions'])
            s.over = (s.over or time.time()) if over else 0  # an order that was given up and turned up: until it is cancelled
            if D(m['cash']) < 0 or (over and time.time() - s.over > 7):
                bad('negative money', m)
                if not s.told: s.told = 1; print('NEGATIVE', s.n, s.id, time.strftime('%T'), m, len(s.orders), flush=True); [print('   ', x, flush=True) for x in list(s.tape)[-60:]]; [print('   open', {k: o.get(k) for k in ('order_id', 'client_id', 'side', 'order_type', 'price', 'leaves', 'quantity')}, flush=True) for o in s.orders.values()]
            for p in m['positions']:
                if p['quantity'] < 0 or p['reserved'] < 0: bad('a position that cannot be', p)
        elif t == 'error': s.count['error ' + m['code']] += 1; m['code'] in ('rate_limit', 'exchange_busy') or bad('error ' + m['code'], m)
        elif t == 'kick': s.count['kick ' + str(m.get('reason'))] += 1; print('KICK', s.n, time.strftime('%T'), m.get('reason'), flush=True); m.get('reason') == 'signed_in_elsewhere' and bad('kicked for being elsewhere', m)
        elif t == 'stats': s.stats = m
    stats = None; told = 0; over = 0
    def order(s):
        r = s.rnd; sym = SYMS[s.n % len(SYMS)]; ref = D((s.stats or {}).get('last') or (s.stats or {}).get('previous_close') or '20'); s.names += 1
        tick = D('0.01') if ref >= 1 else D('0.0001')
        near = lambda w: max(tick, (ref * D(1 + r.uniform(-w, w))).quantize(tick))
        q = r.choice([1, 7, 50, 100, 100, 200, 333, 1000]); side = r.choice(['buy', 'sell']); kind = r.choice(['limit'] * 6 + ['market'] * 2 + ['stop', 'stop_limit'])
        m = {'type': 'order.new', 'v': 1, 'id': f'o{s.names}', 'client_id': f'c{s.n}-{s.names}', 'symbol': sym, 'side': side, 'order_type': kind, 'quantity': q, 'time_in_force': r.choice(['day', 'day', 'gtc', 'ioc', 'fok']) if kind != 'market' else r.choice(['ioc', 'day'])}
        if kind in ('limit', 'stop_limit'): m['price'] = str(near(.02))
        if kind in ('stop', 'stop_limit'): m['stop_price'] = str(near(.02)); m['time_in_force'] = 'day'
        if r.random() < .1: m['self_trade'] = r.choice(['cancel_newest', 'cancel_oldest', 'cancel_both', 'decrement_and_cancel'])
        s.ws.send(m)
    def tab(s):
        'A second connection of the same account, wherever it ends up.'
        try:
            if s.two: s.two.close()
            s.two = WebSocket(PORT, {'Origin': ORIGIN, 'Cookie': s.cookie})
            if s.two.status != 101: s.two = None; return
            s.two.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': ['account']}); s.count['tabs'] += 1
        except OSError: s.two = None
    two = None; gone = 0; why = ''; waits = ()
    def run(s):
        s.connect(); next_ = time.time(); quiet = 0; tab_at = time.time() + 5 + s.n if s.n % 2 else s.stop + 9
        while time.time() < s.stop:
            try:
                if time.time() >= next_ and s.ws:
                    next_ = time.time() + s.rnd.uniform(.08, .35); x = s.rnd.random(); own = list(s.orders)
                    one = s.ws; s.ws = s.two if s.two and s.rnd.random() < .5 else s.ws
                    if x < .7 or not own: s.order()
                    elif x < .85: s.ws.send({'type': 'order.cancel', 'v': 1, 'id': 'x', 'order_id': s.rnd.choice(own)})
                    elif x < .97:
                        o = s.orders[s.rnd.choice(own)]; m = {'type': 'order.replace', 'v': 1, 'id': f'r{s.names}-{s.rnd.random()}', 'order_id': o['order_id'], 'quantity': max(1, o['quantity'] + s.rnd.choice([-50, 0, 50]))}
                        for k in ('price', 'stop_price'):
                            if o.get(k): m[k] = str(D(o[k]) + (D('0.01') if D(o[k]) >= 1 else D('0.0001')) * s.rnd.randint(0, 3))
                        s.ws.send(m)
                    else: s.ws.send({'type': 'order.mass_cancel', 'v': 1, 'id': 'm'})
                    s.ws = one
                if time.time() > tab_at: s.tab(); tab_at = time.time() + s.rnd.uniform(5, 40)
                if s.two:
                    try:
                        o = s.two.receive(timeout=.01)
                        if o: o['_two'] = 1; s.on(o)
                        elif s.two.closed: s.two = None
                    except (OSError, ConnectionError): s.two = None
                if s.rnd.random() < .0004: s.count['moved'] += 1; s.why = 'moved'; raise ConnectionError
                m = s.ws.receive(timeout=.05)
                if m: s.on(m); quiet = time.time()
                elif s.ws.closed or time.time() - (quiet or time.time()) > 45: raise ConnectionError
            except (OSError, ConnectionError, BrokenPipeError):
                if s.ws is s.two: s.ws, s.two = one, None; continue
                s.tape.append((time.strftime('%T'), 'CUT', s.why)); s.gone = s.gone or time.time(); s.waits = list(s.waits); s.lost += 1; s.ws.close(); s.orders.clear(); quiet = time.time()
                if not s.connect(): return
                s.why = s.why if s.why == 'moved' else 'cut'
    def settle(s):
        "Everything still open is ended, and then the exchange's word is compared with ours."
        if s.two: s.two.close()
        if not s.connect(): return
        s.gone = 0  # the customers settle one after the other: this is no wait
        end = time.time() + 40
        while time.time() < end:
            if s.ws.closed:
                print('CUT WHILE SETTLING', s.n, s.id, time.strftime('%T'), [x for x in s.tape if x[3] in ('kick', 'error')][-2:], flush=True); s.cuts = getattr(s, 'cuts', 0) + 1
                if s.cuts > 3: bad('cut again and again while all is quiet', s.n)
                if not s.connect(): return
            st, _, d = patient('GET', '/api/v1/orders', s.cookie); left = json.loads(d).get('orders', [])
            if not left: break
            try: s.ws.send({'type': 'order.mass_cancel', 'v': 1, 'id': 'm'})
            except OSError: s.ws.closed = True; continue
            t = time.time()
            while time.time() - t < 1.5:
                m = s.ws.receive(timeout=.2)
                if m: s.on(m)
        else: bad('orders that do not end', s.n, len(left), left[0])
        fills = {}; before = ''; pages = 0; ex = 0
        while True:
            st, _, d = patient('GET', '/api/v1/executions' + (f'?before={before}' if before else ''), s.cookie); page = json.loads(d); pages += 1
            for e in page.get('executions', []):
                ex += 1
                if e['exec_type'] == 'trade':
                    k = e['trade_id'], e['order_id']
                    if k in fills: bad('a fill twice in the history', k)
                    fills[k] = (e['symbol'], e['side'], D(e['last_price']), e['last_quantity'])
            before = page.get('next')
            if not before or pages > 3000: break
        full = ex < 9000
        for k, v in s.trades.items():
            if fills.get(k) != v and (full or k in fills): bad('a fill told to the customer is not in the history', s.n, k, v, fills.get(k))
        s.missed = len(set(fills) - set(s.trades)); s.folded = len(set(s.trades) - set(fills)); fills = {**s.trades, **fills}
        cash = s.start_cash; pos = collections.Counter()
        for sym, side, p, q in fills.values(): cash += (-p if side == 'buy' else p) * q; pos[sym] += q if side == 'buy' else -q
        st, _, d = patient('GET', '/api/v1/account', s.cookie); a = json.loads(d); have = {p['symbol']: p['quantity'] for p in a['positions']}
        if D(a['cash']) != cash: bad('cash does not add up', s.n, a['cash'], cash)
        if have != {k: v for k, v in pos.items() if v}: bad('positions do not add up', s.n, have, dict(pos))
        t = time.time()
        while time.time() - t < 3:
            m = s.ws.receive(timeout=.3)
            if m: s.on(m)
        l = s.last_account
        if l and (D(l['cash']) != cash or D(l['buying_power']) != cash or any(p['reserved'] for p in l['positions'])): bad('the live account differs once all is over', s.n, l, cash)
        s.executions = ex; s.ws.close()
class Watcher(threading.Thread):
    "Keeps a book from its updates, and compares it with a fresh snapshot of the same number."
    def __init__(s, sym, stop): super().__init__(daemon=True); s.sym = sym; s.stop = stop; s.compared = s.updates = s.crossed = 0; s.phase = None
    def run(s):
        while time.time() < s.stop:
            try: s.watch()
            except (OSError, ConnectionError): time.sleep(.5)
    def watch(s):
        port = 28970 + random.randint(1, int(os.environ.get('GATEWAYS', 1)))  # a gateway numbers its books itself, so both views are of one
        ws = WebSocket(port, {'Origin': f'http://127.0.0.1:{port}'}); ws.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': [f'market:{MARKET[s.sym]}', f'book:{s.sym}:50']}); phase = {}; book = None; past = {}; again = time.time() + 5; other = wait = None
        while time.time() < s.stop:
            m = ws.receive(timeout=5)
            if m is None:
                if ws.closed: return
                continue
            if m['type'] == 'kick': return
            if m['type'] == 'phase':
                since = time.time()
                if m.get('symbol') is None or m['phase'] in ('paused', 'halted'): phase[m.get('symbol')] = m['phase']
                else: phase.pop(m['symbol'], None)
            if m['type'] not in ('book.snapshot', 'book.update'): continue
            if m['type'] == 'book.snapshot': book = {'bids': {}, 'asks': {}}
            elif book is None: bad('an update before the snapshot', m); continue
            elif m['seq'] != seq + 1: bad('a gap in the book', s.sym, seq, m['seq']); return
            seq = m['seq']; s.updates += 1
            for side in ('bids', 'asks'):
                for l in m[side]:
                    if l['quantity'] == 0: book[side].pop(D(l['price']), None)
                    else: book[side][D(l['price'])] = (l['quantity'], l['orders'])
                    if l['quantity'] < 0 or l['orders'] < 0 or (l['quantity'] > 0) != (l['orders'] > 0): bad('a level that cannot be', l)
            if phase.get(s.sym, phase.get(None)) == 'continuous' and time.time() - since > 2 and book['bids'] and book['asks'] and max(book['bids']) >= min(book['asks']): s.crossed += 1; bad('a crossed book', time.strftime('%T'), s.sym, max(book['bids']), min(book['asks']), m['type'], seq, phase, round(time.time() - since, 1), [(str(k), v) for k, v in sorted(book['bids'].items(), reverse=True)[:5]], [(str(k), v) for k, v in sorted(book['asks'].items())[:5]])
            past[seq] = [(p, *book['bids'][p]) for p in sorted(book['bids'], reverse=True)[:10]], [(p, *book['asks'][p]) for p in sorted(book['asks'])[:10]]
            past.pop(seq - 1000, None)
            if other:  # a fresh view, and the update after it: the same book as ours at that number (what a snapshot has beyond its number comes again in the next update)
                o = other.receive(timeout=.01)
                if o and o['type'] == 'book.snapshot': fresh = {k: {D(l['price']): (l['quantity'], l['orders']) for l in o[k]} for k in ('bids', 'asks')}; at = o['seq']
                elif o and o['type'] == 'book.update':
                    if o['seq'] != at + 1: bad('a gap in the fresh book', s.sym, at, o['seq'])
                    for k in ('bids', 'asks'):
                        for l in o[k]:
                            if l['quantity']: fresh[k][D(l['price'])] = (l['quantity'], l['orders'])
                            else: fresh[k].pop(D(l['price']), None)
                    other.close(); other = None; wait = o['seq'], [(p, *fresh['bids'][p]) for p in sorted(fresh['bids'], reverse=True)[:10]], [(p, *fresh['asks'][p]) for p in sorted(fresh['asks'])[:10]]
            elif time.time() > again and not wait:
                other = WebSocket(port, {'Origin': f'http://127.0.0.1:{port}'}); other.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': [f'book:{s.sym}:50']}); again = time.time() + 5
            if wait and wait[0] in past:
                if past[wait[0]] != wait[1:]: bad('a book kept from updates differs from a fresh one', time.strftime('%T'), s.sym, wait[0], past[wait[0]][0][:4], past[wait[0]][1][:4], wait[1][:4], wait[2][:4])
                s.compared += 1; wait = None
def ledger(db):
    c = sqlite3.connect(f'file:{db}?mode=ro', uri=True); q = lambda x: c.execute(x).fetchall()
    cols = [r[1] for r in q('pragma table_info(executions)')]; print('columns', cols)
    lq = [x for x in cols if x.startswith('last_q')][0]; lp = [x for x in cols if x.startswith('last_p')][0]; tid = [x for x in cols if 'trade_id' in x][0]
    one = q(f'select count(*) from (select market_id, {tid} from executions where {lq} > 0 group by 1, 2 having count(*) != 2 or min({lq}) != max({lq}) or min({lp}) != max({lp}) or count(distinct side) != 2)')[0][0]
    folded = q('select count(*) from let_go_shares')[0][0]
    cash, start = q('select sum(cash) from balances')[0][0], q('select sum(starting_balance) from accounts')[0][0]; print('CASH in all', cash, 'given', start, 'folded rows', folded)
    if cash != start: bad('cash in all is not what was given', cash - start)
    if one and not folded: time.sleep(2); one = q(f'select count(*) from (select market_id, {tid} from executions where {lq} > 0 group by 1, 2 having count(*) != 2)')[0][0] if one < 5 else one  # one side is written a moment after the other
    if one and not folded: bad('trades without two equal sides in the record', one, q(f'select market_id, {tid}, count(*), group_concat(account_id), group_concat({lq}) from executions where {lq} > 0 group by 1, 2 having count(*) != 2 limit 3'))
    a, b = q(f'select count(distinct market_id || "-" || {tid}) from executions where {lq} > 0')[0][0], q('select count(*) from trades')[0][0]
    for r in q('select * from (select market_id, lag(report_seq) over w p, report_seq r, lag(time) over w pt, time t from executions window w as (partition by market_id order by report_seq)) where r - p > 60'): print('JUMP market', r[0], r[1], '->', r[2], 'missing', r[2] - r[1] - 1, time.strftime('%T', time.localtime(r[3] // 10**9)), r[3] % 10**9 // 10**6, time.strftime('%T', time.localtime(r[4] // 10**9)), r[4] % 10**9 // 10**6)
    all_ = {}
    for d in sorted(glob.glob(os.path.dirname(os.path.dirname(db)) + '/d*/dse.db')):
        for tries in range(5):
            try:
                o = sqlite3.connect(f'file:{d}?mode=ro', uri=True); o.execute('begin'); w = lambda x: tuple(o.execute(x).fetchone())
                at = w('select seq, (select max(term) from terms) from copied'); is_ = tuple(w(x) for x in ('select count(*), sum(report_seq), sum(time % 1000003) from executions', 'select count(*), sum(updated_seq), sum(leaves_quantity) from orders', 'select count(*), sum(cash) from balances', 'select count(*), sum(trade_id) from trades', 'select count(*), sum(volume), sum(close) from candles', 'select count(*), sum(quantity), sum(cost) from positions', 'select sum(report_seq), sum(md_stream_seq) from applied')); break
            except sqlite3.Error as e: at, is_ = str(e), None; time.sleep(1)
        print('COPY', d[-12:], at, is_)
        if is_ and all_.setdefault(at, (d, is_))[1] != is_: bad('two copies at the same commit differ', at, d, is_, all_[at])
    if abs(a - b) > 40 and not folded: bad('prints and executions differ in number', a, b)  # (counted one after the other while trading goes on)
    print('LEDGER trades', b, 'executions', q('select count(*) from executions')[0][0], 'shares in all', q('select symbol, sum(quantity) from positions group by 1 having sum(quantity) != 0')[:4], 'accounts', q('select kind, count(*) from accounts group by 1'))
st, _, d = patient('GET', '/api/v1/instruments'); SYMS = [i['symbol'] for i in json.loads(d)['instruments']][::4]; MARKET = {i['symbol']: i['market'] for i in json.loads(d)['instruments']}
if __name__ == '__main__':
    minutes = float(sys.argv[1]); stop = time.time() + 60 * minutes; people = [Customer(n, stop) for n in range(int(sys.argv[2]))]; watchers = [Watcher(s, stop) for s in SYMS]
    for t in people + watchers: t.start()
    def leader():
        for i in range(1, 9):
            try:
                c = http.client.HTTPConnection('127.0.0.1', 28932 if i == 1 else 28980 + i, timeout=3); c.request('GET', '/metrics'); t = c.getresponse().read().decode()
                if '\ndse_data_leads 1' in t: return 'data' if i == 1 else f'data{i}'
            except OSError: pass
        return 'data'
    kills = sys.argv[4:] ; pidfile = sys.argv[3]
    for k in kills:
        time.sleep(60 * minutes / (len(kills) + 1)); what = random.choice([os.path.basename(p)[:-4] for p in glob.glob(f'{pidfile}/engine*.pid')]) if k in ('wipe', 'engine') else random.choice([os.path.basename(p)[:-4] for p in glob.glob(f'{pidfile}/gateway*.pid')]) if k in ('gateway', 'stop') else leader() if k in ('data', 'stopdata', 'wipedata') else k; pid = int(open(f'{pidfile}/{what}.pid').read()); print('KILL', time.strftime('%T'), k, what, pid, flush=True); os.kill(pid, signal.SIGTERM if k in ('stop', 'stopdata') else signal.SIGKILL)
        if k == 'wipedata': shutil.rmtree(f"{pidfile}/d{what[4:]}")
        if k == 'wipe':  # the engine's volume is lost with it
            for x in glob.glob(f'{pidfile}/e{what[7:]}/*'): shutil.rmtree(x)
    for t in people + watchers: t.join(timeout=60 * minutes + 200)
    time.sleep(3)
    for p in people:
        try: p.settle()
        except Exception as e: bad('settling failed', type(e).__name__, e)
    time.sleep(3); ledger(f'{pidfile}/{leader().replace(chr(97)+chr(116)+chr(97), str())}/dse.db')
    total = collections.Counter()
    for p in people: total.update(p.count)
    print('CUSTOMERS', len(people), 'fills', sum(len(p.trades) for p in people), 'reconnects', sum(p.lost for p in people), 'folded away', sum(getattr(p, 'folded', 0) for p in people), 'missed while away', sum(getattr(p, 'missed', 0) for p in people), dict(total))
    w = sorted(x for p in people for x in p.waits); print('WAITS moved', [x[0] for x in w if x[1] == 'moved'], 'cut', [x[0] for x in w if x[1] != 'moved'])
    for x in w: x[0] > 45 and bad('without an account for long', x)
    print('BOOKS', [(w.sym, w.updates, w.compared) for w in watchers])
    print('PROBLEMS', len(problems))
    for k, (n, first) in problems.items(): print('  !!', k, 'x', n, '|', first)
    sys.exit(1 if problems else 0)
