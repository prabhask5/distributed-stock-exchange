// How fast the exchange is (§ Website): what goes through it now and went through it in the last
// hour, how far everybody is from it, and the last races. All of it is measured, none of it is a
// demonstration.

import type { Traders } from '@dse/api';
import { useEffect } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { duration, quantity } from '../../format';
import { follow } from '../../router';
import { Empty } from '../../ui';
import { FirmMark } from '../firms/FirmMark';
import { along } from '../world/race';
import { RaceList } from '../world/Race';
import { Time } from '../world/Time';
import css from './speed.module.css';

/** How far each firm is from the exchange: the nearest first, and the small traders as one. */
function Distances({ traders }: { traders: Traders['traders'] }) {
  const firms = traders.filter((one) => !one.small).sort((a, b) => a.distance_us - b.distance_us);
  const small = traders.filter((one) => one.small).sort((a, b) => a.distance_us - b.distance_us);
  const middle = small[Math.floor(small.length / 2)];
  const last = Math.max(...traders.map((one) => one.distance_us), 1);
  return (
    <ul class={css.distances}>
      {firms.map((one) => (
        <li key={one.id}>
          <FirmMark id={one.id} size={20} />
          <a href={`/traders/${one.id}`} onClick={(event) => follow(event, `/traders/${one.id}`)}>
            {one.name}
          </a>
          <i aria-hidden="true">
            <b style={{ left: `${along(one.distance_us, last) * 100}%` }} />
          </i>
          <em>{duration(one.distance_us)}</em>
        </li>
      ))}
      {middle !== undefined && (
        <li>
          <FirmMark id={middle.id} size={20} />
          <span>Small traders, about</span>
          <i aria-hidden="true">
            <b style={{ left: `${along(middle.distance_us, last) * 100}%` }} />
          </i>
          <em>{duration(middle.distance_us)}</em>
        </li>
      )}
    </ul>
  );
}

export function Speed() {
  const { value: speed, failed } = usePolled(api.speed, undefined, 15_000);
  const { value: topology } = usePolled(api.topology, undefined, 2_000);
  const { value: traders } = usePolled(api.traders, undefined, 60_000);
  const { value: races, failed: noRaces } = usePolled(() => api.races(), undefined, 5_000);
  useEffect(() => {
    document.title = 'DSE - Speed';
  }, []);
  const engines = topology?.nodes.filter((node) => node.kind === 'engine') ?? [];
  const now = engines.reduce((sum, node) => sum + node.messages_per_second, 0);
  const middle = Math.max(0, ...engines.map((node) => node.ack_p50_us ?? 0));
  const slow = Math.max(0, ...engines.map((node) => node.ack_p99_us ?? 0));
  const minutes = speed?.minutes ?? [];
  const last = minutes.at(-1);
  const answered = minutes.filter((one) => one.ack_p50_us !== undefined);
  return (
    <div class={css.speed}>
      <h1>Speed</h1>
      <dl class={css.figures}>
        <div>
          <dt>Messages a second</dt>
          <dd>{topology === undefined ? '–' : quantity(now)}</dd>
        </div>
        <div>
          <dt>An order is answered in</dt>
          <dd>{middle === 0 ? '–' : duration(middle)}</dd>
        </div>
        <div>
          <dt>99 of 100 within</dt>
          <dd>{slow === 0 ? '–' : duration(slow)}</dd>
        </div>
        <div>
          <dt>Races in the last minute</dt>
          <dd>{last === undefined ? '–' : quantity(last.races)}</dd>
        </div>
      </dl>
      {speed === undefined ? (
        <Empty>{failed ? 'The last hour could not be loaded.' : 'Loading the last hour…'}</Empty>
      ) : (
        <div class={css.two}>
          <section>
            <h2>Messages a second, last hour</h2>
            <div class={css.line}>
              <Time
                points={minutes.map((one) => ({ time: one.time, value: one.messages_per_second }))}
                label="Messages a second"
                say={(at) => quantity(Math.round(at))}
                waiting="The line begins with the second minute."
                hours
              />
            </div>
          </section>
          <section>
            <h2>How long an order waits for its answer, last hour</h2>
            <div class={css.line}>
              <Time
                points={answered.map((one) => ({ time: one.time, value: one.ack_p50_us ?? 0 }))}
                label="Time to answer an order"
                say={duration}
                waiting="The line begins with the second minute."
                hours
              />
            </div>
          </section>
        </div>
      )}
      <div class={css.two}>
        <section>
          <h2>Races</h2>
          <p class={css.note}>
            When a price stands wrong for a moment, whoever sees it runs. The market maker runs too,
            to take its order away.
          </p>
          <RaceList races={races} failed={noRaces} />
        </section>
        <section>
          <h2>How far away everybody is</h2>
          <p class={css.note}>
            How long an order takes from the one who sends it to the exchange. Firms pay to be next
            door; each step to the right here is ten times further.
          </p>
          {traders === undefined || traders.traders.length === 0 ? (
            <Empty>Nobody is simulated on this exchange.</Empty>
          ) : (
            <Distances traders={traders.traders} />
          )}
        </section>
      </div>
      <p class={css.note}>
        Matching itself is a small part of it: an engine takes about 0.1 µs to match an order. The
        rest is the way to it and back, and writing the order down before it is answered.
      </p>
    </div>
  );
}
