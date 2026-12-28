// The floor's drawing and its words (§ Website), and the addresses of the firms' pages.

import { parse } from '../../web/app/src/routes';
import { across, bars, fullOf, heightOf, line } from '../../web/app/src/screens/floor/draw';
import { ago, movedBy, said } from '../../web/app/src/screens/floor/events';
import { shareOf } from '../../web/app/src/screens/firms/firms';

const kTime = '2026-12-02T14:30:00.000000Z';

test('a bar is a second: the newest at the right, bought up and sold down, none for nothing', () => {
  expect(across(0)).toBeCloseTo(996.67, 1);
  expect(across(299)).toBe(0);
  expect(bars([0, 100_000], 100_000, true)).toBe('M996.67 50h2.5v-48h-2.5z');
  expect(bars([100_000, 0], 100_000, false)).toBe('M993.33 50h2.5v48h-2.5z');
});

test('heights go by the square root, up to the largest trade there is or a floor of dollars', () => {
  expect(heightOf(0, 100)).toBe(0);
  expect(heightOf(1, 100_000)).toBe(2);
  expect(heightOf(25_000, 100_000)).toBe(24);
  expect(fullOf([{ bought: [10], sold: [20] }])).toBe(20_000);
  expect(fullOf([{ bought: [10], sold: [90_000] }])).toBe(90_000);
});

test('a price that has not moved is a line through the middle', () => {
  expect(line(['5.00', '5.00'])).toBe('993.33,50.0 996.67,50.0');
  expect(line(['5.00', '6.00'])).toBe('993.33,90.0 996.67,10.0');
});

test('what a firm did is said by what it is', () => {
  const began = { time: kTime, kind: 'began', symbol: 'QUILO' } as const;
  expect(said({ ...began, firm: 'counterwick-capital', side: 'sell' })).toBe(
    'sells QUILO, betting that its rise is over.',
  );
  expect(said({ ...began, firm: 'trendrow-partners', side: 'buy' })).toBe(
    'buys QUILO, going after its rise.',
  );
  expect(said({ ...began, firm: 'one-this-page-does-not-know', side: 'buy' })).toBe(
    'begins to buy QUILO.',
  );
  expect(said({ time: kTime, firm: 'twobell-brothers', kind: 'crossed', symbols: 1 })).toBe(
    'traded in the auction of one company.',
  );
  expect(movedBy('-3.40')).toBe('falls 3.4%');
  expect(ago(kTime, '2026-12-02T14:30:59.000000Z')).toBe('59 s ago');
  expect(ago(kTime, '2026-12-02T14:32:10.000000Z')).toBe('2 min ago');
});

test('a share of the trades is never said to be none when there were some', () => {
  expect(shareOf(0, 100)).toBe('0%');
  expect(shareOf(1, 100_000)).toBe('under 0.1%');
  expect(shareOf(29, 1000)).toBe('2.9%');
  expect(shareOf(73, 100)).toBe('73%');
  expect(shareOf(0, 0)).toBe('0%');
});

test('the firms have addresses, and what is not one leads nowhere', () => {
  expect(parse('/traders')).toEqual({ screen: 'traders' });
  expect(parse('/traders/halden-pryce')).toEqual({ screen: 'traders', firm: 'halden-pryce' });
  expect(parse('/traders/Halden%20Pryce')).toEqual({ screen: 'lost' });
  expect(parse('/leaderboard')).toEqual({ screen: 'leaderboard', of: 'people' });
  expect(parse('/leaderboard/firms')).toEqual({ screen: 'leaderboard', of: 'firms' });
  expect(parse('/leaderboard/bots')).toEqual({ screen: 'lost' });
  expect(parse('/floor')).toEqual({ screen: 'floor' });
});
