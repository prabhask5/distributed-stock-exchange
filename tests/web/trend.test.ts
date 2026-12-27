// The markets page's small lines and its movers (§ Website).

import { linePoints, movers } from '../../web/app/src/screens/markets/trend';

describe('the small line', () => {
  it('goes from edge to edge, the highest at the top and the lowest at the bottom', () => {
    expect(linePoints([10, 12, 11], 40, 20)).toBe('0.0,20.0 20.0,0.0 40.0,10.0');
  });

  it('runs through the middle when nothing moved, and is none of one value', () => {
    expect(linePoints([5, 5], 40, 20)).toBe('0.0,10.0 40.0,10.0');
    expect(linePoints([5], 40, 20)).toBe('');
    expect(linePoints([], 40, 20)).toBe('');
  });
});

describe('the movers', () => {
  const of = (symbol: string, last: string, previous = '100.00') => ({ symbol, last, previous });

  it('are those that moved the largest share, up and down apart', () => {
    const { up, down } = movers(
      [
        of('A', '101.00'),
        of('B', '9.00', '10.00'),
        of('C', '110.00'),
        of('D', '99.00'),
        of('E', '105.00'),
      ],
      2,
    );
    expect(up.map((one) => one.symbol)).toEqual(['C', 'E']);
    expect(down.map((one) => one.symbol)).toEqual(['B', 'D']);
  });

  it('leave out what did not move and what has no previous close', () => {
    expect(movers([of('A', '100.00'), of('B', '5.00', '0')], 3)).toEqual({ up: [], down: [] });
  });
});
