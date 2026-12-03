// The trade screen (spec 09). At a desk: the ticket to the left, the chart in the middle
// with the blotter under it, the book and the tape to the right. On a phone: one of them at
// a time, chosen at the bottom where a thumb is.

import { useEffect, useState } from 'preact/hooks';
import { me, want } from '../../data/store';
import { Blotter } from './Blotter';
import { Chart, type Interval } from './Chart';
import { Header } from './Header';
import { Ladder } from './Ladder';
import { instrument, remember } from './state';
import { Tape } from './Tape';
import { Ticket } from './Ticket';
import css from './trade.module.css';

const kPanes = [
  { id: 'chart', name: 'Chart' },
  { id: 'book', name: 'Book' },
  { id: 'ticket', name: 'Trade' },
  { id: 'blotter', name: 'Orders' },
] as const;

type Pane = (typeof kPanes)[number]['id'];

export function Trade() {
  const one = instrument.value;
  const who = me.value;
  const signedIn = who !== null && who !== undefined;
  const [interval, setInterval] = useState<Interval>('60');
  const [pane, setPane] = useState<Pane>('book');

  useEffect(() => {
    if (one === undefined) {
      return undefined;
    }
    remember(one.symbol);
    document.title = `${one.symbol} on the Distributed Stock Exchange`;
    return want([
      `book:${one.symbol}:20`,
      `trades:${one.symbol}`,
      `stats:${one.symbol}`,
      // A day's candle is made of the day's figures, which `stats` brings.
      ...(interval === '86400' ? [] : [`candles:${one.symbol}:${interval}`]),
      `market:${one.market}`,
      ...(signedIn ? ['account'] : []),
    ]);
  }, [one?.symbol, one?.market, interval, signedIn]);

  return (
    <div class={css.trade} data-pane={pane}>
      <Header />
      <Ticket />
      <Chart interval={interval} onInterval={setInterval} />
      <Blotter />
      <div class={css.side}>
        <Ladder />
        <Tape />
      </div>
      <nav class={css.panes} aria-label="Parts of the trade screen">
        {kPanes.map((each) => (
          <button
            key={each.id}
            type="button"
            aria-pressed={each.id === pane}
            onClick={() => setPane(each.id)}
          >
            {each.name}
          </button>
        ))}
      </nav>
    </div>
  );
}
