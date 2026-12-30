// The simulated firms in words (§ Website): what each does, said as the simulator does it
// (docs/architecture/simulator.md). Their names, their kinds and their figures are the exchange's.

import type { Firms } from '@dse/api';
import { signal } from '@preact/signals';
import { kSmall, type TraderKind } from './small';

export type Firm = Firms['firms'][number];

interface Character {
  /** One sentence, for a list. */
  does: string;
  /** How it decides, a step at a time. */
  decides: readonly string[];
  /** What it means for who trades with it. */
  means: string;
}

const kCharacters: Readonly<Record<string, Character>> = {
  'halden-pryce': {
    does: 'Stands closest to the price, with four orders a side.',
    decides: [
      'It keeps four buy and four sell orders in every company, close around what it thinks a share is worth.',
      'It does not know what a share is worth: it learns it from who trades with it. If others keep buying, it asks more.',
      'The more it has bought, the lower it bids, so that others sell to it less.',
      'When it is frightened it stands further back, but for the companies in which it is the lead maker: there it has to stay.',
    ],
    means:
      'It is most often who you trade with. It earns the gap between buying and selling, and a little from the exchange for waiting. Whoever knows more than it does costs it money.',
  },
  'orrin-wake': {
    does: 'Stands a little further back, with five orders a side.',
    decides: [
      'It keeps five buy and five sell orders in every company, further from the price than the first market maker.',
      'It learns from who trades with it, and moves its orders along.',
      'The more it holds of a company, the lower it asks, to be rid of it.',
      'It is the lead maker of a third of the companies, and may not leave those.',
    ],
    means:
      'A larger order goes through the first market maker and then reaches this one: that is why a large market order gets a worse price than a small one.',
  },
  'lowmark-capital': {
    does: 'Six orders a side, furthest out. Catches what falls through.',
    decides: [
      'It keeps six buy and six sell orders in every company, the furthest from the price.',
      'It learns from who trades with it, and moves its orders along.',
      'It trades least of the three market makers, at the best prices for itself.',
    ],
    means: 'If you trade with it, your order was large, or the price was moving fast.',
  },
  'slowbridge-trust': {
    does: 'Leaves an order, waits, then takes it away.',
    decides: [
      'It leaves orders to buy and to sell near the price, at moments of its own.',
      'It wants to be early in the queue at a price, and leaves when those behind it do.',
      'It does not look at what the price did.',
    ],
    means:
      'It is in no hurry, and trades with who is. Its orders fill the book between the makers.',
  },
  'quickfall-trading': {
    does: 'Sees a price and takes it. Mostly small, now and then large.',
    decides: [
      'At moments of its own it buys or sells at once, at the best price there is.',
      'Most of its orders are small; a few are large enough to move the price.',
    ],
    means: 'If you leave a limit order at the best price, this is most likely who trades with it.',
  },
  'trendrow-partners': {
    does: 'Chases anything that moves more than 0.4% in 30 seconds.',
    decides: [
      'Once a second it looks at every company.',
      'If a price moved more than 0.4% in 30 seconds, it goes the same way: it buys what rose and sells what fell.',
      'It goes on for as long as the price does.',
    ],
    means:
      'It makes moves larger, and can carry one to where trading pauses. Counterwick Capital waits on the other side.',
  },
  'counterwick-capital': {
    does: 'Takes the other side when a price moves over 1% in two minutes.',
    decides: [
      'Once a second it looks at every company.',
      'If a price moved more than 1% in two minutes, it takes the other side: it sells what rose and buys what fell.',
      'Then it leaves that company alone for 20 seconds.',
    ],
    means:
      'After a sharp move it trades against Trendrow Partners, which chases the same move. If you think a move has gone too far, you are on Counterwick’s side.',
  },
  'twobell-brothers': {
    does: 'Trades twice a day: at the opening bell and at the closing bell.',
    decides: [
      'Before the open it sends one order in every company, to buy or to sell, for the opening auction.',
      'Before the close it does the same for the closing auction.',
      'In between it does nothing.',
    ],
    means:
      'It gives the auctions more to match, so they come to a price more people agree on. You can join in with an order “at the open” or “at the close”.',
  },
  'tallowmere-pensions': {
    does: 'Buys and sells for its members, a piece at a time, for hours.',
    decides: [
      'It has a few large orders at a time, and mostly buys.',
      'Each is worked in small pieces, a few percent of what trades in the company, for hours.',
      'It takes the price as it is.',
    ],
    means:
      'It is a steady push on a few prices, small enough to miss. On the Floor it looks like a dotted line.',
  },
  'twinmarsh-research': {
    does: 'Buys the laggard of a sector and sells its leader.',
    decides: [
      'It compares the companies of each sector over the last five minutes.',
      'If the best and the worst are more than 1.5% apart, it sells the best and buys the worst, about $20,000 of each.',
      'Then it leaves both alone for 45 seconds.',
    ],
    means: 'It pulls companies of one sector back together. News about one of them brings it out.',
  },
  nanowick: {
    does: 'Nobody is nearer. In and out within moments.',
    decides: [
      'Its orders reach the exchange in a few millionths of a second.',
      'When an old offer stands too low for a moment, it runs for it, and is mostly first.',
      'It keeps the fund and its companies in line: it sells the one that costs too much and buys the other.',
      'The more it holds of a company, the more it sells of it, so that it never holds much.',
    ],
    means:
      'It wins races, and you will not beat it to a price. You need not: it is gone in a moment, and what you think of a company next week does not interest it.',
  },
  'farrow-gale': {
    does: 'Reads every headline first and trades on it at once.',
    decides: [
      'Within moments of a headline it decides what that is worth. It can be wrong.',
      'It buys or sells until the price is where it thinks it belongs.',
    ],
    means:
      'By the time you have read the headline it has traded. The price you see has some of the news in it already.',
  },
  'evenhall-index': {
    does: 'Owns a slice of every company. Evens up at the close.',
    decides: [
      'All day it does nothing.',
      'For the closing auction it sends one order in every company, a little more often to buy.',
    ],
    means: 'Much of what trades in the closing auction trades with it.',
  },
  'bleakmoor-capital': {
    does: 'Bets on falls: it sells shares it has borrowed.',
    decides: [
      'It works out what each company is worth from what it earns, and looks for what is dear.',
      'It borrows shares and sells them, a few percent of what trades at a time.',
      'It pays for what it borrows every night, and more the fewer there are.',
      'When a company is no longer dear it buys back.',
    ],
    means:
      'When it has to buy back, prices go up fast. Its bets against a company are a reason to look twice.',
  },
  'ironpetal-partners': {
    does: 'Buys a big stake in one company, piece by piece.',
    decides: [
      'It works out what each company is worth from what it earns, and wants what is cheap.',
      'It takes hours to buy it, in pieces that do not stand out.',
    ],
    means: 'For most of an hour there is one more buyer in that company.',
  },
  'marrowgate-macro': {
    does: 'Moves whole industries when the world changes.',
    decides: [
      'It answers news that is about more than one company, and no other: the central bank, a war, a harvest.',
      'It has an opinion of the whole market, and trades the fund as well.',
    ],
    means: 'When a whole industry moves at once, this is one of those who move it.',
  },
  'plumfield-value': {
    does: 'Buys what is cheap for what it earns, sells what is dear.',
    decides: [
      'It works out what each company is worth from what it earns, and what money costs at the bank.',
      'It buys what costs clearly less than that, and sells what costs clearly more.',
      'It works for hours on each, a small part of what trades at a time.',
    ],
    means: 'It is one of those who bring a price back. It is slow about it.',
  },
  'highlark-growth': {
    does: 'Buys what grows, and pays more for it than others.',
    decides: [
      'It pays a quarter more than most for what a company earns.',
      'It likes what has gone up lately.',
      'It works for an hour or two on each order, a piece at a time.',
    ],
    means: 'It pushes up what is up already.',
  },
  'stonemere-bank': {
    does: 'Hides large orders of its clients in small slices.',
    decides: [
      'Its clients want to buy or to sell a lot, for reasons of their own.',
      'It trades it in small pieces, so that nobody sees how large it is.',
    ],
    means:
      'If the same side keeps coming in one company, in even pieces, it is likely working for a client.',
  },
  'umberline-insurance': {
    does: 'Owns a little of everything. Sells when fear rises.',
    decides: [
      'It has an opinion of each company, and changes it slowly.',
      'When everybody is frightened it sells first and asks later.',
    ],
    means: 'It adds to a fall that has begun.',
  },
  'dovecote-arbitrage': {
    does: 'Buys companies that are about to be bought.',
    decides: [
      'It waits for one company to offer to buy another.',
      'Then it buys the one that is to be bought, for a minute, until the price is close to the offer.',
    ],
    means: 'On the day of an offer the price jumps, and this is who holds it there.',
  },
  'cindervane-capital': {
    does: 'Trades with borrowed money. Sometimes it blows up.',
    decides: [
      'It buys what is going up, with twice the money it has.',
      'When the market breaks it has to sell, whatever the price is.',
      'If it is worth too little for what it owes, the exchange sells for it.',
      'It has the least money of its own of all, and a bad week can end it.',
    ],
    means:
      'When it is forced to sell, prices fall for no other reason. That can be a chance to buy.',
  },
  'nightwhistle-quant': {
    does: 'Looks for prices that went too far. A computer decides.',
    decides: [
      'It has many small orders at a time, each for some minutes.',
      'It goes against what has moved without a reason.',
    ],
    means: 'It is one of those who bring a price back after a jump that nothing explains.',
  },
  'tidewall-state-fund': {
    does: 'The largest of all, and the slowest.',
    decides: [
      'It decides on very few companies, by what they earn.',
      'It takes most of a day to buy what it wants, in pieces, and is still a tenth of all that trades.',
    ],
    means: 'When a quiet company rises all day with no news, look for this one.',
  },
};

