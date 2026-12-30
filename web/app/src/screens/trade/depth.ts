// The book over time (§ Website): how the book of the symbol that is open has stood since then,
// and where each price of it is in a picture. Nothing here draws.

import type { Trade } from '@dse/api';
import type { Book, Level } from '../../data/protocol';

/** A look at the book, `at` milliseconds of the clock. */
export interface Look {
  at: number;
  bids: readonly Level[];
  asks: readonly Level[];
  /** What traded since the look before, together for each price and side. */
  traded: readonly Traded[];
}
interface Traded {
  price: string;
  buys: boolean;
  quantity: number;
}

/** What a look needs to know of a trade. */
type Print = Pick<Trade, 'trade_id' | 'price' | 'aggressor' | 'quantity'>;

/** How often the book is looked at, how long that is kept, and how deep it goes. */
export const kLookMs = 250;
export const kKeptMs = 120_000;
/** A picture that has just begun is of this long. */
export const kFirstMs = 20_000;
const kDeep = 12;

const looks: Look[] = [];
let of = '';
/** The newest print of the last look. */
let seen = 0;

export function looksAt(symbol: string): readonly Look[] {
  return symbol === of ? looks : [];
}

export function look(book: Book, at: number, tape: readonly Print[] = []): void {
  const first = book.symbol !== of;
  if (first) {
    of = book.symbol;
    looks.length = 0;
  }
  // The tape has the newest first; what traded before the first look is of no look.
  const newest = Number(tape[0]?.trade_id ?? seen);
  const traded = new Map<string, Traded>();
  for (const print of tape) {
    if (first || Number(print.trade_id) <= seen) {
      break;
    }
    const buys = print.aggressor === 'buy';
    const key = `${print.price} ${buys ? 'buy' : 'sell'}`;
    const before = traded.get(key)?.quantity ?? 0;
    traded.set(key, { price: print.price, buys, quantity: before + print.quantity });
  }
  seen = newest;
  looks.push({
    at,
    bids: book.bids.slice(0, kDeep),
    asks: book.asks.slice(0, kDeep),
    traded: [...traded.values()],
  });
  while (looks.length > 0 && at - (looks[0]?.at ?? at) > kKeptMs) {
    looks.shift();
  }
}

/** What a picture of `looks` shows: the prices from the lowest to the highest, and the most shares
 * that waited at one of them. One order far away does not make the picture all of nothing. */
export function extent(
  all: readonly Look[],
): { low: number; high: number; most: number } | undefined {
  const prices: number[] = [];
  let most = 1;
  for (const { bids, asks } of all) {
    for (const level of [...bids, ...asks]) {
      prices.push(Number(level.price));
      most = Math.max(most, level.quantity);
    }
  }
  if (prices.length === 0) {
    return undefined;
  }
  prices.sort((a, b) => a - b);
  const part = (of: number) => prices[Math.floor((prices.length - 1) * of)] ?? 0;
  const low = part(0.02);
  const high = part(0.98);
  const room = Math.max((high - low) * 0.04, low * 0.0002, 0.0001);
  return { low: low - room, high: high + room, most };
}

/** How bright so many shares are, from 0 to 1. */
export function light(quantity: number, most: number): number {
  return quantity <= 0 ? 0 : 0.12 + 0.88 * Math.sqrt(Math.min(1, quantity / most));
}
