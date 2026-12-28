// The floor in words (§ Website): what the exchange says a firm did, as a line.

import type { FloorNews } from '@dse/api';
import { money } from '../../format';
import { kNames } from '../firms/firms';

export type FloorEvent = FloorNews['events'][number];

/** What follows the firm's name. */
export function said(event: FloorEvent): string {
  const symbol = event.symbol ?? '';
  const buys = event.side === 'buy';
  switch (event.kind) {
    case 'began':
      switch (kNames[event.firm]?.[1]) {
        case 'momentum':
          return buys
            ? `buys ${symbol}, going after its rise.`
            : `sells ${symbol}, going after its fall.`;
        case 'contrarian':
          return buys
            ? `buys ${symbol}, betting that it comes back.`
            : `sells ${symbol}, betting that its rise is over.`;
        case 'steady':
          return `begins to ${buys ? 'buy' : 'sell'} ${symbol}, a small piece every 30 seconds.`;
        default:
          return `begins to ${buys ? 'buy' : 'sell'} ${symbol}.`;
      }
    case 'paired':
      return `buys ${symbol}, the laggard of its sector, and sells ${event.sold ?? ''}, its leader.`;
    case 'crossed':
      return `traded in the auction of ${event.symbols === 1 ? 'one company' : `${event.symbols ?? 0} companies`}.`;
    case 'large':
      return `${buys ? 'bought' : 'sold'} ${money(event.dollars ?? 0).slice(0, -3)} of ${symbol} at once, the largest trade in five minutes.`;
  }
}

/** How long before `now` an exchange's time was: `9 s ago`, `4 min ago`. */
export function ago(time: string, now: string): string {
  const seconds = Math.max(0, Math.round((Date.parse(now) - Date.parse(time)) / 1000));
  return seconds < 60 ? `${seconds} s ago` : `${Math.floor(seconds / 60)} min ago`;
}

/** `falls 3.4%`, `rises 1.0%`. */
export function movedBy(percent: string): string {
  return `${percent.startsWith('-') ? 'falls' : 'rises'} ${Math.abs(Number(percent)).toFixed(1)}%`;
}
