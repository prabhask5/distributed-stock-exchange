// The tape (§ Website): each print as it happens, newest first, coloured and arrowed by who
// crossed the spread.

import { stats, tapes } from '../../data/store';
import { clock, price, quantity } from '../../format';
import { Empty } from '../../ui';
import { instrument } from './state';
import { ofToday } from './today';
import css from './trade.module.css';

/** Prints shown: what fits a tall window; the page keeps more. */
const kShown = 60;

const kConditions: Record<string, string> = {
  opening_cross: 'Open',
  closing_cross: 'Close',
  reopening_cross: 'Reopen',
};

export function Tape() {
  const one = instrument.value;
  const prints =
    one === undefined
      ? []
      : ofToday(tapes.value[one.symbol] ?? [], stats.value[one.symbol]?.volume);
  return (
    <section class={css.tape} aria-label="Trades">
      <div class={css.tapeHead} aria-hidden="true">
        <span>Time</span>
        <span>Price</span>
        <span>Shares</span>
      </div>
      {prints.length === 0 ? (
        <Empty>No trades yet today.</Empty>
      ) : (
        /* A list that scrolls is reached by the keyboard too. */
        <ol class={css.prints} tabIndex={0} aria-label="Trades, newest first">
          {prints.slice(0, kShown).map((print) => (
            <li key={print.trade_id} class={css.print}>
              <time dateTime={print.time}>{clock(print.time)}</time>
              <span class={print.aggressor === 'buy' ? css.bought : css.sold}>
                <span aria-hidden="true">{print.aggressor === 'buy' ? '▲ ' : '▼ '}</span>
                {price(print.price)}
              </span>
              <span>
                {quantity(print.quantity)}
                {kConditions[print.condition] !== undefined && (
                  <span class={css.cross}> {kConditions[print.condition]}</span>
                )}
              </span>
            </li>
          ))}
        </ol>
      )}
    </section>
  );
}
