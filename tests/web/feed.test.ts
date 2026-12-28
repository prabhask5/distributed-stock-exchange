// § Website: the worker's data layer. The exchange's messages go in; what the page is handed
// is where things stand, once, however many messages it took to get there.

import type {
  BookSnapshot,
  BookUpdate,
  ClientMessage,
  ServerMessage,
} from '../../web/packages/api/src';
import { Feed } from '../../web/app/src/data/feed';

function level(price: string, quantity: number, orders = 1) {
  return { price, quantity, orders };
}

function snapshot(
  seq: number,
  bids: [string, number][],
  asks: [string, number][],
  symbol = 'QUILO',
): BookSnapshot {
  return {
    type: 'book.snapshot',
    v: 1,
    symbol,
    seq,
    bids: bids.map(([price, quantity]) => level(price, quantity)),
    asks: asks.map(([price, quantity]) => level(price, quantity)),
  };
}

function update(
  seq: number,
  bids: [string, number][],
  asks: [string, number][],
  symbol = 'QUILO',
): BookUpdate {
  return { ...snapshot(seq, bids, asks, symbol), type: 'book.update' };
}

function connected(channels: string[] = ['book:QUILO:20']) {
  const sent: ClientMessage[] = [];
  const feed = new Feed((message) => sent.push(message));
  feed.want(channels);
  feed.opened();
  return { feed, sent };
}