/** What a trader is like: a firm that came after one that went under trades as the first of its kind. */
export function characterOf(id: string, kind?: TraderKind): Character | undefined {
  const own = kCharacters[id];
  if (own !== undefined || kind === undefined) {
    return own;
  }
  const first = Object.entries(kFirst).find(([, [, of]]) => of === kind)?.[0];
  return first === undefined ? undefined : kCharacters[first];
}

const kKinds: Readonly<Record<Firm['kind'], string>> = {
  market_maker: 'Market maker',
  patient: 'Patient',
  impulsive: 'Impulsive',
  momentum: 'Momentum',
  contrarian: 'Contrarian',
  auctions: 'Auctions',
  steady: 'Steady',
  pairs: 'Pairs',
  high_speed: 'High speed',
  news: 'News',
  index_fund: 'Index fund',
  short_seller: 'Short seller',
  activist: 'Activist',
  world_events: 'World events',
  value: 'Value',
  growth: 'Growth',
  big_blocks: 'Big blocks',
  cautious: 'Cautious',
  takeovers: 'Takeovers',
  leveraged: 'Borrows heavily',
  machine: 'Machine',
  giant: 'Giant',
};

export function kindName(kind: TraderKind): string {
  return kKinds[kind as Firm['kind']] ?? kSmall[kind]?.name ?? kind;
}

