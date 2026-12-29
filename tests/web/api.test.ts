import {
  clientExamples,
  conforms,
  conformsTo,
  httpExamples,
  serverExamples,
} from '../../web/packages/api/src/index';
import type { ClientMessage, ServerMessage } from '../../web/packages/api/src/index';
import httpContract from '../contract/http-examples.json';
import examples from '../contract/ws-examples.json';

// The contract between the gateway and its clients (§ Web API). The gateway's own structs are
// what the schema and the types are generated from; the examples are held to the structs by
// the gateway's tests, to the types by the compiler (examples.ts says `satisfies`), and here
// to the schema.

describe('the WebSocket contract', () => {
  it('has an example of every type of message, and each conforms', () => {
    const clientTypes: ClientMessage['type'][] = [
      'subscribe',
      'unsubscribe',
      'order.new',
      'order.cancel',
      'order.replace',
      'order.mass_cancel',
      'ping',
    ];
    const serverTypes: ServerMessage['type'][] = [
      'ack',
      'error',
      'pong',
      'book.snapshot',
      'book.update',
      'trade',
      'stats',
      'candle',
      'phase',
      'imbalance',
      'exec',
      'account',
      'kick',
      'floor.snapshot',
      'floor.update',
      'floor.news',
      'world.snapshot',
      'world.update',
      'world.headline',
      'world.trades',
    ];
    expect(new Set(clientExamples.map((message) => message.type))).toEqual(new Set(clientTypes));
    expect(new Set(serverExamples.map((message) => message.type))).toEqual(new Set(serverTypes));
    for (const message of clientExamples) {
      expect(conforms('client', message), JSON.stringify(message)).toBe(true);
    }
    for (const message of serverExamples) {
      expect(conforms('server', message), JSON.stringify(message)).toBe(true);
    }
  });

  it('is the same examples the gateway is tested with', () => {
    expect(clientExamples).toEqual(examples.client);
    expect(serverExamples).toEqual(examples.server);
  });

  it('does not take a message of the other direction, of no type, or of a type there is not', () => {
    expect(conforms('client', { type: 'ack', v: 1, id: 'x' })).toBe(false);
    expect(conforms('server', { type: 'ping', v: 1, id: 'x' })).toBe(false);
    expect(conforms('client', { v: 1, id: 'x' })).toBe(false);
    expect(conforms('client', { type: 'order.amend', v: 1, id: 'x' })).toBe(false);
    expect(conforms('client', 'ping')).toBe(false);
    expect(conforms('client', null)).toBe(false);
  });

  it('does not take a member of the wrong kind, or a message without one it must have', () => {
    const order = clientExamples.find((message) => message.type === 'order.new');
    expect(order).toBeDefined();
    expect(conforms('client', order)).toBe(true);
    expect(conforms('client', { ...order, quantity: '300' })).toBe(false);
    expect(conforms('client', { ...order, quantity: 1.5 })).toBe(false);
    expect(conforms('client', { ...order, side: 'hold' })).toBe(false);
    expect(conforms('client', { ...order, price: 48.25 })).toBe(false);
    expect(conforms('client', { ...order, symbol: undefined })).toBe(false);
    const without: Record<string, unknown> = { ...order };
    delete without['symbol'];
    expect(conforms('client', without)).toBe(false);
    // What may be left out may be; what the contract does not have is passed over.
    const market: Record<string, unknown> = { ...order };
    delete market['price'];
    expect(conforms('client', market)).toBe(true);
    expect(conforms('client', { ...order, note: 'mine' })).toBe(true);
    const book = serverExamples.find((message) => message.type === 'book.snapshot');
    expect(conforms('server', { ...book, bids: [{ price: '48.20', quantity: 300 }] })).toBe(false);
  });
});

describe('the HTTP contract', () => {
  it('has a body of every endpoint, the same the gateway is tested with, and each conforms', () => {
    expect(httpExamples.Markets).toEqual(httpContract.Markets.body);
    expect(httpExamples.Instruments).toEqual(httpContract.Instruments.body);
    expect(conformsTo('Markets', httpExamples.Markets)).toBe(true);
    expect(conformsTo('Instruments', httpExamples.Instruments)).toBe(true);
    expect(httpExamples.AccountView).toEqual(httpContract.AccountView.body);
    expect(conformsTo('AccountView', httpExamples.AccountView)).toBe(true);
    for (const name of [
      'Candles',
      'Trades',
      'Leaderboard',
      'Orders',
      'Executions',
      'Credentials',
      'NewCredential',
      'SiteConfig',
      'Topology',
    ] as const) {
      expect(httpExamples[name]).toEqual(httpContract[name].body);
      expect(conformsTo(name, httpExamples[name])).toBe(true);
    }
    expect(conformsTo('Candles', { ...httpExamples.Candles, interval: '60' })).toBe(false);
    expect(
      conformsTo('AccountView', { ...httpExamples.AccountView, account: { id: 1000007 } }),
    ).toBe(false);
  });

  it('does not take a body with a member of the wrong kind or without one it must have', () => {
    expect(conformsTo('Markets', { v: 1 })).toBe(false);
    expect(
      conformsTo('Markets', { v: 1, markets: [{ name: 'main', phase: 'open', instruments: 1 }] }),
    ).toBe(false);
    const [first] = httpExamples.Instruments.instruments;
    expect(conformsTo('Instruments', { v: 1, instruments: [{ ...first, round_lot: '100' }] })).toBe(
      false,
    );
    // The bands may be left out; the symbol may not.
    const bare: Record<string, unknown> = { ...first };
    delete bare['upper_band'];
    expect(conformsTo('Instruments', { v: 1, instruments: [bare] })).toBe(true);
    delete bare['symbol'];
    expect(conformsTo('Instruments', { v: 1, instruments: [bare] })).toBe(false);
  });
});
