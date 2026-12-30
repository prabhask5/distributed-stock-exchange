// A race in words and in lengths (§ Website): what became of each who ran, and how far on the way
// to the last arrival each was.

import type { Races } from '@dse/api';
import { quantity } from '../../format';

export type RaceOf = Races['races'][number];
type Runner = RaceOf['runners'][number];

/** Where on the way an arrival is, from 0 to 1: by its logarithm, for a small trader comes ten
 * thousand times later than the firm next door. */
export function along(at: number, last: number): number {
  const of = (time: number) => Math.log10(Math.max(1, time) + 1);
  return of(at) / of(Math.max(last, 10));
}

export function outcome(runner: Runner, side: RaceOf['side']): string {
  if (runner.pulls) {
    return runner.won
      ? 'took its order away in time'
      : runner.quantity > 0
        ? `came too late: ${quantity(runner.quantity)} were ${side === 'buy' ? 'bought from' : 'sold to'} it`
        : 'came too late';
  }
  return runner.won
    ? `${side === 'buy' ? 'bought' : 'sold'} ${quantity(runner.quantity)}`
    : 'came too late';
}
