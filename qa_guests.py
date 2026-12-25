import http.client, json, os, subprocess, sys, time, urllib.request, re
PORT = int(os.environ['HTTP']); W = sys.argv[3]; ORIGIN = f'http://127.0.0.1:{PORT}'
def pid(n): return open(f'{W}/{n}.pid').read().strip()
def guest():
    t = time.time(); c = http.client.HTTPConnection('127.0.0.1', PORT, timeout=20); c.request('POST', '/api/v1/auth/guest', '{}', {'Origin': ORIGIN, 'Content-Type': 'application/json'}); r = c.getresponse(); r.read(); return r.status, time.time() - t
def metrics(port, what):
    try: return ' '.join(l for l in urllib.request.urlopen(f'http://127.0.0.1:{port}/metrics', timeout=5).read().decode().splitlines() if not l.startswith('#') and re.search(what, l) and 'bucket' not in l)[:900]
    except Exception as e: return repr(e)
def threads(n):
    p = pid(n); out = []
    for t in sorted(os.listdir(f'/proc/{p}/task'), key=int):
        x = open(f'/proc/{p}/task/{t}/stat').read(); a, b = x.rsplit(')', 1); b = b.split(); out.append(f'{a.split("(")[1]}:{b[0]}:{(int(b[11]) + int(b[12])) / 100:.1f}s')
    return ' '.join(out)
def stacks(n): print('STACKS', n); print(subprocess.run(['gdb', '-p', pid(n), '-batch', '-ex', 'set pagination off', '-ex', 'thread apply all bt 14'], capture_output=True, text=True).stdout[-14000:], flush=True)
total = 0; dead = 0
for block in range(24):
    s = [guest() for _ in range(150)]; total += 150; codes = {}
    for c, _ in s: codes[c] = codes.get(c, 0) + 1
    print(f'BLOCK {total}: {codes} slowest {max(t for _, t in s):.2f}s', '| data', metrics(28932, 'dse_data|rpc|queued'), flush=True)
    time.sleep(3); c, t = guest(); print('  after', c, f'{t:.2f}', '| gw', metrics(28934, 'refus|asked|rpc|lost|busy'), flush=True)
    if c != 200:
        dead += 1
        if dead == 1:
            for n in ('data', 'gateway'): print('THREADS', n, threads(n))
            stacks('data'); time.sleep(5)
            for n in ('data', 'gateway'): print('THREADS', n, threads(n))
            stacks('data'); stacks('gateway'); break
for _ in range(6): time.sleep(5); print('later', guest(), flush=True)
