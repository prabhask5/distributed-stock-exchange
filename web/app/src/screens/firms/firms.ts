// The simulated firms in words (§ Website): what each does, said as the simulator does it
// (docs/architecture/simulator.md). Their names, their kinds and their figures are the exchange's.

import type { Firms } from '@dse/api';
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
    does: 'Stands closest to the price, with three orders a side.',
    decides: [
      'It keeps three buy and three sell orders in every company, close around what it thinks a share is worth.',
      'When the price moves, it moves its orders along.',
      'The more it has bought, the lower it bids, so that others sell to it less.',
      'It pulls every order when a company is halted.',
    ],
    means:
      'It is most often who you trade with. It earns the gap between buying and selling, so a market order pays it a little each time; a limit order does not.',
  },
  'orrin-wake': {
    does: 'Stands a little further back, with four orders a side.',
    decides: [
      'It keeps four buy and four sell orders in every company, further from the price than Halden Pryce.',
      'When the price moves, it moves its orders along.',
      'The more it holds of a company, the lower it asks, to be rid of it.',
    ],
    means:
      'A larger order goes through Halden Pryce and then reaches this one: that is why a large market order gets a worse price than a small one.',
  },
  'lowmark-capital': {
    does: 'Five orders a side, furthest out. Catches what falls through.',
    decides: [
      'It keeps five buy and five sell orders in every company, the furthest from the price.',
      'When the price moves, it moves its orders along.',
      'It trades least of the three market makers, at the best prices for itself.',
    ],
    means: 'If you trade with it, your order was large, or the price was moving fast.',
  },
  'slowbridge-trust': {
    does: 'Leaves an order, waits up to a minute, then takes it away.',
    decides: [
      'It leaves orders to buy and to sell near the price, at moments of its own.',
      'What has not traded is taken away after 5 to 60 seconds.',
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
      'It leans a little toward what a company is worth, which is how news gets into prices.',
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
    does: 'Trades a few companies a day, one small piece every 30 seconds.',
    decides: [
      'Each morning it picks about one company in eight, and whether to buy or to sell it. It mostly buys.',
      'All day it trades 3 round lots of each, every 30 seconds.',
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
    does: 'Hundreds of tiny trades, in and out within moments.',
    decides: [
      'It trades every company many times a minute, one to three round lots at a time.',
      'The more it holds of a company, the more it sells of it, so that it never holds much.',
      'When news breaks it is there first, for eight seconds.',
    ],
    means:
      'It makes prices move in small steps and trades run fast. It takes the best price there is, so a limit order there may trade with it at once.',
  },
  'farrow-gale': {
    does: 'Reads every headline first and trades on it at once.',
    decides: [
      'Within a second of a headline it buys what it helps, or sells what it hurts.',
      'It goes on until the price has followed the news, for about a quarter of a minute.',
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
      'It picks what has risen the most on the day and sells it short, a few round lots every five seconds.',
      'When it owes a lot of one company it buys some back.',
      'Bad news brings it out within seconds.',
    ],
    means:
      'When it has to buy back, prices go up fast. Its bets against a company are a reason to look twice.',
  },
  'ironpetal-partners': {
    does: 'Buys a big stake in one company, piece by piece.',
    decides: [
      'Every ten minutes or so it picks a company, and mostly buys.',
      'It takes three hundred round lots, five at a time, every ten seconds.',
    ],
    means: 'For most of an hour there is one more buyer in that company.',
  },
  'marrowgate-macro': {
    does: 'Moves whole industries when the world changes.',
    decides: [
      'It answers news that is about more than one company, and no other.',
      'It trades every company the news touches, for up to a minute.',
    ],
    means: 'When a whole industry moves at once, this is one of those who move it.',
  },
  'plumfield-value': {
    does: 'Buys what has fallen too far, sells what has risen too far.',
    decides: [
      'It looks for the company that is the furthest from where it began the day.',
      'It buys it if it fell and sells it if it rose, three round lots at a time.',
      'After news it waits until the price has gone too far, and then goes against it.',
    ],
    means: 'It is one of those who bring a price back. It is slow about it.',
  },
  'highlark-growth': {
    does: 'Buys the fastest climbers at any price.',
    decides: [
      'Every two minutes or so it buys what has risen the most on the day.',
      'Good news makes it buy at once. Bad news it does not answer.',
    ],
    means: 'It pushes up what is up already. It rarely sells.',
  },
  'stonemere-bank': {
    does: 'Hides large orders of its clients in small slices.',
    decides: [
      'It is given an order of a hundred to several hundred round lots in one company.',
      'It trades it six at a time, every four seconds, so that nobody sees how large it is.',
    ],
    means:
      'If the same side keeps coming in one company, in even pieces, it is likely working for a client.',
  },
  'umberline-insurance': {
    does: 'Buys a little when it is calm. Sells when fear rises.',
    decides: [
      'It buys small pieces for as long as the mood is not bad.',
      'When the mood turns to fear it sells instead.',
      'Bad news about a company makes it leave within a minute.',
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
      'When it owes, it sells to pay back.',
      'When the mood is bad it sells what falls.',
      'If it is worth too little for what it owes, the exchange sells for it.',
    ],
    means:
      'When it is forced to sell, prices fall for no other reason. That can be a chance to buy.',
  },
  'nightwhistle-quant': {
    does: 'Picks a new strategy every day and tells no one.',
    decides: [
      'At the open it chooses: go with moves, go against them, or neither.',
      'Then it trades a company at a time, four round lots every two seconds.',
    ],
    means: 'What worked against it yesterday may not today.',
  },
  'tidewall-state-fund': {
    does: 'Trades once or twice a day. Everyone notices.',
    decides: [
      'Now and then it decides on one company.',
      'It trades five hundred round lots of it, twenty-five every two seconds.',
    ],
    means:
      'When a quiet company suddenly runs one way for a minute with no news, look for this one.',
  },
};

export function characterOf(id: string): Character | undefined {
  return kCharacters[id];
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

/** Every firm by its id, in the exchange's order: what a page has before their figures come. */
export const kNames: Readonly<Record<string, readonly [string, Firm['kind']]>> = {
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
  const kind = kNames[trader]?.[1];
  return kind === undefined
    ? undefined
    : kind === 'market_maker' || kind === 'high_speed'
      ? 'makers'
      : 'firms';
}
