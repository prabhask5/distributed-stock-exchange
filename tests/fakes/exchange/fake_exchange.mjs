// A stand-in for the gateway, for the browser tests of the terminal (spec 14): it serves
// the built terminal with the gateway's headers and speaks the public API (spec 08) over
// HTTP and a WebSocket, with a market that is always the same. A test tells it what else
// to say (`POST /__fake/say`) and asks what it heard (`GET /__fake/heard`).
//
// It says what its author believes the gateway says. What the gateway does say is tested
// against the gateway (tests/fix); the examples of the contract hold both to one shape.
//
//   node fake_exchange.mjs <directory of the built terminal> [port]
//
// Prints `listening on <port>` when it is.

import { Buffer } from 'node:buffer';
import { createHash } from 'node:crypto';
import { readFileSync, existsSync, statSync } from 'node:fs';
import { createServer } from 'node:http';
import { extname, join, normalize } from 'node:path';
import process from 'node:process';
import { clearInterval, setInterval } from 'node:timers';
import { URL } from 'node:url';

/** The moment the fake market stands at: tests freeze the page's clock here. */
export const kNow = '2026-12-02T14:30:00.000000Z';

const kPolicy =
  "default-src 'self'; script-src 'self'; style-src 'self'; " +
  "img-src 'self' data: https://avatars.githubusercontent.com; connect-src 'self'; " +
  "base-uri 'none'; form-action 'self'; frame-ancestors 'none'";
const kEverywhere = {
  'X-Content-Type-Options': 'nosniff',
  'Referrer-Policy': 'no-referrer',
  'Strict-Transport-Security': 'max-age=31536000; includeSubDomains',
};
const kTypes = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript',
  '.css': 'text/css',
  '.woff2': 'font/woff2',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
};

const kTicks = [
  { from: '0.00', tick: '0.0001' },
  { from: '1.00', tick: '0.01' },
];

/** symbol, company, market, sector, previous close, last */
const kListed = [
  ['QUILO', 'Quillon Logistics', 'main', 'Industrials', '48.20', '48.62'],
  ['MIRRW', 'Mirrowfield Bank', 'main', 'Financials', '112.40', '111.85'],
  ['ZEPHA', 'Zephara Aerospace', 'main', 'Industrials', '872.50', '880.10'],
  ['KORVI', 'Korvina Pharma', 'main', 'Health Care', '64.05', '64.05'],
  ['NIMBQ', 'Nimbiq Cloud', 'growth', 'Technology', '23.18', '24.02'],
  ['WYNDL', 'Wyndlow Software', 'growth', 'Technology', '9.44', '9.31'],
  ['YARRO', 'Yarrowgate Games', 'growth', 'Communication Services', '15.70', '16.25'],
  ['TALLO', 'Tallowmere Mining', 'micro', 'Materials', '2.1035', '2.0980'],
];

const kMarkets = [
  { name: 'main', phase: 'continuous', until: '2026-12-02T21:00:00.000000Z' },
  { name: 'growth', phase: 'continuous', until: '2026-12-02T21:00:00.000000Z' },
  { name: 'micro', phase: 'closed' },
];

function cents(value) {
  return Math.round(Number(value) * 100);
}

function instrument([symbol, name, market, sector, close, last]) {
  return {
    symbol,
    name,
    market,
    sector,
    round_lot: 100,
    ticks: kTicks,
    phase: kMarkets.find((one) => one.name === market).phase,
    reference_price: close,
    lower_band: (Number(close) * 0.9).toFixed(2),
    upper_band: (Number(close) * 1.1).toFixed(2),
    previous_close: close,
    last,
  };
}

function statsOf([symbol, , , , close, last]) {
  const high = Math.max(Number(close), Number(last)) * 1.004;
  const low = Math.min(Number(close), Number(last)) * 0.995;
  return {
    type: 'stats',
    v: 1,
    symbol,
    open: close,
    high: high.toFixed(2),
    low: low.toFixed(2),
    last,
    previous_close: close,
    lower_band: (Number(close) * 0.9).toFixed(2),
    upper_band: (Number(close) * 1.1).toFixed(2),
    volume: 1000 * (symbol.charCodeAt(0) + symbol.charCodeAt(1)),
  };
}

