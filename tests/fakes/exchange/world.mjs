// The simulated world of the fake exchange: its traders, what they do and say, its news and its
// days, always the same (§ Testing). The shapes are the public API's (§ Web API).

const kHour = 3_600_000;

/** What is so many milliseconds from `now` (before it, below nothing), as the API writes a time. */
const at = (now, ms) => new Date(Date.parse(now) + ms).toISOString().replace('Z', '000Z');

/** A number from 0 to 1 that is always the same for `n`. */
function some(n) {
  const mixed = Math.sin(n * 127.1) * 43758.5453;
  return mixed - Math.floor(mixed);
}

/** The kinds of small traders, each with the first of it. */
const kKinds = [
  ['dip_buyer', 'dipqueen_dot'],
  ['chaser', 'moonshot_milo'],
  ['panicker', 'papercut_pete'],
  ['holder', 'patient_pru'],
  ['day_trader', 'lunchbreak_lou'],
  ['rumour_follower', 'whispers_wen'],
  ['superfan', 'snarl_forever'],
  ['chart_reader', 'chartline_chidi'],
  ['penny_hunter', 'pennyjar_jo'],
  ['copycat', 'copycat_cass'],
  ['gambler', 'allin_ali'],
  ['saver', 'monthly_mags'],
];

const smallId = (index) => `small-${String(index + 1).padStart(3, '0')}`;

function smallOnes() {
  return Array.from({ length: 120 }, (_, i) => {
    const [kind, first] = kKinds[i % 12];
    const day = (some(i + 3) - 0.52) * 400;
    return {
      id: smallId(i),
      name: i < 12 ? first : `quiet_${first.split('_')[1]}${10 + i}`,
      small: true,
      kind,
      trades: Math.round(some(i) * 60),
      open_orders: 0,
      worth: (3000 + some(i + 7) * 40_000).toFixed(2),
      made: madeOf(day, i),
      distance_us: Math.round(60_000 + some(i + 900) * 180_000),
      ...(kind === 'gambler' ? { times_broke: 1 + (i % 3) } : {}),
    };
  });
}

/** What has been made in a week, a month and all, for what was made today. */
function madeOf(day, seed) {
  return {
    day: day.toFixed(2),
    week: (day * 5 * (some(seed + 11) - 0.2)).toFixed(2),
    month: (day * 14 * (some(seed + 12) - 0.2)).toFixed(2),
    all: (day * 30 * (some(seed + 13) - 0.2)).toFixed(2),
  };
}

export const tradersOf = (_now, firms) => ({
  v: 1,
  traders:
    firms.length === 0
      ? []
      : [
          ...firms.map(([id, name, kind, trades, made, open_orders], i) => ({
            id,
            name,
            small: false,
            kind,
            trades,
            open_orders,
            worth: ((2 + i) * 1.1e8).toFixed(2),
            made: madeOf(Number(made), i + 200),
            distance_us: Math.round(7 * 1.45 ** i * 10) / 10,
            since: '2026-11-02T14:30:00.000000Z',
          })),
          ...smallOnes(),
        ],
});

/** Every trading day of three weeks, and now: how `all` came to be. */
function historyOf(now, all, seed) {
  const days = 64;
  return Array.from({ length: days + 1 }, (_, i) => {
    const part = i / days;
    const wobble = Math.sin(part * 9 + seed) * 0.25 + (some(seed * 31 + i) - 0.5) * 0.16;
    return {
      time: at(now, i === days ? 0 : (i - days) * 8 * kHour - 6.5 * kHour),
      made: (all * (part + wobble * (1 - part) * (part > 0 ? 1 : 0))).toFixed(2),
    };
  });
}

function saidOf(now, small, trader, name, why, symbol, side, quantity, price, ago) {
  return { time: at(now, -ago * 1000), trader, name, small, why, symbol, side, quantity, price };
}

const remarksOf = (now) => [
  saidOf(now, true, 'small-001', 'dipqueen_dot', 'cheap', 'KORVI', 'buy', 12, '64.05', 1),
  saidOf(now, false, 'farrow-gale', 'Farrow Gale', 'news', 'MIRRW', 'sell', 4000, '111.85', 3),
  saidOf(now, true, 'small-011', 'allin_ali', 'impulse', 'TALLO', 'buy', 900, '2.0980', 5),
  saidOf(now, true, 'small-003', 'papercut_pete', 'fall', 'WYNDL', 'sell', 40, '9.31', 8),
  saidOf(
    now,
    false,
    'trendrow-partners',
    'Trendrow Partners',
    'rise',
    'YARRO',
    'buy',
    600,
    '16.25',
    11,
  ),
  saidOf(now, false, 'stonemere-bank', 'Stonemere Bank', 'plan', 'ZEPHA', 'buy', 800, '880.10', 14),
  saidOf(now, true, 'small-005', 'lunchbreak_lou', 'habit', 'QUILO', 'buy', 5, '48.62', 21),
  saidOf(
    now,
    false,
    'counterwick-capital',
    'Counterwick Capital',
    'cheap',
    'MIRRW',
    'buy',
    300,
    '111.80',
    26,
  ),
  saidOf(now, true, 'small-012', 'monthly_mags', 'habit', 'QUILO', 'buy', 3, '48.60', 34),
  saidOf(
    now,
    false,
    'nightwhistle-quant',
    'Nightwhistle Quant',
    'plan',
    'NIMBQ',
    'sell',
    400,
    '24.02',
    41,
  ),
];

