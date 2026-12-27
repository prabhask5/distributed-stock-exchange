// § Website with § Market rules: what the ticket says before the exchange is asked.

import { until } from '../../web/app/src/format';
import { placeAfter, whyNot } from '../../web/app/src/screens/trade/rules';

describe('how long an order may stand', () => {
  it('lets a day or an until-cancelled order stand in any phase', () => {
    for (const phase of [
      'closed',
      'pre_open',
      'continuous',
      'closing_call',
      'paused',
      'halted',
      undefined,
    ]) {
      expect(whyNot('day', 'limit', phase)).toBeUndefined();
      expect(whyNot('gtc', 'stop_limit', phase)).toBeUndefined();
    }
  });

  it('has an immediate order only while the market is open', () => {
    expect(whyNot('ioc', 'limit', 'continuous')).toBeUndefined();
    expect(whyNot('fok', 'market', 'continuous')).toBeUndefined();
    for (const phase of ['closed', 'pre_open', 'closing_call', 'paused', 'halted']) {
      expect(whyNot('ioc', 'limit', phase)).toBe('only while the market is open');
      expect(whyNot('fok', 'limit', phase)).toBe('only while the market is open');
    }
  });

  it('has an order for the opening auction only before one, and for the close on a trading day', () => {
    expect(whyNot('at_the_open', 'limit', 'pre_open')).toBeUndefined();
    expect(whyNot('at_the_open', 'market', 'paused')).toBeUndefined();
    expect(whyNot('at_the_open', 'limit', 'continuous')).toBe(
      'only before an auction opens trading',
    );
    expect(whyNot('at_the_close', 'limit', 'continuous')).toBeUndefined();
    expect(whyNot('at_the_close', 'limit', 'closing_call')).toBeUndefined();
    expect(whyNot('at_the_close', 'limit', 'closed')).toBe('only on a trading day');
  });

  it('does not let a stop be immediate or for an auction', () => {
    for (const stands of ['ioc', 'fok', 'at_the_open', 'at_the_close'] as const) {
      expect(whyNot(stands, 'stop', 'continuous')).toBe('not for a stop order');
      expect(whyNot(stands, 'stop_limit', 'pre_open')).toBe('not for a stop order');
    }
  });
});

describe("a changed order's place in the queue", () => {
  const was = { price: '48.50', quantity: 300 };

  it('is kept only when the price is the same and the size no larger', () => {
    expect(placeAfter(was, { price: '48.50', quantity: 200 })).toBe('kept');
    expect(placeAfter(was, { price: '48.5', quantity: 300 })).toBe('kept');
    expect(placeAfter(was, { price: '48.50', quantity: 400 })).toBe('lost');
    expect(placeAfter(was, { price: '48.51', quantity: 200 })).toBe('lost');
    expect(placeAfter(was, { price: '48.49', quantity: 300 })).toBe('lost');
  });
});

describe('how long until', () => {
  const now = Date.parse('2026-12-02T14:30:00Z');

  it('is said in the two largest units that matter', () => {
    expect(until('2026-12-02T21:00:00.000000Z', now)).toBe('6 h 30 min');
    expect(until('2026-12-02T16:30:00.000000Z', now)).toBe('2 h');
    expect(until('2026-12-02T14:34:12.000000Z', now)).toBe('4 min 12 s');
    expect(until('2026-12-02T14:30:09.000000Z', now)).toBe('9 s');
  });

  it('is a moment once the time has come', () => {
    expect(until('2026-12-02T14:30:00.000000Z', now)).toBe('a moment');
    expect(until('2026-12-02T14:00:00.000000Z', now)).toBe('a moment');
  });
});
