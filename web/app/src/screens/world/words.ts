// The world of the exchange in words (§ Website).

import type { News, WorldHeadline, WorldSnapshot } from '@dse/api';
import { money, quantity } from '../../format';
import { quoteOf } from '../firms/small';
import type { TraderKind } from '../firms/small';

export type Headline = WorldHeadline['headline'];
export type Remark = WorldSnapshot['remarks'][number];
type Kept = News['records'][number];

/** The mood as one word, from -100 to 100. */
export function moodName(mood: number): string {
  return mood <= -45
    ? 'Panic'
    : mood <= -15
      ? 'Fear'
      : mood < 15
        ? 'Calm'
        : mood < 45
          ? 'Greed'
          : 'Frenzy';
}

export const kHeadlineKinds: Readonly<Record<Headline['kind'], string>> = {
  company: 'Company',
  industry: 'Industry',
  economy: 'Economy',
  world: 'World',
  trader: 'Traders',
  results: 'Results',
  exchange: 'Exchange',
};

/** What a firm says of a trade: what follows its name. */
function reasonOf(remark: Remark): string {
  const symbol = remark.symbol ?? '';
  const buys = remark.side === 'buy';
  const act = `${buys ? 'buys' : 'sells'} ${quantity(remark.quantity)} ${symbol}`;
  switch (remark.why) {
    case 'news':
      return `${act} on the news.`;
    case 'rise':
      return `${act}, going after the rise.`;
    case 'fall':
      return `${act}, getting out of the way.`;
    case 'cheap':
      return `${act}: it has fallen too far.`;
    case 'dear':
      return `${act}: it has risen too far.`;
    case 'plan':
      return `${act}, a piece of a larger order.`;
    case 'auction':
      return `${act} in the auction.`;
    case 'pair':
      return `${act} against another of its industry.`;
    case 'forced':
      return `${act} because it has to: its lenders want their money.`;
    default:
      return `${act}.`;
  }
}

/** A remark in two parts: what was done, and what a small trader has to say about it. */
export function saidOf(remark: Remark, kind: TraderKind): { did: string; quote?: string } {
  if (remark.symbol === undefined) {
    return { did: 'has lost everything, and begins again.', quote: 'It was going so well.' };
  }
  if (!remark.small) {
    return { did: reasonOf(remark) };
  }
  const buys = remark.side === 'buy';
  return {
    did: `${buys ? 'bought' : 'sold'} ${quantity(remark.quantity)} ${remark.symbol}`,
    quote: quoteOf(kind, buys, remark.symbol, remark.time),
  };
}

const kRecords: Readonly<Record<Kept['record'], string>> = {
  busiest_second: 'Busiest second',
  busiest_minute: 'Busiest minute',
  largest_trade: 'Largest trade',
  best_day: 'Best day of a trader',
  worst_day: 'Worst day of a trader',
  highest_index: 'Highest index',
  biggest_rise: 'Largest rise in a day',
  biggest_fall: 'Largest fall in a day',
};

export function recordName(record: Kept): string {
  return kRecords[record.record];
}

/** What it is, as it is written: trades, dollars, points or percent. */
export function recordValue(record: Kept, value = record.value): string {
  switch (record.record) {
    case 'busiest_second':
    case 'busiest_minute':
      return `${quantity(Number(value))} trades`;
    case 'largest_trade':
    case 'best_day':
    case 'worst_day':
      return money(value).slice(0, -3);
    case 'highest_index':
      return money(value).slice(1);
    case 'biggest_rise':
    case 'biggest_fall':
      return `${Number(value) > 0 ? '+' : '−'}${Math.abs(Number(value)).toFixed(2)}%`;
  }
}

/** How long before `nowMs` a time was: `now`, `9 s ago`, `4 min ago`, `3 h ago`, `2 days ago`. */
export function since(time: string, nowMs: number): string {
  const seconds = Math.max(0, Math.round((nowMs - Date.parse(time)) / 1000));
  if (seconds < 5) {
    return 'now';
  }
  if (seconds < 60) {
    return `${seconds} s ago`;
  }
  const minutes = Math.floor(seconds / 60);
  if (minutes < 60) {
    return `${minutes} min ago`;
  }
  const hours = Math.floor(minutes / 60);
  return hours < 48 ? `${hours} h ago` : `${Math.floor(hours / 24)} days ago`;
}

/** Whole dollars, short: `$1.2m`, `$940k`, `$12`. */
export function shortMoney(dollars: number): string {
  const amount = Math.abs(dollars);
  const steps: readonly (readonly [number, string])[] = [
    [1e12, 'tn'],
    [1e9, 'bn'],
    [1e6, 'm'],
    [1e3, 'k'],
  ];
  for (const [size, unit] of steps) {
    if (amount >= size) {
      const value = amount / size;
      return `$${value < 10 ? value.toFixed(1) : Math.round(value)}${unit}`;
    }
  }
  return `$${Math.round(amount)}`;
}

/** The same with its sign: `+$1.2m`, `−$940k`, `$0`. */
export function signedMoney(dollars: number): string {
  const text = shortMoney(dollars);
  return Math.round(dollars) === 0 ? '$0' : `${dollars > 0 ? '+' : '−'}${text}`;
}
