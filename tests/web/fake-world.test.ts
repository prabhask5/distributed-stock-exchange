// The stand-in exchange of the browser tests says of its world what the contract allows (§ Web API).

import { conforms, conformsTo } from '../../web/packages/api/src/index';
import * as fake from '../fakes/exchange/world.mjs';

const kNow = '2026-12-02T14:30:00.000000Z';
const kFirms: [string, string, string, number, string, number][] = [
  ['halden-pryce', 'Halden Pryce', 'market_maker', 5, '1.00', 2],
];

it('speaks the contract', () => {
  expect(conforms('server', fake.worldOf(kNow, true))).toBe(true);
  expect(conforms('server', fake.worldOf(kNow, false))).toBe(true);
  expect(conforms('server', fake.tradesOf(kNow, true))).toBe(true);
  const bodies = {
    Traders: fake.tradersOf(kNow, kFirms),
    TraderPage: fake.traderOf(kNow, kFirms, 'small-011'),
    News: fake.newsOf(kNow, [['QUILO', '', '', '', '48.20', '48.62']], true),
    Companies: fake.companiesOf(kNow, [['QUILO', '', '', '', '48.20', '48.62']]),
    Races: fake.racesOf(kNow, undefined, true),
    Speed: fake.speedOf(kNow),
    Movers: fake.moversOf('QUILO', 60, kFirms),
    ExchangeHistory: fake.exchangeHistoryOf(kNow, kFirms),
    AccountHistory: fake.accountHistoryOf(kNow),
    Stories: fake.storiesOf(),
  };
  for (const [name, body] of Object.entries(bodies) as [keyof typeof bodies, unknown][]) {
    expect(conformsTo(name, body), name).toBe(true);
  }
});
