// The simulated firms in words (§ Website): what each does, said as the simulator does it
// (docs/architecture/simulator.md). Their names, their kinds and their figures are the exchange's.

import type { Firms } from '@dse/api';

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
};

export function kindName(kind: Firm['kind']): string {
  return kKinds[kind];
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
};

/** A firm's share of the exchange's trades, in percent: `36%`, `2.9%`, `under 0.1%`. */
export function shareOf(trades: number, all: number): string {
  const share = all === 0 ? 0 : (trades / all) * 100;
  if (share === 0) {
    return '0%';
  }
  return share < 0.1 ? 'under 0.1%' : `${share.toFixed(share < 10 ? 1 : 0)}%`;
}
