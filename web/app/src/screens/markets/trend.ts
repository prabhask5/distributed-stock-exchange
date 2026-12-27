// The small line of where a symbol has traded lately (§ Website), beside its figures: the closes
// of five-minute candles from `GET /candles`, asked for a few at a time (the API takes twenty
// requests a second from an address) and again every five minutes.

import { signal } from '@preact/signals';
import { api } from '../../data/http';

/** Candles of five minutes. */
const kInterval = 300;
const kAgain = kInterval * 1000;
/** Requests on their way at once. */
const kAtOnce = 3;

/** Closes by symbol, oldest first. */
export const closes = signal<Readonly<Record<string, readonly number[]>>>({});

/** Keeps `closes` of these symbols for as long as the returned function has not been called. */
export function followCloses(symbols: readonly string[]): () => void {
  let gone = false;
  const load = async () => {
    const left = [...symbols];
    const work = async () => {
      for (let symbol = left.shift(); symbol !== undefined && !gone; symbol = left.shift()) {
        try {
          const { candles } = await api.candles(symbol, kInterval);
          const line = candles.map((candle) => Number(candle.close)).reverse();
          closes.value = { ...closes.value, [symbol]: line };
        } catch {
          // A line that is not there is a small loss: the next round asks again.
        }
      }
    };
    await Promise.all(Array.from({ length: kAtOnce }, work));
  };
  void load();
  const every = setInterval(() => void load(), kAgain);
  return () => {
    gone = true;
    clearInterval(every);
  };
}

/**
 * The points of a line through `values` in a box of `width` by `height`, as SVG has them; none
 * for fewer than two values. A line that never moved runs through the middle.
 */
export function linePoints(values: readonly number[], width: number, height: number): string {
  if (values.length < 2) {
    return '';
  }
  const low = Math.min(...values);
  const high = Math.max(...values);
  const across = width / (values.length - 1);
  return values
    .map((value, index) => {
      const up = high === low ? 0.5 : (value - low) / (high - low);
      return `${(index * across).toFixed(1)},${((1 - up) * height).toFixed(1)}`;
    })
    .join(' ');
}

export interface Move {
  symbol: string;
  last: string;
  previous: string;
}

/** Those that moved most against the previous close: up, and down, the most first. */
export function movers(all: readonly Move[], count: number): { up: Move[]; down: Move[] } {
  const share = (one: Move) => Number(one.last) / Number(one.previous) - 1;
  const moved = all.filter((one) => Number(one.previous) > 0 && share(one) !== 0);
  const most = [...moved].sort((a, b) => share(b) - share(a));
  return {
    up: most.filter((one) => share(one) > 0).slice(0, count),
    down: most
      .filter((one) => share(one) < 0)
      .reverse()
      .slice(0, count),
  };
}
