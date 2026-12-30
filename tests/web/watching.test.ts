// § Website: what the pictures of the market are made of: the book over time, an order's place in
// the queue at its price, and a race in slow motion.

import { extent, kKeptMs, light, look, looksAt } from '../../web/app/src/screens/trade/depth';
import { placeOf } from '../../web/app/src/screens/trade/queue';
import { along, outcome } from '../../web/app/src/screens/world/race';

const level = (price: string, quantity: number) => ({ price, quantity, orders: 1 });
const book = (symbol: string, bid: string, ask: string) => ({
  symbol,
  bids: [level(bid, 100)],
  asks: [level(ask, 900)],
});

describe('the book over time', () => {
  it('keeps two minutes of one symbol, and begins anew with another', () => {
    look(book('QUILO', '48.20', '48.22'), 1_000);
    look(book('QUILO', '48.21', '48.23'), 1_250);
    expect(looksAt('QUILO')).toHaveLength(2);
    expect(looksAt('ZEPHA')).toHaveLength(0);
    look(book('QUILO', '48.21', '48.23'), 1_100 + kKeptMs);
    expect(looksAt('QUILO').map((one) => one.at)).toEqual([1_250, 1_100 + kKeptMs]);
    look(book('ZEPHA', '99.00', '99.10'), 2_000);
    expect(looksAt('QUILO')).toHaveLength(0);
    expect(looksAt('ZEPHA')).toHaveLength(1);
  });

  it('has what traded between two looks, together for each price and side', () => {
    const print = (id: number, aggressor: 'buy' | 'sell', quantity: number) => ({
      trade_id: String(id),
      time: '2026-12-02T14:30:00Z',
      price: '48.22',
      quantity,
      aggressor,
      condition: 'regular' as const,
    });
    const before = [print(1, 'buy', 500)];
    look(book('KORVI', '48.20', '48.22'), 1_000, before);
    expect(looksAt('KORVI')[0]?.traded).toEqual([]);
    const more = [print(4, 'sell', 7), print(3, 'buy', 20), print(2, 'buy', 100), ...before];
    look(book('KORVI', '48.20', '48.22'), 1_250, more);
    look(book('KORVI', '48.20', '48.22'), 1_500, more);
    expect(looksAt('KORVI')[1]?.traded).toEqual([
      { price: '48.22', buys: false, quantity: 7 },
      { price: '48.22', buys: true, quantity: 120 },
    ]);
    expect(looksAt('KORVI')[2]?.traded).toEqual([]);
  });

  it('shows every price that matters, with a little room', () => {
    const shown = extent([
      { at: 0, bids: [level('48.20', 100)], asks: [level('48.30', 400)], traded: [] },
      { at: 250, bids: [level('48.25', 100)], asks: [level('48.40', 200)], traded: [] },
    ]);
    expect(shown?.low).toBeLessThan(48.2);
    expect(shown?.high).toBeGreaterThan(48.3);
    expect(shown?.most).toBe(400);
    expect(extent([])).toBeUndefined();
  });

  it('is brighter for more shares and dark for none', () => {
    expect(light(0, 100)).toBe(0);
    expect(light(100, 100)).toBe(1);
    expect(light(400, 100)).toBe(1);
    expect(light(50, 100)).toBeGreaterThan(light(10, 100));
  });
});

describe('the place in the queue', () => {
  const order = { price: '48.20', leaves: 100 };

  it('begins behind everybody who was there', () => {
    expect(placeOf(undefined, order, 900, true).ahead).toBe(800);
    expect(placeOf(undefined, order, 100, true).ahead).toBe(0);
    // The book does not have the order yet.
    expect(placeOf(undefined, order, 0, true).ahead).toBe(0);
  });

  it('goes forward by all that leaves the best price, for that traded', () => {
    const first = placeOf(undefined, order, 900, true);
    expect(placeOf(first, order, 700, true).ahead).toBe(600);
  });

  it('goes forward by a part of what is taken away further back', () => {
    const first = { price: '48.20', ahead: 400, waiting: 900 };
    // Half of the others are in front of it, so half of what left was.
    expect(placeOf(first, order, 700, false).ahead).toBe(300);
  });

  it('does not go back when others come behind it', () => {
    const first = { price: '48.20', ahead: 400, waiting: 900 };
    expect(placeOf(first, order, 2_000, true).ahead).toBe(400);
  });

  it('begins anew at another price', () => {
    const first = { price: '48.20', ahead: 0, waiting: 900 };
    expect(placeOf(first, { price: '48.21', leaves: 100 }, 600, true).ahead).toBe(500);
  });
});

describe('a race', () => {
  it('is as long as the way of the last, each ten times a step', () => {
    expect(along(100_000, 100_000)).toBe(1);
    const steps = [10, 100, 1_000, 10_000].map((at) => along(at, 100_000));
    expect([...steps].sort((a, b) => a - b)).toEqual(steps);
    expect(steps[0]).toBeGreaterThan(0.1);
  });

  it('says what became of each', () => {
    const runner = {
      trader: 'x',
      name: 'X',
      pulls: false,
      microseconds: 7,
      won: true,
      quantity: 1200,
    };
    expect(outcome(runner, 'buy')).toBe('bought 1,200');
    expect(outcome({ ...runner, won: false, quantity: 0 }, 'sell')).toBe('came too late');
    expect(outcome({ ...runner, pulls: true, quantity: 0 }, 'buy')).toBe(
      'took its order away in time',
    );
    expect(outcome({ ...runner, pulls: true, won: false }, 'buy')).toBe(
      'came too late: 1,200 were bought from it',
    );
  });
});