const headlinesOf = (now) => [
  {
    id: '41',
    time: at(now, -95_000),
    kind: 'company',
    title: 'Mirrowfield Bank finds a hole in its books',
    detail: 'Nobody can say yet how large it is.',
    about: [{ symbol: 'MIRRW', good: false, moved_percent: '-1.90' }],
  },
  {
    id: '40',
    time: at(now, -22 * 60_000),
    kind: 'industry',
    title: 'Cloud prices fall again',
    detail: 'Good for whoever rents it, bad for whoever sells it.',
    about: [
      { symbol: 'NIMBQ', good: false, moved_percent: '-0.80' },
      { symbol: 'WYNDL', good: true, moved_percent: '0.40' },
    ],
  },
  {
    id: '39',
    time: at(now, -61 * 60_000),
    kind: 'results',
    title: 'Zephara Aerospace earns more than expected',
    detail: '$9.60 a share, where $9.10 was expected.',
    about: [{ symbol: 'ZEPHA', good: true, moved_percent: '2.30' }],
  },
];

export function worldOf(now, simulated) {
  return {
    type: 'world.snapshot',
    v: 1,
    index: { value: '1012.50', change_percent: '1.25' },
    mood: simulated ? { all: 24, firms: 6, small: 48 } : { all: 0, firms: 0, small: 0 },
    trades: Array.from({ length: 60 }, (_, i) =>
      simulated ? Math.round(420 + 190 * some(i + 40) + 120 * Math.sin(i / 7)) : 0,
    ),
    headlines: simulated ? headlinesOf(now) : [],
    remarks: simulated ? remarksOf(now) : [],
  };
}

export const tradesOf = (now, simulated) => ({
  type: 'world.trades',
  v: 1,
  time: now,
  moves: simulated
    ? [
        { trader: 'halden-pryce', symbol: 'QUILO', net: -48_200, trades: 24 },
        { trader: 'halden-pryce', symbol: 'NIMBQ', net: 31_000, trades: 11 },
        { trader: 'orrin-wake', symbol: 'ZEPHA', net: -96_000, trades: 17 },
        { trader: 'quickfall-trading', symbol: 'QUILO', net: 61_500, trades: 31 },
        { trader: 'quickfall-trading', symbol: 'MIRRW', net: -84_000, trades: 28 },
        { trader: 'farrow-gale', symbol: 'MIRRW', net: -210_000, trades: 9 },
        { trader: 'nanowick', symbol: 'ZEPHA', net: 74_000, trades: 14 },
        { trader: 'stonemere-bank', symbol: 'ZEPHA', net: 120_000, trades: 3 },
        { trader: 'small-001', symbol: 'KORVI', net: 768, trades: 1 },
        { trader: 'small-011', symbol: 'TALLO', net: 1888, trades: 2 },
        { trader: 'small-003', symbol: 'WYNDL', net: -372, trades: 1 },
        { trader: 'people', symbol: 'QUILO', net: 4860, trades: 1 },
      ]
    : [],
});

export function traderOf(now, firms, id) {
  const trader = tradersOf(now, firms).traders.find((one) => one.id === id);
  if (trader === undefined) {
    return undefined;
  }
  const seed = id.length + id.charCodeAt(id.length - 1);
  return {
    v: 1,
    trader,
    history: historyOf(now, Number(trader.made.all), seed),
    diary: ['QUILO', 'ZEPHA', 'KORVI', 'YARRO', 'NIMBQ'].map((symbol, i) =>
      saidOf(
        now,
        trader.small,
        trader.id,
        trader.name,
        ['cheap', 'dear', 'rise', 'news', 'plan'][i],
        symbol,
        i % 2 === 0 ? 'buy' : 'sell',
        trader.small ? 3 + i * 4 : 300 + i * 100,
        '48.20',
        20 + i * 95,
      ),
    ),
    last_day: trader.small
      ? []
      : ['QUILO', 'MIRRW', 'ZEPHA', 'KORVI', 'NIMBQ', 'WYNDL', 'YARRO', 'TALLO']
          .map((symbol, n) => ({ symbol, quantity: 100 * (((n * 13 + seed) % 31) - 14) }))
          .filter((one) => one.quantity !== 0)
          .sort((a, b) => b.quantity - a.quantity),
  };
}