describe('the feed', () => {
  it('asks for what is wanted when the connection opens, and only for what differs after', () => {
    const sent: ClientMessage[] = [];
    const feed = new Feed((message) => sent.push(message));
    feed.want(['book:QUILO:20', 'trades:QUILO']);
    expect(sent).toEqual([]);
    feed.opened();
    expect(sent).toMatchObject([
      { type: 'subscribe', v: 1, channels: ['book:QUILO:20', 'trades:QUILO'] },
    ]);

    sent.length = 0;
    feed.want(['trades:QUILO', 'stats:QUILO']);
    expect(sent).toMatchObject([
      { type: 'unsubscribe', channels: ['book:QUILO:20'] },
      { type: 'subscribe', channels: ['stats:QUILO'] },
    ]);
    sent.length = 0;
    feed.want(['trades:QUILO', 'stats:QUILO']);
    expect(sent).toEqual([]);
  });

  it('asks for everything again on a new connection', () => {
    const { feed, sent } = connected(['book:QUILO:20', 'account']);
    feed.closed();
    sent.length = 0;
    feed.opened();
    // The account apart: who it is can take the exchange longer, and the market does not wait.
    expect(sent).toMatchObject([
      { type: 'subscribe', channels: ['book:QUILO:20'] },
      { type: 'subscribe', channels: ['account'] },
    ]);
    // The connection is there when the exchange has said so: what is asked of its record from then
    // on leaves no gap to what it sends.
    feed.take();
    const [market, account] = sent.map((message) => (message as { id: string }).id);
    feed.message({ type: 'ack', v: 1, id: market ?? '' });
    expect(feed.take()).toEqual({ link: 'open' });
    feed.message({ type: 'ack', v: 1, id: account ?? '' });
    expect(feed.take()).toEqual({ accountFollowed: true });
  });

  it('is there at once when nothing is asked for, and when what is asked for is refused', () => {
    const idle = connected([]);
    expect(idle.feed.take()).toEqual({ link: 'open' });
    const { feed, sent } = connected(['book:NOPE:20']);
    expect(feed.take()).toBeUndefined();
    const { id } = sent[0] as { id: string };
    feed.message({ type: 'error', v: 1, id, code: 'unknown_channel', text: 'no such' });
    expect(feed.take()).toEqual({ link: 'open' });
  });

  it('keeps a book from its snapshot and updates: bids from the highest, asks from the lowest', () => {
    const { feed } = connected();
    feed.message(
      snapshot(
        7,
        [
          ['48.50', 300],
          ['48.60', 100],
        ],
        [
          ['48.80', 200],
          ['48.70', 500],
        ],
      ),
    );
    feed.message(update(8, [['48.60', 0]], [['48.65', 50]]));
    feed.message(update(9, [['48.55', 400]], [['48.70', 450]]));
    const frame = feed.take();
    expect(frame?.books).toEqual([
      {
        symbol: 'QUILO',
        bids: [level('48.55', 400), level('48.50', 300)],
        asks: [level('48.65', 50), level('48.70', 450), level('48.80', 200)],
      },
    ]);
    // Three messages, one frame; and nothing more until something changes.
    expect(feed.take()).toBeUndefined();
  });

  it('orders prices as numbers, not as text', () => {
    const { feed } = connected();
    feed.message(
      snapshot(
        1,
        [
          ['9.95', 1],
          ['10.05', 1],
          ['100.00', 1],
        ],
        [],
      ),
    );
    expect(feed.take()?.books?.[0]?.bids.map((one) => one.price)).toEqual([
      '100.00',
      '10.05',
      '9.95',
    ]);
  });

  it('drops an update it has had, and on a hole gives the book up and subscribes again', () => {
    const { feed, sent } = connected();
    feed.message(snapshot(7, [['48.50', 300]], []));
    feed.take();
    sent.length = 0;

    feed.message(update(7, [['48.50', 999]], []));
    expect(feed.take()).toBeUndefined();

    // 8 never came.
    feed.message(update(9, [['48.40', 100]], []));
    expect(sent).toMatchObject([
      { type: 'unsubscribe', channels: ['book:QUILO:20'] },
      { type: 'subscribe', channels: ['book:QUILO:20'] },
    ]);
    // Until the new snapshot, updates are of a book it does not have.
    feed.message(update(10, [['48.30', 100]], []));
    expect(feed.take()).toBeUndefined();
    feed.message(snapshot(10, [['48.30', 100]], []));
    feed.message(update(11, [['48.20', 5]], []));
    expect(feed.take()?.books?.[0]?.bids).toEqual([level('48.30', 100), level('48.20', 5)]);
  });

  it('forgets the book of a symbol that is no longer wanted', () => {
    const { feed } = connected();
    feed.message(snapshot(1, [['48.50', 300]], []));
    feed.take();
    feed.want(['book:ZEPHA:20']);
    feed.message(update(2, [['48.40', 1]], []));
    expect(feed.take()).toBeUndefined();
  });

  it('hands over every print and report, and only the last of what merely stands', () => {
    const { feed } = connected(['trades:QUILO', 'stats:QUILO', 'candles:QUILO:60']);
    const stats = (last: string): ServerMessage => ({
      type: 'stats',
      v: 1,
      symbol: 'QUILO',
      last,
      volume: 10,
      previous_close: '48.00',
      lower_band: '43.20',
      upper_band: '52.80',
    });
    const candle = (time: string, close: string): ServerMessage => ({
      type: 'candle',
      v: 1,
      symbol: 'QUILO',
      interval: 60,
      time,
      open: '48.00',
      high: '49.00',
      low: '47.00',
      close,
      volume: 10,
    });
    const trade = (id: string): ServerMessage => ({
      type: 'trade',
      v: 1,
      symbol: 'QUILO',
      trade_id: id,
      price: '48.60',
      quantity: 10,
      aggressor: 'buy',
      condition: 'regular',
      time: '2026-12-02T14:30:00.000000Z',
    });
    feed.take();
    for (const message of [
      trade('1'),
      stats('48.60'),
      candle('2026-12-02T14:30:00.000000Z', '48.60'),
      trade('2'),
      stats('48.70'),
      candle('2026-12-02T14:30:00.000000Z', '48.70'),
      candle('2026-12-02T14:31:00.000000Z', '48.75'),
    ]) {
      feed.message(message);
    }
    const frame = feed.take();
    expect(frame?.trades?.map((one) => one.trade_id)).toEqual(['1', '2']);
    expect(frame?.stats).toMatchObject([{ last: '48.70' }]);
    expect(frame?.candles?.map((one) => one.close)).toEqual(['48.70', '48.75']);
  });

  it("answers the page for its own requests and not for the feed's", () => {
    const { feed, sent } = connected();
    feed.take();
    expect(feed.request({ type: 'order.cancel', id: 'r1', order_id: '42' })).toBe(true);
    expect(sent.at(-1)).toEqual({ type: 'order.cancel', v: 1, id: 'r1', order_id: '42' });
    const own = sent.find((message) => message.type === 'subscribe')?.id ?? '';
    feed.message({ type: 'ack', v: 1, id: own });
    feed.message({ type: 'ack', v: 1, id: 'r1' });
    feed.message({ type: 'error', v: 1, id: 'r2', code: 'rate_limit', text: 'too many messages' });
    expect(feed.take()?.answers).toEqual([
      { id: 'r1' },
      {
        id: 'r2',
        error: { type: 'error', v: 1, id: 'r2', code: 'rate_limit', text: 'too many messages' },
      },
    ]);
  });

  it('sends nothing without a connection, and says so', () => {
    const sent: ClientMessage[] = [];
    const feed = new Feed((message) => sent.push(message));
    expect(feed.request({ type: 'order.cancel', id: 'r1', order_id: '42' })).toBe(false);
    feed.ping();
    expect(sent).toEqual([]);
    feed.opened();
    feed.ping();
    expect(sent).toMatchObject([{ type: 'ping', v: 1 }]);
  });

  it('says which gateway it is connected to, when that is another than before', () => {
    const { feed } = connected();
    feed.take();
    feed.message({ type: 'pong', v: 1, id: 'p1', gateway: 'gateway-2' });
    expect(feed.take()?.gateway).toBe('gateway-2');
    feed.message({ type: 'pong', v: 1, id: 'p2', gateway: 'gateway-2' });
    expect(feed.take()?.gateway).toBeUndefined();
    feed.closed();
    feed.opened();
    feed.message({ type: 'pong', v: 1, id: 'p3', gateway: 'gateway-3' });
    expect(feed.take()?.gateway).toBe('gateway-3');
  });

  it('moves the floor on by a second, and asks for it again when one is missing', () => {
    const { feed, sent } = connected(['floor:QUILO']);
    const at = (second: string) => `2026-12-02T14:30:${second}.000000Z`;
    const minutes = (last: number) => [...Array.from({ length: 299 }, () => 0), last];
    feed.message({
      type: 'floor.update',
      v: 1,
      symbol: 'QUILO',
      time: at('00'),
      sides: [],
    });
    feed.message({
      type: 'floor.snapshot',
      v: 1,
      symbol: 'QUILO',
      time: at('01'),
      prices: ['48.20'],
      sides: [
        { firm: 'halden-pryce', bought: minutes(5), sold: minutes(0), trades: minutes(1) },
        { bought: minutes(0), sold: minutes(0), trades: minutes(0) },
      ],
    });
    feed.message({
      type: 'floor.update',
      v: 1,
      symbol: 'QUILO',
      time: at('02'),
      price: '48.21',
      sides: [{ bought: 0, sold: 9, trades: 2 }],
    });
    const [floor] = feed.take()?.floors ?? [];
    expect(floor?.time).toBe(at('02'));
    expect(floor?.prices).toEqual(['48.20', '48.21']);
    expect(floor?.sides[0]?.bought).toHaveLength(300);
    expect(floor?.sides[0]?.bought.slice(-2)).toEqual([5, 0]);
    expect(floor?.sides[1]?.sold.slice(-2)).toEqual([0, 9]);
    // The same second again changes nothing.
    feed.message({ type: 'floor.update', v: 1, symbol: 'QUILO', time: at('02'), sides: [] });
    expect(feed.take()).toBeUndefined();
    sent.length = 0;
    feed.message({ type: 'floor.update', v: 1, symbol: 'QUILO', time: at('05'), sides: [] });
    expect(sent.map((message) => message.type)).toEqual(['unsubscribe', 'subscribe']);
  });

  it('passes a kick on', () => {
    const { feed } = connected();
    feed.take();
    feed.message({ type: 'kick', v: 1, reason: 'signed_in_elsewhere' });
    expect(feed.take()).toEqual({ kick: 'signed_in_elsewhere' });
  });
});