type Names = Readonly<Record<string, readonly [string, Firm['kind']]>>;

/** Every firm by its id, in the exchange's order: what a page has before their figures come. */
const kFirst: Names = {
  'halden-pryce': ['Halden Pryce', 'market_maker'],
  'orrin-wake': ['Orrin & Wake', 'market_maker'],
  'lowmark-capital': ['Lowmark Capital', 'market_maker'],
  'slowbridge-trust': ['Slowbridge Trust', 'patient'],
  'quickfall-trading': ['Quickfall Trading', 'impulsive'],
  'trendrow-partners': ['Trendrow Partners', 'momentum'],
  'counterwick-capital': ['Counterwick Capital', 'contrarian'],
  'twobell-brothers': ['Twobell Brothers', 'auctions'],
  'tallowmere-pensions': ['Tallowmere Pensions', 'steady'],
  'twinmarsh-research': ['Twinmarsh Research', 'pairs'],
  nanowick: ['Nanowick', 'high_speed'],
  'farrow-gale': ['Farrow Gale', 'news'],
  'evenhall-index': ['Evenhall Index', 'index_fund'],
  'bleakmoor-capital': ['Bleakmoor Capital', 'short_seller'],
  'ironpetal-partners': ['Ironpetal Partners', 'activist'],
  'marrowgate-macro': ['Marrowgate Macro', 'world_events'],
  'plumfield-value': ['Plumfield Value', 'value'],
  'highlark-growth': ['Highlark Growth', 'growth'],
  'stonemere-bank': ['Stonemere Bank', 'big_blocks'],
  'umberline-insurance': ['Umberline Insurance', 'cautious'],
  'dovecote-arbitrage': ['Dovecote Arbitrage', 'takeovers'],
  'cindervane-capital': ['Cindervane Capital', 'leveraged'],
  'nightwhistle-quant': ['Nightwhistle Quant', 'machine'],
  'tidewall-state-fund': ['Tidewall State Fund', 'giant'],
};

/** The firms that are there now, in the exchange's order; and by their id also those that were. */
export const firmNames = signal<Names>(kFirst);
const known = signal<Names>(kFirst);

export function learn({ firms, closed }: Firms): void {
  if (firms.length === 0) {
    return;
  }
  firmNames.value = Object.fromEntries(firms.map((one) => [one.id, [one.name, one.kind] as const]));
  known.value = {
    ...kFirst,
    ...Object.fromEntries(closed.map((one) => [one.id, [one.name, one.kind] as const])),
    ...firmNames.value,
  };
}

export function firmOf(id: string): readonly [string, Firm['kind']] | undefined {
  return known.value[id];
}

/** A firm's share of the exchange's trades, in percent: `36%`, `2.9%`, `under 0.1%`. */
export function shareOf(trades: number, all: number): string {
  const share = all === 0 ? 0 : (trades / all) * 100;
  if (share === 0) {
    return '0%';
  }
  return share < 0.1 ? 'under 0.1%' : `${share.toFixed(share < 10 ? 1 : 0)}%`;
}

export type Group = 'makers' | 'firms' | 'small';

/** Which of the three a trader is among: those who make the markets, the other firms, the small. */
export function groupOf(trader: string): Group | undefined {
  if (trader.startsWith('small-')) {
    return 'small';
  }
  const kind = firmOf(trader)?.[1];
  return kind === undefined
    ? undefined
    : kind === 'market_maker' || kind === 'high_speed'
      ? 'makers'
      : 'firms';
}
