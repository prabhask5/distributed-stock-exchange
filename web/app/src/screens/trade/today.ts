import type { Trade } from '@dse/api';

/** The prints that made the day's volume: what was printed before them is another day's. */
export function ofToday(prints: readonly Trade[], volume: number | undefined): readonly Trade[] {
  if (volume === undefined) {
    return prints;
  }
  let sum = 0;
  const end = prints.findIndex((print) => (sum += print.quantity) > volume);
  return end === -1 ? prints : prints.slice(0, end);
}
