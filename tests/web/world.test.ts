// The world in words and in pictures (§ Website): the board's tiles, the traders' faces and voices, the
// feed, and a figure over time.

import { heat, tiles } from '../../web/app/src/screens/board/treemap';
import {
  characterOf,
  firmNames,
  firmOf,
  groupOf,
  kindName,
  learn,
  type Firm,
} from '../../web/app/src/screens/firms/firms';
import { kSmall, quoteOf, smallKind } from '../../web/app/src/screens/firms/small';
import { linesOf } from '../../web/app/src/screens/world/lines';
import { placed, within } from '../../web/app/src/screens/world/line';
import {
  moodName,
  recordValue,
  saidOf,
  shortMoney,
  signedMoney,
  since,
} from '../../web/app/src/screens/world/words';
import { colourOf, pixelsOf } from '../../web/app/src/ui/creature';
import { parse } from '../../web/app/src/routes';

const kTime = '2026-12-02T14:30:00.000000Z';
const kThen = Date.parse(kTime);
const small = {
  time: kTime,
  trader: 'small-001',
  name: 'dipqueen_dot',
  small: true,
  why: 'cheap',
  symbol: 'QUILO',
  side: 'buy',
  quantity: 1200,
  price: '48.20',
} as const;

test('the tiles fill the box, each as large as its worth, and none lies on another', () => {
  const laid = tiles([{ value: 6 }, { value: 3 }, { value: 2 }, { value: 1 }], 0, 0, 120, 100);
  expect(laid).toHaveLength(4);
  for (const { item, width, height } of laid) {
    expect(width * height).toBeCloseTo((item.value / 12) * 12000, 5);
  }
  for (const a of laid) {
    for (const b of laid) {
      const apart =
        a === b ||
        a.x + a.width <= b.x + 1e-9 ||
        b.x + b.width <= a.x + 1e-9 ||
        a.y + a.height <= b.y + 1e-9 ||
        b.y + b.height <= a.y + 1e-9;
      expect(apart).toBe(true);
    }
  }
  expect(tiles([], 0, 0, 10, 10)).toEqual([]);
});

test('white can be read on every colour of the board', () => {
  const light = (part: number) => {
    const share = part / 255;
    return share <= 0.03928 ? share / 12.92 : ((share + 0.055) / 1.055) ** 2.4;
  };
  for (const percent of [-40, -7, -1, 0, 1, 7, 40]) {
    const [red = 0, green = 0, blue = 0] = (heat(percent).match(/\d+/g) ?? []).map(Number);
    const luminance = 0.2126 * light(red) + 0.7152 * light(green) + 0.0722 * light(blue);
    expect(1.05 / (luminance + 0.05)).toBeGreaterThan(4.5);
  }
});

test('every trader has a name for its kind, a way of deciding, and something to say', () => {
  expect(Object.keys(firmNames.value)).toHaveLength(24);
  for (const [id, [, kind]] of Object.entries(firmNames.value)) {
    expect(characterOf(id)?.decides.length, id).toBeGreaterThan(0);
    expect(kindName(kind)).not.toBe(kind);
  }
  const kinds = new Set(Array.from({ length: 120 }, (_, i) => smallKind(`small-${i + 1}`)));
  expect(kinds.size).toBe(12);
  for (const kind of kinds) {
    expect(kSmall[kind]?.decides.length, kind).toBeGreaterThan(0);
    expect(quoteOf(kind, true, 'QUILO', kTime)).toContain('QUILO');
    expect(quoteOf(kind, false, 'QUILO', kTime)).toContain('QUILO');
  }
});

test('a firm that came after another is known by its name, and trades as that one did', () => {
  const before = Object.entries(firmNames.value);
  const as = (id: string, name: string, kind: Firm['kind']) => ({
    id,
    name,
    kind,
    trades: 0,
    shares: 0,
    made: '0.00',
    open_orders: 0,
    minutes: [],
    last_day: [],
    last_day_largest: [],
  });
  learn({
    v: 1,
    trades: 0,
    with_people: 0,
    firms: [as('ashlock-capital', 'Ashlock Capital', 'leveraged')],
    closed: [
      {
        id: 'cindervane-capital',
        name: 'Cindervane Capital',
        kind: 'leveraged',
        began: kTime,
        ended: kTime,
        made: '-1.00',
        capital: '1.00',
        followed_by: 'ashlock-capital',
      },
    ],
  });
  expect(Object.keys(firmNames.value)).toEqual(['ashlock-capital']);
  expect(firmOf('ashlock-capital')?.[0]).toBe('Ashlock Capital');
  expect(firmOf('cindervane-capital')?.[0]).toBe('Cindervane Capital');
  expect(groupOf('ashlock-capital')).toBe('firms');
  expect(characterOf('ashlock-capital', 'leveraged')).toBe(characterOf('cindervane-capital'));
  // An exchange without simulated traders says nothing: the names stay.
  learn({ v: 1, trades: 0, with_people: 0, firms: [], closed: [] });
  expect(firmOf('ashlock-capital')).toBeDefined();
  learn({
    v: 1,
    trades: 0,
    with_people: 0,
    firms: before.map(([id, [name, kind]]) => as(id, name, kind)),
    closed: [],
  });
});

