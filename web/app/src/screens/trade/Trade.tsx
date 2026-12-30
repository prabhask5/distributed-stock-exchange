// The trade screen (§ Website). At a desk: the ticket to the left, the chart in the middle
// with the blotter under it, the book and the tape to the right. On a phone: one of them at
// a time, the chart first, chosen at the bottom where a thumb is.

import { useEffect, useState } from 'preact/hooks';
import { kRecordedWithinMs, link, loadTape, me, returns, want } from '../../data/store';
import { Blotter } from './Blotter';
import { Chart, type Interval } from './Chart';
import { Header } from './Header';
import { Ladder } from './Ladder';
import { instrument, pane, remember, type Pane } from './state';
import { Tape } from './Tape';
import { Ticket } from './Ticket';
import { watch } from './watch';
import css from './trade.module.css';

const kPanes: readonly { id: Pane; name: string }[] = [
  { id: 'chart', name: 'Chart' },
  { id: 'book', name: 'Book' },
  { id: 'ticket', name: 'Trade' },
  { id: 'blotter', name: 'Orders' },
];

export function Trade() {
  const one = instrument.value;
  const who = me.value;
  const signedIn = who !== null && who !== undefined;
  const [interval, setInterval] = useState<Interval>('60');

  useEffect(() => {
    if (one === undefined) {
      return undefined;
    }
    remember(one.symbol);
    document.title = `DSE - ${one.symbol}`;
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

  // The book over time begins when the symbol is opened, whichever picture is looked at.
  useEffect(() => (one === undefined ? undefined : watch(one.symbol)), [one?.symbol]);

  const connection = returns.value;
  const followed = link.value === 'open';
  useEffect(() => {
    if (one === undefined) {
      return undefined;
    }
    // Without it the tape begins with the next print.
    const load = () => void loadTape(one.symbol).catch(() => undefined);
    load();
    const again = followed ? setTimeout(load, kRecordedWithinMs) : undefined;
    return () => clearTimeout(again);
  }, [one?.symbol, connection, followed]);

  return (
    <div class={css.trade} data-pane={pane.value}>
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
            aria-pressed={each.id === pane.value}
            onClick={() => (pane.value = each.id)}
          >
            {each.name}
          </button>
        ))}
      </nav>
    </div>
  );
}
