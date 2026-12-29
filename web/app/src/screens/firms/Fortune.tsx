// What a trader, or the visitor, has made over time (§ Website): over a day, a week, a month or
// since the beginning, as a line, for as long as the exchange keeps its days.

import type { TraderPage } from '@dse/api';
import { useState } from 'preact/hooks';
import { within, type Range } from '../world/line';
import { Ranges } from '../world/Range';
import { Time } from '../world/Time';
import { signedMoney } from '../world/words';
import css from './firms.module.css';
import { Made } from './Made';

export function Fortune({
  made,
  history,
  who,
}: {
  made: TraderPage['trader']['made'];
  history: TraderPage['history'];
  who: string;
}) {
  const [range, setRange] = useState<Range>('all');
  const points = within(history, range, Date.now()).map((point) => ({
    time: point.time,
    value: Number(point.made),
  }));
  return (
    <section class={css.fortune} aria-label={`What ${who} made over time`}>
      <header>
        <h2>Made over time</h2>
        <Ranges chosen={range} onChoose={setRange} />
      </header>
      <p class={css.large}>
        <Made value={made[range]} cents />
      </p>
      <Time points={points} label={`Made by ${who}`} say={signedMoney} withZero />
    </section>
  );
}