/** A book around the last price: ten levels a side, deeper away from the touch. */
function bookOf([symbol, , , , , last]) {
  const mid = cents(last);
  const side = (sign) =>
    Array.from({ length: 10 }, (_, i) => ({
      price: ((mid + sign * (i + 1) * (mid > 10000 ? 10 : 1)) / 100).toFixed(2),
      quantity: 100 * (2 + ((i * 7 + symbol.length) % 9) + i),
      orders: 1 + ((i * 3 + symbol.charCodeAt(0)) % 5),
    }));
  return { type: 'book.snapshot', v: 1, symbol, seq: 40, bids: side(-1), asks: side(1) };
}

/** Sixty candles of a minute ending at `kNow`, newest first, that end at the last price. */
function candlesOf([symbol, , , , close, last], interval) {
  const end = Date.parse(kNow);
  const from = Number(close);
  const to = Number(last);
  const candles = [];
  for (let i = 0; i < 60; i += 1) {
    const at = (i) =>
      from + ((to - from) * i) / 60 + Math.sin(i * 1.3 + symbol.length) * from * 0.002;
    const open = at(59 - i);
    const shut = i === 0 ? to : at(60 - i);
    candles.push({
      time: new Date(end - (i + 1) * interval * 1000).toISOString().replace('Z', '000Z'),
      open: open.toFixed(2),
      high: (Math.max(open, shut) * 1.001).toFixed(2),
      low: (Math.min(open, shut) * 0.999).toFixed(2),
      close: shut.toFixed(2),
      volume: 400 + ((i * 37) % 900),
    });
  }
  return { v: 1, symbol, interval, candles };
}

function tapeOf([symbol, , , , , last]) {
  const end = Date.parse(kNow);
  return Array.from({ length: 12 }, (_, i) => ({
    type: 'trade',
    v: 1,
    symbol,
    trade_id: String(900 - i),
    price: ((cents(last) - ((i * 3) % 5) + 2) / 100).toFixed(2),
    quantity: 100 * (1 + ((i * 5) % 7)),
    aggressor: i % 3 === 0 ? 'sell' : 'buy',
    condition: 'regular',
    time: new Date(end - (i + 1) * 4000).toISOString().replace('Z', '000Z'),
  })).reverse();
}

/** A credential as the API shows it: without which list it is in. */
function withoutKind(made) {
  const shown = { ...made };
  delete shown.kind;
  return shown;
}

/** An order as `GET /orders` has it: the report without what says it is a message. */
function withoutType(report) {
  const order = { ...report };
  delete order.type;
  return order;
}

// --- the WebSocket, as much of RFC 6455 as a browser and this need ---------------------

function frame(text) {
  const payload = Buffer.from(text);
  const head =
    payload.length < 126
      ? Buffer.from([0x81, payload.length])
      : payload.length < 65536
        ? Buffer.from([0x81, 126, payload.length >> 8, payload.length & 0xff])
        : Buffer.concat([
            Buffer.from([0x81, 127]),
            Buffer.from(new BigUint64Array([BigInt(payload.length)]).buffer).reverse(),
          ]);
  return Buffer.concat([head, payload]);
}

/** Calls `onText` for each text message in what a client sends; `onClose` for a close. */
function reader(onText, onClose) {
  let buffered = Buffer.alloc(0);
  return (chunk) => {
    buffered = Buffer.concat([buffered, chunk]);
    for (;;) {
      if (buffered.length < 2) {
        return;
      }
      const opcode = buffered[0] & 0x0f;
      let length = buffered[1] & 0x7f;
      let at = 2;
      if (length === 126) {
        if (buffered.length < 4) {
          return;
        }
        length = buffered.readUInt16BE(2);
        at = 4;
      } else if (length === 127) {
        if (buffered.length < 10) {
          return;
        }
        length = Number(buffered.readBigUInt64BE(2));
        at = 10;
      }
      if (buffered.length < at + 4 + length) {
        return;
      }
      const mask = buffered.subarray(at, at + 4);
      const payload = Buffer.from(buffered.subarray(at + 4, at + 4 + length));
      for (let i = 0; i < payload.length; i += 1) {
        payload[i] ^= mask[i % 4];
      }
      buffered = buffered.subarray(at + 4 + length);
      if (opcode === 0x1) {
        onText(payload.toString());
      } else if (opcode === 0x8) {
        onClose();
      }
    }
  };
}

