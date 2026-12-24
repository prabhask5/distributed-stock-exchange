import os, sys, time, sqlite3, glob
pids = dict(zip(('data', 'engine', 'gateway'), sys.argv[2:5])); W = sys.argv[1]; minutes = int(sys.argv[5])
def size(d): return sum(os.stat(os.path.join(r, f)).st_blocks * 512 for r, _, fs in os.walk(d) for f in fs) // 1024 ** 2
def cpu(p): x = open(f'/proc/{p}/stat').read().rsplit(')', 1)[1].split(); return (int(x[11]) + int(x[12])) / 100
def rss(p): return [int(l.split()[1]) // 1024 for l in open(f'/proc/{p}/status') if l.startswith('VmRSS')][0]
db = glob.glob(W + '/d/**/*.db', recursive=True) or glob.glob(W + '/d/**/*.sqlite*', recursive=True); print('db', db, flush=True)
last = {k: cpu(p) for k, p in pids.items()}; t0 = time.time()
for m in range(minutes // 5):
    time.sleep(300); now = {k: cpu(p) for k, p in pids.items()}
    c = sqlite3.connect(f'file:{db[0]}?mode=ro', uri=True); tables = [r[0] for r in c.execute("select name from sqlite_master where type='table'")]
    rows = {t: c.execute(f'select count(*) from {t}').fetchone()[0] for t in tables}
    print(f'GROW min={(time.time() - t0) / 60:.0f} dataMB={size(W + "/d")} engineMB={size(W + "/e")} cpu%=', {k: round((now[k] - last[k]) / 3, 1) for k in pids}, 'rssMB=', {k: rss(p) for k, p in pids.items()}, {k: v for k, v in rows.items() if v > 200}, flush=True); last = now; c.close()
c = sqlite3.connect(f'file:{db[0]}?mode=ro', uri=True)
try: print('BYTES', c.execute('select name, sum(pgsize)/1048576.0 s from dbstat group by name order by s desc limit 14').fetchall())
except Exception as e: print(e)
print('KINDS', c.execute('select a.kind, count(*) from executions e join accounts a using(account_id) group by 1').fetchall(), c.execute('select status, count(*) from orders group by 1').fetchall())
