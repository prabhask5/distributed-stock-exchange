import sys, tomllib
b = tomllib.load(open('budgets.toml', 'rb'))['budget']; got = {}
for l in open(sys.argv[1]):
    p = l.split()
    if len(p) == 3:
        try: got[p[0]] = float(p[1])
        except ValueError: pass
for x in b:
    v = got.get(x['name']); lim = x.get('max', x.get('min')); bad = v is None or ('max' in x and v > x['max']) or ('min' in x and v < x['min'])
    print(('OVER ' if bad else 'ok   ') + x['name'], v, 'max' if 'max' in x else 'min', lim)
