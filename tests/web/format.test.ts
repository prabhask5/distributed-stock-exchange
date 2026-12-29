// § Website: how the terminal writes figures and finds its screens.

import {
  change,
  countdown,
  duration,
  money,
  phaseName,
  price,
  quantity,
  stand,
  stepPrice,
  onTheClock,
} from '../../web/app/src/format';
import { parse } from '../../web/app/src/routes';

describe('figures', () => {
  it('writes a price as it came, with thousands marked and two decimals at least', () => {
    expect(price('48.6')).toBe('48.60');
    expect(price('1872.5')).toBe('1,872.50');
    expect(price('2.1035')).toBe('2.1035');
    expect(price('100')).toBe('100.00');
    expect(price(undefined)).toBe('–');
  });

  it('says where a symbol stands: at its last trade, and before the day has one at the last close', () => {
    expect(stand({ last: '48.63', previous_close: '48.20' })).toEqual({
      price: '48.63',
      closed: false,
      moved: { amount: '+0.43', percent: '+0.89%', direction: 'up' },
    });
    expect(stand({ previous_close: '48.20' })).toEqual({
      price: '48.20',
      closed: true,
      moved: undefined,
    });
    expect(stand(undefined)).toEqual({ price: undefined, closed: false, moved: undefined });
  });

  it('writes a short time in the unit it is read in', () => {
    expect(duration(74)).toBe('74 µs');
    expect(duration(2200)).toBe('2.2 ms');
    expect(duration(41_700)).toBe('42 ms');
    expect(duration(1_250_000)).toBe('1.3 s');
  });

  it("puts a time on the chart where the reader's clock has it", () => {
    const noon = '2026-12-26T12:00:00.000000Z';
    const utc = Date.UTC(2026, 11, 26, 12) / 1000;
    expect(onTheClock(noon, 0)).toBe(utc);
    // New York is 300 minutes behind, and reads 07:00; Kolkata 330 ahead, 17:30.
    expect(onTheClock(noon, 300)).toBe(Date.UTC(2026, 11, 26, 7) / 1000);
    expect(onTheClock(noon, -330)).toBe(Date.UTC(2026, 11, 26, 17, 30) / 1000);
  });
  it('counts down as a clock does, and stops at nothing', () => {
    const now = Date.parse('2026-12-02T14:30:00Z');
    expect(countdown('2026-12-02T14:42:05.000000Z', now)).toBe('12:05');
    expect(countdown('2026-12-02T15:32:09Z', now)).toBe('1:02:09');
    expect(countdown('2026-12-02T14:30:00.400Z', now)).toBe('0:01');
    expect(countdown('2026-12-02T14:29:00Z', now)).toBe('0:00');
  });

  it('writes quantities and money', () => {
    expect(quantity(1234567)).toBe('1,234,567');
    expect(quantity(100)).toBe('100');
    expect(money('100000.00')).toBe('$100,000.00');
    expect(money(-12.5)).toBe('−$12.50');
    expect(money(undefined)).toBe('–');
  });

  it('says how far and which way a price has moved, with its sign', () => {
    expect(change('48.60', '48.00')).toEqual({
      amount: '+0.60',
      percent: '+1.25%',
      direction: 'up',
    });
    expect(change('47.40', '48.00')).toEqual({
      amount: '−0.60',
      percent: '−1.25%',
      direction: 'down',
    });
    expect(change('48.00', '48.00')).toEqual({
      amount: '0.00',
      percent: '0.00%',
      direction: 'flat',
    });
    expect(change('0.5035', '0.5000')?.amount).toBe('+0.0035');
    expect(change(undefined, '48.00')).toBeUndefined();
    expect(change('48.00', undefined)).toBeUndefined();
  });

  it('names the phases', () => {
    expect(phaseName('continuous')).toBe('Open');
    expect(phaseName('closing_call')).toBe('Closing auction');
  });
});

describe('a price stepped by its tick', () => {
  // A cent from a dollar up, a hundredth of a cent below it.
  const ticks = [
    { from: '0', tick: '0.0001' },
    { from: '1', tick: '0.01' },
  ];

  it('moves by one tick without the drift of binary fractions', () => {
    expect(stepPrice('48.60', 1, ticks)).toBe('48.61');
    expect(stepPrice('48.60', -1, ticks)).toBe('48.59');
    expect(stepPrice('0.1', 1, [{ from: '0', tick: '0.1' }])).toBe('0.20');
    expect(stepPrice('0.2', 1, [{ from: '0', tick: '0.1' }])).toBe('0.30');
    expect(stepPrice('0.5000', 1, ticks)).toBe('0.5001');
  });

  it('takes the tick of the band it moves into', () => {
    expect(stepPrice('1.00', -1, ticks)).toBe('0.9999');
    expect(stepPrice('0.9999', 1, ticks)).toBe('1.0000');
  });

  it('puts a price typed between two ticks onto the next one', () => {
    expect(stepPrice('48.605', 1, ticks)).toBe('48.61');
    expect(stepPrice('48.605', -1, ticks)).toBe('48.60');
    expect(stepPrice('48.60', 0, ticks)).toBe('48.60');
  });

  it('never goes below one tick, and starts from nothing', () => {
    expect(stepPrice('0.0001', -1, ticks)).toBe('0.0001');
    expect(stepPrice('', 1, ticks)).toBe('0.0001');
  });
});

describe('addresses', () => {
  it('finds the screen of each', () => {
    expect(parse('/')).toEqual({ screen: 'board' });
    expect(parse('/trade')).toEqual({ screen: 'trade' });
    expect(parse('/s/quilo')).toEqual({ screen: 'trade', symbol: 'QUILO' });
    expect(parse('/s/QUILO/')).toEqual({ screen: 'trade', symbol: 'QUILO' });
    expect(parse('/markets')).toEqual({ screen: 'markets' });
  });

  it('knows an address that is none', () => {
    for (const path of ['/s', '/s/', '/s/a/b', '/s/<script>', '/markets/x', '/nothing']) {
      expect(parse(path)).toEqual({ screen: 'lost' });
    }
  });
});