test('a small trader has a face of its own, the same each time and the same on both sides', () => {
  const face = pixelsOf('small-007');
  expect(pixelsOf('small-007')).toEqual(face);
  expect(face.filter((pixel) => pixel.eye).length).toBeGreaterThanOrEqual(2);
  for (const { x, y } of face) {
    expect(face.some((other) => other.x === 7 - x && other.y === y)).toBe(true);
  }
  const all = new Set(
    Array.from({ length: 120 }, (_, i) => {
      const id = `small-${i + 1}`;
      return JSON.stringify([colourOf(id), pixelsOf(id)]);
    }),
  );
  expect(all.size).toBeGreaterThan(60);
});

test('what a trader did is said in words, with what a small one has to say about it', () => {
  expect(saidOf(small, 'dip_buyer').did).toBe('bought 1,200 QUILO');
  expect(saidOf(small, 'dip_buyer').quote).toContain('QUILO');
  expect(
    saidOf({ ...small, small: false, trader: 'farrow-gale', why: 'news', side: 'sell' }, 'news'),
  ).toEqual({ did: 'sells 1,200 QUILO on the news.' });
  const broke: Omit<typeof small, 'symbol'> & { symbol?: string } = { ...small };
  delete broke.symbol;
  expect(saidOf(broke, 'gambler').did).toContain('lost everything');
});

test('the feed is one list, the newest first, of what was asked for', () => {
  const headline = {
    id: '7',
    time: '2026-12-02T14:30:01.000000Z',
    kind: 'company',
    title: 'Something',
    detail: 'It means something.',
    about: [],
  } as const;
  const firm = { ...small, small: false, trader: 'farrow-gale', time: '2026-12-02T14:30:02Z' };
  const all = linesOf([{ ...headline, about: [] }], [firm, small], 'all', 10);
  expect(all.map((line) => line.headline?.id ?? line.remark?.trader)).toEqual([
    'farrow-gale',
    '7',
    'small-001',
  ]);
  expect(linesOf([{ ...headline, about: [] }], [firm, small], 'small', 10)).toHaveLength(1);
  expect(linesOf([{ ...headline, about: [] }], [firm, small], 'news', 10)).toHaveLength(1);
  expect(linesOf([{ ...headline, about: [] }], [firm, small], 'all', 2)).toHaveLength(2);
});

test('money, moods, records and times are written the way they are read', () => {
  expect([1_250_000, 940_400, 12, 1.237e12].map(shortMoney)).toEqual([
    '$1.3m',
    '$940k',
    '$12',
    '$1.2tn',
  ]);
  expect([1500, -1500, 0.2].map(signedMoney)).toEqual(['+$1.5k', '−$1.5k', '$0']);
  expect([-80, -20, 0, 30, 90].map(moodName)).toEqual(['Panic', 'Fear', 'Calm', 'Greed', 'Frenzy']);
  expect(recordValue({ record: 'biggest_fall', value: '-9.80', time: kTime })).toBe('−9.80%');
  expect(recordValue({ record: 'busiest_second', value: '1204', time: kTime })).toBe(
    '1,204 trades',
  );
  expect(
    [1, 30, 300, 7200, 200_000].map((seconds) => since(kTime, kThen + seconds * 1000)),
  ).toEqual(['now', '30 s ago', '5 min ago', '2 h ago', '2 days ago']);
});

test('a line over time has its points by their time, and money the line of nothing', () => {
  const day = (days: number) => new Date(kThen + days * 86_400_000).toISOString();
  const points = [
    { time: day(0), value: -50 },
    { time: day(1), value: 0 },
    { time: day(4), value: 150 },
  ];
  const line = placed(points, 208, true);
  expect(line.at.map(({ x }) => x)).toEqual([0, 250, 1000]);
  expect(line.at[2]?.y).toBe(4);
  expect(line.at[0]?.y).toBe(204);
  expect(line.zero).toBe(line.at[1]?.y);
  // Of the last week: those in it, and the one before to begin with.
  const all = [0, 10, 20, 24, 27].map((days) => ({ time: day(days) }));
  expect(within(all, 'week', kThen + 28 * 86_400_000).map(({ time }) => time)).toEqual([
    day(20),
    day(24),
    day(27),
  ]);
  expect(within(all, 'all', kThen)).toEqual(all);
});

test('market makers are one group, and small traders another', () => {
  expect(groupOf('halden-pryce')).toBe('makers');
  expect(groupOf('nanowick')).toBe('makers');
  expect(groupOf('farrow-gale')).toBe('firms');
  expect(groupOf('small-044')).toBe('small');
  expect(groupOf('people')).toBeUndefined();
});

test('the pages have their addresses', () => {
  expect(parse('/')).toEqual({ screen: 'board' });
  expect(parse('/trade')).toEqual({ screen: 'trade' });
  expect(parse('/s/quilo')).toEqual({ screen: 'trade', symbol: 'QUILO' });
  expect(parse('/wire')).toEqual({ screen: 'wire' });
  expect(parse('/control')).toEqual({ screen: 'control' });
  expect(parse('/floor')).toEqual({ screen: 'floor' });
  expect(parse('/leaderboard/firms')).toEqual({ screen: 'leaderboard', of: 'firms' });
  expect(parse('/traders/small-001')).toEqual({ screen: 'traders', firm: 'small-001' });
  expect(parse('/traders/a/b')).toEqual({ screen: 'lost' });
});
