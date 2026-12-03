// The head of the trade screen (spec 09): which symbol, where it trades now and against
// yesterday, what phase its market is in, and the day's figures.

import { instruments, stats } from '../../data/store';
import { change, phaseName, price, quantity } from '../../format';
import { go } from '../../router';
import { Badge, Moved, tone } from '../../ui';
import { instrument, phase } from './state';
import css from './trade.module.css';

function Figure({ label, value }: { label: string; value: string }) {
  return (
    <div class={css.figure}>
      <dt>{label}</dt>
      <dd>{value}</dd>
    </div>
  );
}

export function Header() {
  const one = instrument.value;
  if (one === undefined) {
    return <header class={css.header} aria-busy="true" />;
  }
  const day = stats.value[one.symbol];
  const last = day?.last ?? one.last;
  const moved = change(last, day?.previous_close ?? one.previous_close);
  const now = phase.value ?? one.phase;
  return (
    <header class={css.header}>
      <div class={css.symbol}>
        <label class="quiet" for="symbol">
          Symbol
        </label>
        <select
          id="symbol"
          class={css.switch}
          value={one.symbol}
          onChange={(event) => go(`/s/${event.currentTarget.value}`)}
        >
          {instruments.value.map((each) => (
            <option key={each.symbol} value={each.symbol}>
              {each.symbol}
            </option>
          ))}
        </select>
        <span class={css.company}>{one.name}</span>
      </div>
      <div class={css.last}>
        <span class={`${css.price} ${tone(moved?.direction)}`} data-testid="last">
          {price(last)}
        </span>
        <Moved change={moved} />
      </div>
      <Badge
        tone={
          now === 'continuous' ? 'live' : now === 'halted' || now === 'paused' ? 'alarm' : 'plain'
        }
      >
        {phaseName(now)}
      </Badge>
      <dl class={css.figures}>
        <Figure label="Open" value={price(day?.open)} />
        <Figure label="High" value={price(day?.high)} />
        <Figure label="Low" value={price(day?.low)} />
        <Figure label="Volume" value={day === undefined ? '–' : quantity(day.volume)} />
        <Figure
          label="Bands"
          value={`${price(day?.lower_band ?? one.lower_band)} to ${price(day?.upper_band ?? one.upper_band)}`}
        />
      </dl>
    </header>
  );
}
