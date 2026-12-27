import type { Trade } from '../../web/packages/api/src';
import { ofToday } from '../../web/app/src/screens/trade/today';

// § Website, the tape: `GET /trades` has the prints of days before too.

const print = (id: number, quantity: number): Trade => ({
  type: 'trade',
  v: 1,
  symbol: 'QUILO',
  trade_id: String(id),
  price: '48.10',
  quantity,
  aggressor: 'buy',
  condition: 'regular',
  time: '2026-12-02T14:30:01.000000Z',
});

describe('ofToday', () => {
  const tape = [print(4, 100), print(3, 50), print(2, 700), print(1, 100)];
  it("keeps the prints that make up the day's volume, the newest", () => {
    expect(ofToday(tape, 150)).toEqual(tape.slice(0, 2));
    expect(ofToday(tape, 850)).toEqual(tape.slice(0, 3));
  });
  it('has none on a day without a trade', () => {
    expect(ofToday(tape, 0)).toEqual([]);
  });
  it('keeps all of them when the day had more, or its volume is not known yet', () => {
    expect(ofToday(tape, 90_000)).toEqual(tape);
    expect(ofToday(tape, undefined)).toEqual(tape);
  });
});
