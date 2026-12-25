import sys, time, json, sqlite3, urllib.request, os, threading
sys.path.insert(0, 'tests/deploy'); sys.path.insert(0, 'tests/fix')
import test_all_in_one as T
from wsclient import WebSocket
def get(port, path):
    try: return urllib.request.urlopen(f'http://127.0.0.1:{port}{path}', timeout=5).read().decode()
    except Exception as e: return repr(e)
lock = threading.Lock(); took = []; silent = 0
def one(n):
    global silent
    x = T.AllInOne(); t = time.time()
    try:
        if not x.ready(): print('NOT READY', x.output()); return
        while time.time() - t < 45:
            if T.prints(x): break
            time.sleep(.2)
        s = time.time() - t; took.append(s)
        if s >= 45:
            with lock:
                silent += 1
                if silent <= 3:
                    print(f'==== SILENT {n}'); out = x.output(); print(out[-3500:])
                    import re
                    for p in sorted(set(re.findall(r'metrics on port (\d+)', out))): print('METRICS', p, ' '.join(l for l in get(p, '/metrics').splitlines() if not l.startswith('#') and 'bucket' not in l)[:3000])
                    print('INSTR', get(x.http, '/api/v1/instruments')[:600]); print('MARKETS', get(x.http, '/api/v1/markets')); print('TOPO', get(x.http, '/api/v1/topology')); print('CANDLES', get(x.http, '/api/v1/candles?symbol=TESTA&interval=60')[:300])
                    c = sqlite3.connect(f'file:{x.directory}/state/data-service/dse.db?mode=ro', uri=True)
                    for q in ('select exec_type, order_status, reject_reason, count(*), min(time), max(time) from executions group by 1,2,3', 'select account_id, kind, display_name from accounts', 'select * from leases', 'select account_id, cash from balances', 'select * from positions', 'select * from applied', 'select * from last_prices', 'select count(*) from trades', 'select account_id, side, price, leaves_quantity, status from orders o join executions e using (market_id) where e.report_seq = o.updated_seq and o.status in (0,1) limit 12'):
                        try: print('SQL', q[:60], c.execute(q).fetchall()[:14])
                        except Exception as e: print('SQL', q[:50], e)
                    w = WebSocket(x.http, {'Origin': f'http://127.0.0.1:{x.http}'}); w.send({'type': 'subscribe', 'v': 1, 'id': 's', 'channels': ['book:TESTA:10', 'market:main', 'stats:TESTA', 'trades:TESTA']}); end = time.time() + 4
                    while time.time() < end:
                        m = w.receive(timeout=.5)
                        if m: print('WS', json.dumps(m)[:500])
                    sys.stdout.flush()
    finally: x.stop()
def lane(k):
    for i in range(int(sys.argv[1])): one(f'{k}.{i}')
ts = [threading.Thread(target=lane, args=(k,)) for k in range(int(sys.argv[2]))]; [t.start() for t in ts]; [t.join() for t in ts]
took.sort(); print('STARTS', len(took), 'silent', silent, 'first trade after', [round(took[int(len(took) * f)], 1) for f in (0, .5, .9, .99)])
