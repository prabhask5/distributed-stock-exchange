// The small traders in words (§ Website): what each kind is like, and what one says when it
// trades. Said as the simulator has them decide (docs/architecture/simulator.md).

import type { Traders } from '@dse/api';

export type TraderKind = Traders['traders'][number]['kind'];

interface Small {
  name: string;
  does: string;
  decides: readonly string[];
  /** What it says when it buys, and when it sells; `{s}` is the company. */
  buys: readonly string[];
  sells: readonly string[];
}

export const kSmall: Partial<Record<TraderKind, Small>> = {
  dip_buyer: {
    name: 'Dip buyer',
    does: 'Buys everything that falls.',
    decides: [
      'Waits for a price to go down, and buys a little.',
      'After bad news it lets others sell first, then steps in within a minute.',
      'Sells a third of what it has when a price has gone up.',
    ],
    buys: ['{s} on sale? Yes please.', 'Everyone is leaving {s}. I am not.'],
    sells: ['{s} came back. Told you.', 'Taking a bit of {s} home.'],
  },
  chaser: {
    name: 'Chaser',
    does: 'Buys what is already up. Usually too late.',
    decides: [
      'Looks for what has just gone up, and buys it.',
      'News sets it off within seconds: thirty times as many trades as on a quiet day.',
      'Sells when the price turns.',
    ],
    buys: ['{s} is going up without me!!', 'I am getting on {s} right now.'],
    sells: ['Fine. {s} was not the one.', '{s} let me down.'],
  },
  panicker: {
    name: 'Panicker',
    does: 'Sells at the first red number.',
    decides: [
      'Buys now and then, when everything looks calm.',
      'If a company is down on the day, it sells all it has of it.',
      'Bad news makes it the first of the small traders to leave.',
    ],
    buys: ['Everyone is calm. Suspicious. Buying {s}.', 'One share of {s} cannot hurt. Can it?'],
    sells: ['I am OUT of {s}. Cannot look.', 'I knew it. I KNEW it. Selling {s}.'],
  },
  holder: {
    name: 'Holder',
    does: 'Bought once. Checks twice a year.',
    decides: [
      'Trades a few times an hour at most, and buys nine times out of ten.',
      'Does not read the news.',
    ],
    buys: ['{s}, for ten years at least.', 'Some more {s} for the long run.'],
    sells: ['Needed a new roof. Sorry, {s}.', 'A few {s} for the holidays.'],
  },
  day_trader: {
    name: 'Day trader',
    does: 'In and out all day, home by the bell.',
    decides: [
      'Trades every few seconds, up or down, a small part of its money each time.',
      'Goes with the news as soon as it has read it.',
    ],
    buys: ['Into {s} before the kettle boils.', '{s}, quick one.'],
    sells: ['Out of {s}. Lunch.', 'Up eleven dollars on {s}. Enough.'],
  },
  rumour_follower: {
    name: 'Rumour follower',
    does: 'Trades on what others say.',
    decides: [
      'Hears of news twenty seconds after everybody else, and then goes with it.',
      'On a quiet day it hears things that are not there.',
    ],
    buys: ['Heard something about {s}. Can’t say more.', 'People are whispering about {s}.'],
    sells: ['They say {s} is in trouble.', 'A friend of a friend sold {s}.'],
  },
  superfan: {
    name: 'Superfan',
    does: 'Loves one company and hardly ever sells.',
    decides: [
      'Has one company, and buys a little more of it whenever it can.',
      'No news changes that.',
    ],
    buys: ['{s} until I die.', 'More {s}. Always more {s}.'],
    sells: ['Selling one {s}. It hurts.', 'Forgive me, {s}.'],
  },
  chart_reader: {
    name: 'Chart reader',
    does: 'Sees triangles everywhere.',
    decides: [
      'Finds a shape in a chart, and trades it.',
      'The shapes mean nothing: it is right half the time.',
    ],
    buys: ['{s} just made a triangle.', 'That is a cup. That is a HANDLE. {s}!'],
    sells: ['The {s} triangle was a square.', 'Head. Shoulders. Goodbye {s}.'],
  },
  penny_hunter: {
    name: 'Penny hunter',
    does: 'Only the cheapest shares.',
    decides: [
      'Looks at a few companies and takes the one with the lowest price.',
      'Many shares, little money.',
    ],
    buys: ['More {s} for the jar.', '{s} costs less than a coffee.'],
    sells: ['The jar is full of {s}.', 'Some {s} for a coffee.'],
  },
  copycat: {
    name: 'Copycat',
    does: 'Does what others just did.',
    decides: ['Sees what the news made others do, waits half a minute, and does the same.'],
    buys: ['If they buy {s}, so do I.', 'Me too, {s}.'],
    sells: ['They sold {s}. So did I.', 'Whatever they are doing with {s}.'],
  },
  gambler: {
    name: 'Gambler',
    does: 'One trade. Everything it has.',
    decides: [
      'Puts most of its money on one company that is going up.',
      'Sells all of it at once.',
      'It loses everything more often than anyone, and begins again.',
    ],
    buys: ['Everything on {s}. Wish me luck.', '{s} or nothing.'],
    sells: ['Do not ask about {s}.', 'Out of {s}. What a ride.'],
  },
  saver: {
    name: 'Saver',
    does: 'The same small amount, again and again.',
    decides: [
      'Buys about one percent of what it has, whatever the price.',
      'Sells one time in ten.',
    ],
    buys: ['My usual few shares of {s}.', 'A little {s}, as always.'],
    sells: ['A little {s} for the holidays.', 'Rounding my {s} down.'],
  },
};

/** One of a few things to say, the same for the same trade. */
export function quoteOf(kind: TraderKind, buys: boolean, symbol: string, time: string): string {
  const said = buys ? kSmall[kind]?.buys : kSmall[kind]?.sells;
  const seed = [...time].reduce((sum, letter) => sum + letter.charCodeAt(0), 0);
  return (said?.[seed % said.length] ?? '').replaceAll('{s}', symbol);
}

/** The kind of a small trader by its id: ten of each, in turns. */
const kInTurns: readonly TraderKind[] = [
  'dip_buyer',
  'chaser',
  'panicker',
  'holder',
  'day_trader',
  'rumour_follower',
  'superfan',
  'chart_reader',
  'penny_hunter',
  'copycat',
  'gambler',
  'saver',
];
export function smallKind(id: string): TraderKind {
  const number = Number(id.replace('small-', '')) - 1;
  return kInTurns[(Number.isFinite(number) ? Math.max(0, number) : 0) % kInTurns.length] ?? 'saver';
}