const kBank = (now) => ({
  rate: '3.25',
  before: '3.00',
  inflation: '2.41',
  unemployment: '4.52',
  next_time: at(now, 26 * kHour),
});

/** What the companies do beside their price. */
export const companiesOf = (now, listed) => ({
  v: 1,
  companies: listed
    .map(([symbol, , , , close], i) => ({
      symbol,
      earned: (Number(close) / 74).toFixed(2),
      expected: (Number(close) / 72).toFixed(2),
      sales: 4_120_000_000 / (i + 1),
      results_time: at(now, (3 + i * 7) * kHour),
      ...(i === 0 ? { dividend: { amount: '0.25', time: at(now, 32 * kHour) } } : {}),
      ...(i === 1 ? { split: { into: 4, from: 1, time: at(now, 40 * kHour) } } : {}),
      ...(i === 7 ? { last_day: at(now, 8 * kHour) } : {}),
      ...(i === 5 ? { is_new: true } : {}),
      borrow: { available: 2_210_400 - i * 260_000, borrowed: 310_000, rate_percent: '1.35' },
      lead: {
        id: 'halden-pryce',
        name: 'Halden Pryce',
        present_percent: '99.20',
        at_best_percent: '71.40',
        spread_percent: '0.08',
      },
    }))
    .sort((a, b) => a.symbol.localeCompare(b.symbol)),
});

const kRunners = [
  ['nanowick', 'Nanowick', false, 7.4, true, 300],
  ['halden-pryce', 'Halden Pryce', true, 9.8, false, 300],
  ['orrin-wake', 'Orrin & Wake', true, 12.1, true, 0],
  ['farrow-gale', 'Farrow Gale', false, 21.6, false, 0],
  ['trendrow-partners', 'Trendrow Partners', false, 74.2, false, 0],
];

/** The last races, of one symbol or of all. */
export const racesOf = (now, symbol, simulated) => ({
  v: 1,
  races: simulated
    ? ['QUILO', 'ZEPHA', 'NIMBQ'].map((other, i) => ({
        symbol: symbol ?? other,
        time: at(now, -(12 + i * 47) * 1000),
        side: i % 2 === 0 ? 'buy' : 'sell',
        price: '48.21',
        runners: kRunners
          .slice(0, 5 - i)
          .map(([trader, name, pulls, microseconds, won, quantity]) => ({
            trader,
            name,
            pulls,
            microseconds,
            won,
            quantity,
          })),
      }))
    : [],
});

/** The last hour, by the minute. */
export const speedOf = (now) => ({
  v: 1,
  minutes: Array.from({ length: 60 }, (_, i) => ({
    time: at(now, (i - 59) * 60_000),
    messages_per_second: Math.round(5200 + 1900 * Math.sin(i / 9) + 700 * some(i + 500)),
    ack_p50_us: Math.round(74 + 30 * some(i + 600)),
    ack_p99_us: Math.round(1900 + 900 * some(i + 700)),
    races: Math.round(14 + 12 * some(i + 800)),
  })),
});