// --- the exchange -------------------------------------------------------------------------

export function start(directory, port = 0) {
  const heard = [];
  const connections = new Set();
  const open = new Map();
  /** Every order there has been, by its id, as its last report left it. */
  const every = new Map();
  let nextOrder = 7000;
  let account = {
    v: 1,
    account: { id: '1000007', name: 'swift-otter-4821', kind: 'guest' },
    cash: '100000.00',
    positions: [{ symbol: 'QUILO', quantity: 300, reserved: 0, average_cost: '48.10' }],
    self_trade: 'cancel_newest',
  };
  /** Whether a guest is made when asked: a test turns it off to see the failure. */
  let guests = true;
  /** Whether the exchange offers sign-in with GitHub. */
  let github = false;
  /** The account's credentials, of both kinds. */
  const credentials = [];
  let nextCredential = 40;
  /** Every execution report of the account, oldest first: one fill from before the test. */
  const reports = [
    {
      type: 'exec',
      v: 1,
      exec_type: 'trade',
      exec_id: 'E1-6990',
      order_id: '6990',
      symbol: 'QUILO',
      side: 'buy',
      order_type: 'limit',
      time_in_force: 'day',
      quantity: 300,
      price: '48.10',
      last_price: '48.10',
      last_quantity: 300,
      leaves: 0,
      filled: 300,
      status: 'filled',
      trade_id: '880',
      time: '2026-12-02T14:02:11.000000Z',
    },
  ];
  /** Reports go to every connection that follows the account, and into the history. */
  const tell = (message) => {
    if (message.type === 'exec') {
      reports.push(message);
    }
    for (const connection of connections) {
      if (connection.follows(message)) {
        connection.send(message);
      }
    }
  };

  const accountMessage = () => {
    const reserved = [...open.values()]
      .filter((order) => order.side === 'buy')
      .reduce((sum, order) => sum + Number(order.price) * order.leaves, 0);
    return {
      type: 'account',
      v: 1,
      cash: account.cash,
      buying_power: (Number(account.cash) - reserved).toFixed(2),
      positions: account.positions,
    };
  };

  function json(response, status, body, headers = {}) {
    response.writeHead(status, { ...kEverywhere, 'Content-Type': 'application/json', ...headers });
    response.end(JSON.stringify(body));
  }

  function readBody(request, then) {
    let body = '';
    request.on('data', (chunk) => (body += chunk));
    request.on('end', () => then(body === '' ? {} : JSON.parse(body)));
  }

  function signedIn(request) {
    return (request.headers.cookie ?? '').includes('dse_session=');
  }

  function api(request, response, url) {
    const path = url.pathname.slice('/api/v1'.length);
    const listed = kListed.map(instrument);
    if (path === '/markets') {
      return json(response, 200, {
        v: 1,
        markets: kMarkets.map((market) => ({
          name: market.name,
          phase: market.phase,
          instruments: listed.filter((one) => one.market === market.name).length,
        })),
      });
    }
    if (path === '/instruments') {
      return json(response, 200, { v: 1, instruments: listed });
    }
    if (path === '/config') {
      return json(response, 200, {
        v: 1,
        github,
        fix_comp_id: 'DSE',
        fix_address: 'fix.exchange.example.com:443',
        fix_tls: true,
      });
    }
    if (path === '/topology') {
      const node = (kind, name, extra) => ({
        kind,
        name,
        health: 'ok',
        messages_per_second: 0,
        ...extra,
      });
      return json(response, 200, {
        v: 1,
        nodes: [
          node('gateway', 'gateway-1', {
            self: true,
            fix_sessions: 3,
            web_connections: 41,
            messages_per_second: 1250,
          }),
          node('gateway', 'gateway-2', {
            fix_sessions: 0,
            web_connections: 12,
            messages_per_second: 310,
          }),
          node('engine', 'engine-a', { markets: ['main', 'growth'], messages_per_second: 2210 }),
          node('engine', 'engine-b', {
            markets: ['micro'],
            health: 'degraded: journal behind',
            messages_per_second: 18,
          }),
          node('data-service', 'data-service', { messages_per_second: 640 }),
        ],
      });
    }
    if (path.startsWith('/credentials/')) {
      const kind = path.slice('/credentials/'.length);
      if (!signedIn(request) || (kind !== 'fix' && kind !== 'tokens')) {
        return json(response, 401, { v: 1, type: 'error', error: 'not signed in' });
      }
      if (request.method === 'GET') {
        return json(response, 200, {
          v: 1,
          credentials: credentials.filter((one) => one.kind === kind).map(withoutKind),
        });
      }
      if (request.method === 'DELETE') {
        const at = credentials.findIndex(
          (one) => one.kind === kind && one.id === url.searchParams.get('id'),
        );
        if (at < 0) {
          return json(response, 404, { v: 1, type: 'error', error: 'not found' });
        }
        credentials.splice(at, 1);
        return json(response, 200, { v: 1 });
      }
      return readBody(request, (said) => {
        const id = String((nextCredential += 1));
        const made = {
          kind,
          id,
          name: kind === 'fix' ? `DSE-FAKE${id.padStart(6, '0')}` : `dse_FAKE${id}`,
          label: said.label ?? '',
          created: '2026-12-02T14:30:00.000000Z',
          ...(kind === 'fix'
            ? { cancel_on_disconnect: said.cancel_on_disconnect ?? true }
            : { scope: said.scope ?? 'trade' }),
        };
        credentials.push(made);
        json(response, 201, {
          v: 1,
          credential: withoutKind(made),
          secret:
            kind === 'fix'
              ? 'FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK'
              : `${made.name}FAKEFAKEFAKEFAKE`,
        });
      });
    }
    if (path === '/leaderboard') {
      const rows = [
        {
          rank: 1,
          name: 'octo-fake',
          kind: 'github',
          equity: '131250.00',
          return_percent: '31.25',
        },
        {
          rank: 2,
          name: 'brisk-heron-1203',
          kind: 'guest',
          equity: '118400.50',
          return_percent: '18.40',
        },
        {
          rank: 3,
          name: 'calm-lynx-0042',
          kind: 'guest',
          equity: '102010.00',
          return_percent: '2.01',
        },
        {
          rank: 4,
          name: 'grey-wolf-7781',
          kind: 'guest',
          equity: '96930.00',
          return_percent: '-3.07',
        },
      ];
      const own = {
        rank: 17,
        name: account.account.name,
        kind: account.account.kind,
        equity: '100126.00',
        return_percent: '0.13',
      };
      return json(response, 200, {
        v: 1,
        period: url.searchParams.get('period') ?? 'day',
        rows,
        accounts: 212,
        computed_at: '2026-12-02T14:29:50.000000Z',
        ...(signedIn(request) ? { own } : {}),
      });
    }
    if (path === '/executions') {
      if (!signedIn(request)) {
        return json(response, 401, { v: 1, type: 'error', error: 'not signed in' });
      }
      const newest = [...reports].reverse().map(withoutType);
      const from = Number(url.searchParams.get('before') ?? 0);
      const page = newest.slice(from, from + 20);
      return json(response, 200, {
        v: 1,
        executions: page,
        ...(from + 20 < newest.length ? { next: String(from + 20) } : {}),
      });
    }
    if (path === '/account/reset' && request.method === 'POST') {
      for (const resting of [...open.values()]) {
        open.delete(resting.order_id);
        const report = {
          ...resting,
          exec_type: 'canceled',
          exec_id: `E1-${(nextOrder += 1)}`,
          status: 'canceled',
          leaves: 0,
        };
        every.set(resting.order_id, report);
        tell(report);
      }
      account = { ...account, cash: '100000.00', positions: [] };
      tell(accountMessage());
      return json(response, 200, account);
    }
    if (path === '/account/settings' && request.method === 'PATCH') {
      return readBody(request, (said) => {
        account = { ...account, self_trade: said.self_trade };
        json(response, 200, account);
      });
    }
    if (path === '/auth/merge' && request.method === 'POST') {
      return readBody(request, (said) => {
        account = {
          ...account,
          account: { id: '1000001', name: 'octo-fake', kind: 'github' },
          cash:
            said.keep === 'github'
              ? '131250.00'
              : said.keep === 'guest'
                ? account.cash
                : '231250.00',
        };
        json(response, 200, account, { 'Set-Cookie': 'dse_guest=; Path=/; Max-Age=0' });
      });
    }
    if (path === '/auth/logout' && request.method === 'POST') {
      return json(
        response,
        200,
        {},
        { 'Set-Cookie': 'dse_session=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0' },
      );
    }
    if (path === '/candles') {
      const row = kListed.find((one) => one[0] === url.searchParams.get('symbol'));
      return row === undefined
        ? json(response, 404, { v: 1, type: 'error', error: 'not found' })
        : json(response, 200, candlesOf(row, Number(url.searchParams.get('interval') ?? 60)));
    }
    if (path === '/account') {
      return signedIn(request)
        ? json(response, 200, account)
        : json(response, 401, { v: 1, type: 'error', error: 'not signed in' });
    }
    if (path === '/orders') {
      if (!signedIn(request)) {
        return json(response, 401, { v: 1, type: 'error', error: 'not signed in' });
      }
      const which = url.searchParams.get('status') === 'all' ? every : open;
      return json(response, 200, { v: 1, orders: [...which.values()].reverse().map(withoutType) });
    }
    if (path === '/auth/guest' && request.method === 'POST') {
      if (!guests) {
        return json(response, 503, { v: 1, type: 'error', error: 'exchange busy' });
      }
      return json(response, 200, account, {
        'Set-Cookie':
          'dse_session=dse_FAKEFAKEFAKE.FAKE; Path=/; HttpOnly; SameSite=Lax; Max-Age=7776000',
      });
    }
    return json(response, 404, { v: 1, type: 'error', error: 'not found' });
  }

  function file(response, pathname) {
    const wanted = normalize(join(directory, pathname));
    const found = wanted.startsWith(directory) && existsSync(wanted) && statSync(wanted).isFile();
    // A path that is no file is a page of the terminal.
    const path = found ? wanted : join(directory, 'index.html');
    response.writeHead(200, {
      ...kEverywhere,
      'Content-Security-Policy': kPolicy,
      'Content-Type': kTypes[extname(path)] ?? 'application/octet-stream',
      'Cache-Control': pathname.startsWith('/assets/')
        ? 'public, max-age=31536000, immutable'
        : 'no-cache',
    });
    response.end(readFileSync(path));
  }

  function control(request, response, url) {
    let body = '';
    request.on('data', (chunk) => (body += chunk));
    request.on('end', () => {
      if (url.pathname === '/__fake/heard') {
        return json(response, 200, heard);
      }
      const said = body === '' ? {} : JSON.parse(body);
      if (url.pathname === '/__fake/say') {
        // Each message to every connection that follows its channel (or to all, for `kick`).
        for (const message of said.messages) {
          for (const connection of connections) {
            if (connection.follows(message)) {
              connection.send(message);
            }
          }
        }
      } else if (url.pathname === '/__fake/set') {
        guests = said.guests ?? guests;
        github = said.github ?? github;
        account = said.account ?? account;
      } else if (url.pathname === '/__fake/stream') {
        // A busy book: `rate` updates a second of one symbol for `seconds`, each moving a few
        // levels on both sides, numbered on from the snapshot (40), and a print every tenth.
        const row = kListed.find((one) => one[0] === said.symbol);
        const mid = cents(row[5]);
        let seq = 40;
        let sent = 0;
        const total = said.rate * said.seconds;
        const level = (offset, step) => ({
          price: ((mid + offset) / 100).toFixed(2),
          quantity: 100 * (1 + ((step * 7 + offset * 3) % 40)),
          orders: 1 + ((step + offset) % 6),
        });
        const every = setInterval(() => {
          for (let i = 0; i < said.rate / 100 && sent < total; i += 1, sent += 1) {
            seq += 1;
            tell({
              type: 'book.update',
              v: 1,
              symbol: said.symbol,
              seq,
              bids: [level(-1 - (sent % 10), sent), level(-1 - ((sent + 3) % 10), sent)],
              asks: [level(1 + (sent % 10), sent), level(1 + ((sent + 5) % 10), sent)],
            });
            if (sent % 10 === 0) {
              tell({
                type: 'trade',
                v: 1,
                symbol: said.symbol,
                trade_id: String(1000 + sent),
                price: (mid / 100).toFixed(2),
                quantity: 100,
                aggressor: sent % 20 === 0 ? 'buy' : 'sell',
                condition: 'regular',
                time: kNow,
              });
            }
          }
          if (sent >= total) {
            clearInterval(every);
          }
        }, 10);
      } else if (url.pathname === '/__fake/drop') {
        for (const connection of connections) {
          connection.socket.destroy();
        }
      }
      return json(response, 200, {});
    });
  }

  function channelOf(message) {
    switch (message.type) {
      case 'book.snapshot':
      case 'book.update':
        return `book:${message.symbol}`;
      case 'trade':
        return `trades:${message.symbol}`;
      case 'stats':
      case 'imbalance':
        return `stats:${message.symbol}`;
      case 'candle':
        return `candles:${message.symbol}:${message.interval}`;
      case 'phase':
        return `market:${message.market}`;
      case 'exec':
      case 'account':
        return 'account';
      default:
        return undefined;
    }
  }

  function connect(request, socket) {
    const accept = createHash('sha1')
      .update(`${request.headers['sec-websocket-key']}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
      .digest('base64');
    socket.write(
      `HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`,
    );
    const mine = signedIn(request);
    const channels = new Set();
    const connection = {
      socket,
      send: (message) => socket.write(frame(JSON.stringify(message))),
      follows: (message) => {
        const channel = channelOf(message);
        return (
          channel === undefined ||
          [...channels].some((one) => one === channel || one.startsWith(`${channel}:`))
        );
      },
    };
    connections.add(connection);
    const { send } = connection;
    const everyone = tell;

    function subscribe(channel) {
      const [kind, of] = channel.split(':');
      const row = kListed.find((one) => one[0] === of);
      channels.add(channel);
      if (kind === 'book' && row !== undefined) {
        send(bookOf(row));
      } else if (kind === 'stats' && row !== undefined) {
        send(statsOf(row));
      } else if (kind === 'trades' && row !== undefined) {
        tapeOf(row).forEach(send);
      } else if (kind === 'market') {
        const market = kMarkets.find((one) => one.name === of);
        if (market !== undefined) {
          send({
            type: 'phase',
            v: 1,
            market: market.name,
            phase: market.phase,
            ...(market.until === undefined ? {} : { until: market.until }),
          });
        }
      } else if (kind === 'account') {
        send(accountMessage());
      }
    }

    function order(message) {
      const base = {
        type: 'exec',
        v: 1,
        symbol: message.symbol,
        side: message.side,
        order_type: message.order_type,
        time_in_force: message.time_in_force,
        quantity: message.quantity,
        client_id: message.client_id ?? message.id,
        time: kNow,
      };
      if (message.quantity % 100 !== 0) {
        every.set(`refused-${nextOrder + 1}`, {
          ...base,
          status: 'rejected',
          exec_type: 'rejected',
          exec_id: `E1-${nextOrder + 1}`,
          leaves: 0,
          filled: 0,
        });
        return send({
          ...base,
          exec_type: 'rejected',
          exec_id: `E1-${(nextOrder += 1)}`,
          status: 'rejected',
          leaves: 0,
          filled: 0,
          reason: 'invalid_quantity',
          text: 'quantity must be a multiple of the round lot',
        });
      }
      const id = String((nextOrder += 1));
      const resting = {
        ...base,
        exec_type: 'accepted',
        exec_id: `E1-${id}`,
        order_id: id,
        status: 'open',
        leaves: message.quantity,
        filled: 0,
        ...(message.price === undefined ? {} : { price: message.price }),
      };
      if (message.stop_price !== undefined) {
        resting.stop_price = message.stop_price;
      }
      open.set(id, resting);
      every.set(id, resting);
      everyone(resting);
      everyone(accountMessage());
    }

    function cancelled(resting) {
      const report = {
        ...resting,
        exec_type: 'canceled',
        exec_id: `E1-${(nextOrder += 1)}`,
        status: 'canceled',
        leaves: 0,
      };
      open.delete(resting.order_id);
      every.set(resting.order_id, report);
      everyone(report);
    }

    socket.on(
      'data',
      reader(
        (text) => {
          const message = JSON.parse(text);
          heard.push(message);
          if (message.type === 'ping') {
            return send({ type: 'pong', v: 1, id: message.id });
          }
          if (message.type === 'subscribe' && message.channels.includes('account') && !mine) {
            return send({
              type: 'error',
              v: 1,
              id: message.id,
              code: 'not_signed_in',
              text: 'not signed in',
            });
          }
          if (message.type.startsWith('order.') && !mine) {
            return send({
              type: 'error',
              v: 1,
              id: message.id,
              code: 'not_signed_in',
              text: 'not signed in',
            });
          }
          send({ type: 'ack', v: 1, id: message.id });
          if (message.type === 'subscribe') {
            message.channels.forEach(subscribe);
          } else if (message.type === 'unsubscribe') {
            message.channels.forEach((channel) => channels.delete(channel));
          } else if (message.type === 'order.new') {
            order(message);
          } else if (message.type === 'order.cancel') {
            const resting = open.get(message.order_id);
            if (resting !== undefined) {
              cancelled(resting);
              everyone(accountMessage());
            }
          } else if (message.type === 'order.replace') {
            const resting = open.get(message.order_id);
            if (resting !== undefined) {
              const replaced = {
                ...resting,
                exec_type: 'replaced',
                exec_id: `E1-${(nextOrder += 1)}`,
                quantity: message.quantity,
                leaves: message.quantity,
                ...(message.price === undefined ? {} : { price: message.price }),
              };
              open.set(resting.order_id, replaced);
              every.set(resting.order_id, replaced);
              everyone(replaced);
              everyone(accountMessage());
            }
          } else if (message.type === 'order.mass_cancel') {
            const gone = [...open.values()].filter(
              (order) => message.symbol === undefined || order.symbol === message.symbol,
            );
            gone.forEach(cancelled);
            everyone(accountMessage());
          }
        },
        () => socket.end(),
      ),
    );
    socket.on('close', () => connections.delete(connection));
    socket.on('error', () => connections.delete(connection));
  }

  const server = createServer((request, response) => {
    const url = new URL(request.url, 'http://fake');
    if (url.pathname.startsWith('/__fake/')) {
      control(request, response, url);
    } else if (url.pathname.startsWith('/api/v1/')) {
      api(request, response, url);
    } else {
      file(response, url.pathname);
    }
  });
  server.on('upgrade', (request, socket) => {
    if (new URL(request.url, 'http://fake').pathname === '/api/v1/ws') {
      connect(request, socket);
    } else {
      socket.destroy();
    }
  });
  return new Promise((resolve) => {
    server.listen(port, '127.0.0.1', () =>
      resolve({
        port: server.address().port,
        stop: () =>
          new Promise((done) => {
            for (const connection of connections) {
              connection.socket.destroy();
            }
            server.close(done);
            server.closeAllConnections();
          }),
      }),
    );
  });
}

if (process.argv[1] === new URL(import.meta.url).pathname) {
  const exchange = await start(process.argv[2], Number(process.argv[3] ?? 0));
  process.stdout.write(`listening on ${exchange.port}\n`);
}
