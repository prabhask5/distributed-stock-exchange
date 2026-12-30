// A race in slow motion (§ Website): who ran for a price that was wrong for a moment, when each of
// them arrived, and who got it. What took a few millionths of a second is drawn over three seconds.

import type { Races } from '@dse/api';
import { useState } from 'preact/hooks';
import { duration, price } from '../../format';
import { follow } from '../../router';
import { Button, Empty } from '../../ui';
import { FirmMark } from '../firms/FirmMark';
import { along, outcome, type RaceOf } from './race';
import { since } from './words';
import css from './world.module.css';

/** How long the last of them takes to arrive in the picture. */
const kSeconds = 3;

function Race({ race }: { race: RaceOf }) {
  const [turn, setTurn] = useState(0);
  const last = Math.max(...race.runners.map((runner) => runner.microseconds));
  return (
    <article class={css.race} aria-label={`A race for ${race.symbol}`}>
      <header>
        <p>
          <a href={`/s/${race.symbol}`} onClick={(event) => follow(event, `/s/${race.symbol}`)}>
            {race.symbol}
          </a>{' '}
          {race.side === 'buy' ? 'was offered too cheaply' : 'was bid too much'} at{' '}
          {price(race.price)}. <span class={css.when}>{since(race.time, Date.now())}</span>
        </p>
        <Button kind="quiet" onClick={() => setTurn(turn + 1)}>
          Again
        </Button>
      </header>
      <ol key={`${race.time}${turn}`}>
        {race.runners.map((runner, i) => {
          const part = along(runner.microseconds, last);
          const to = `/traders/${runner.trader}`;
          return (
            <li key={`${runner.trader}${i}`} data-won={runner.won}>
              <FirmMark id={runner.trader} size={20} />
              <a href={to} onClick={(event) => follow(event, to)}>
                {runner.name}
              </a>
              <i aria-hidden="true">
                <b
                  style={{
                    width: `${part * 100}%`,
                    animationDuration: `${part * kSeconds}s`,
                  }}
                />
              </i>
              <em>{duration(runner.microseconds)}</em>
              <span>{outcome(runner, race.side)}</span>
            </li>
          );
        })}
      </ol>
    </article>
  );
}

export function RaceList({
  races,
  failed,
  most = 8,
}: {
  races: Races | undefined;
  failed: boolean;
  most?: number;
}) {
  const [chosen, setChosen] = useState<string>();
  const all = races?.races.slice(0, most) ?? [];
  const race = all.find((one) => one.time === chosen) ?? all[0];
  if (race === undefined) {
    return (
      <Empty>
        {races === undefined && !failed
          ? 'Loading the races…'
          : 'No race yet. There is one when a price stands wrong for a moment.'}
      </Empty>
    );
  }
  return (
    <div class={css.races}>
      <Race key={race.time} race={race} />
      <ul aria-label="The last races">
        {all.map((one) => (
          <li key={one.time}>
            <button type="button" aria-pressed={one === race} onClick={() => setChosen(one.time)}>
              <b>{one.symbol}</b> {one.runners.length} ran,{' '}
              {one.runners.find((runner) => runner.won)?.name ?? 'nobody'} won{' '}
              <span class={css.when}>{since(one.time, Date.now())}</span>
            </button>
          </li>
        ))}
      </ul>
    </div>
  );
}