export function newsOf(now, listed, simulated) {
  if (!simulated) {
    return { v: 1, headlines: [], calendar: [], days: [], records: [], bank: kBank(now) };
  }
  const best = (id, name, made, trades) => ({ id, name, made, trades });
  return {
    v: 1,
    headlines: headlinesOf(now),
    calendar: listed.slice(0, 7).map(([symbol, , , , close], i) => ({
      symbol,
      time: at(now, (i - 1.6) * 2.3 * kHour),
      expected: (Number(close) / 92).toFixed(2),
      ...(i < 2 ? { earned: ((Number(close) / 92) * (i === 0 ? 1.06 : 0.94)).toFixed(2) } : {}),
    })),
    days: [
      {
        time: at(now, -6.5 * kHour),
        trades: 13_204_410,
        dollars: 98_122_040_000,
        best: [
          best('halden-pryce', 'Halden Pryce', '20412.00', 294_105),
          best('farrow-gale', 'Farrow Gale', '18100.40', 3120),
          best('nanowick', 'Nanowick', '9120.00', 201_400),
        ],
        worst: [
          best('quickfall-trading', 'Quickfall Trading', '-31870.25', 594_690),
          best('cindervane-capital', 'Cindervane Capital', '-18240.00', 1330),
          best('trendrow-partners', 'Trendrow Partners', '-8655.70', 169_790),
        ],
        small_best: [
          best('small-001', 'dipqueen_dot', '420.10', 41),
          best('small-004', 'patient_pru', '118.00', 3),
        ],
        small_worst: [
          best('small-011', 'allin_ali', '-880.00', 62),
          best('small-003', 'papercut_pete', '-94.20', 18),
        ],
        up: [
          { symbol: 'NIMBQ', close: '24.02', change_percent: '3.62' },
          { symbol: 'YARRO', close: '16.25', change_percent: '3.50' },
        ],
        down: [
          { symbol: 'WYNDL', close: '9.31', change_percent: '-1.38' },
          { symbol: 'MIRRW', close: '111.85', change_percent: '-0.49' },
        ],
        largest: {
          trader: 'Stonemere Bank',
          symbol: 'ZEPHA',
          side: 'buy',
          quantity: 5000,
          dollars: 4_400_500,
        },
        headline: 'Zephara Aerospace earns more than expected',
        realism: [
          { id: 'tails', value: 38.2, low: 4, high: 200 },
          { id: 'memory', value: -0.06, low: -0.15, high: 0.2 },
          { id: 'nerves', value: 0.05, low: 0.02, high: 0.5 },
          { id: 'volume', value: 0.41, low: 0.15, high: 0.85 },
          { id: 'together', value: 0.06, low: 0.08, high: 0.8 },
          { id: 'edges', value: 2.8, low: 1.4, high: 6 },
          { id: 'giants', value: 0.79, low: 0.45, high: 0.97 },
        ],
      },
    ],
    records: [
      { record: 'busiest_second', value: '1204', before: '980', time: at(now, -40 * kHour) },
      { record: 'busiest_minute', value: '51200', before: '48010', time: at(now, -40 * kHour) },
      {
        record: 'largest_trade',
        value: '4400500.00',
        before: '2100000.00',
        time: at(now, -9 * kHour),
        trader: 'Stonemere Bank',
      },
      { record: 'highest_index', value: '1022.40', time: at(now, -30 * kHour) },
      {
        record: 'biggest_rise',
        value: '9.80',
        before: '7.10',
        time: at(now, -70 * kHour),
        symbol: 'QUILO',
      },
      { record: 'biggest_fall', value: '-11.20', time: at(now, -90 * kHour), symbol: 'MIRRW' },
    ],
    bank: kBank(now),
  };
}

export function moversOf(symbol, seconds, firms) {
  const side = (from, sign) =>
    firms.slice(from, from + 5).map(([trader, name], i) => {
      const much = Math.round(((210_000 / (i + 1)) * seconds) / 300);
      return {
        trader,
        name,
        small: false,
        bought: sign > 0 ? much : 0,
        sold: sign < 0 ? much : 0,
        trades: 40 - i * 7,
      };
    });
  return {
    v: 1,
    symbol,
    seconds,
    change_percent: '-0.49',
    buyers: side(0, 1),
    sellers: side(10, -1),
  };
}

export function exchangeHistoryOf(now, firms) {
  const days = 64;
  const kinds = [
    ...new Map(
      firms.map(([, , kind], i) => [kind, { kind, small: false, traders: 1, i }]),
    ).values(),
    ...(firms.length === 0
      ? []
      : kKinds.map(([kind], i) => ({ kind, small: true, traders: 10, i: i + 40 }))),
  ];
  return {
    v: 1,
    days: Array.from({ length: days + 1 }, (_, i) => ({
      time: at(now, (i - days) * 8 * kHour - 6.5 * kHour),
      trades: Math.round(13_000_000 + 2_400_000 * (some(i + 70) - 0.5)),
      with_people: Math.round(1500 * some(i + 90)),
      dollars: Math.round(96e9 + 14e9 * (some(i + 80) - 0.5)),
      index: (960 + 52 * (i / days) + 14 * Math.sin(i / 5)).toFixed(2),
    })),
    kinds: kinds.map(({ i, ...kind }) => ({
      ...kind,
      history: historyOf(now, (some(i + 300) - 0.45) * (kind.small ? 9000 : 2_000_000), i),
    })),
  };
}

export const accountHistoryOf = (now) => ({
  v: 1,
  worth: '114586.00',
  made: { day: '126.00', week: '-310.40', month: '2210.00', all: '14586.00' },
  history: historyOf(now, 14_586, 5),
});

export const storiesOf = () => ({
  v: 1,
  stories: [
    {
      id: 'big-order',
      kind: 'company',
      title: '{company} wins its largest order ever',
      detail: 'It will take three years to fill.',
      of_company: true,
    },
    {
      id: 'storm',
      kind: 'world',
      title: 'A storm closes the northern ports',
      detail: 'Ships wait outside for a week.',
      of_company: false,
    },
  ],
});
