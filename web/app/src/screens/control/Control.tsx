// The control room (§ Website): how the exchange is running, in figures: trades and orders a
// second, how fast they are matched, who trades, where the money goes, and how all of that has
// gone over the days that are kept.

import { useEffect, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { instruments, moves, want, world } from '../../data/store';
import { duration, quantity } from '../../format';
import { follow } from '../../router';
import { Choice, Empty } from '../../ui';
import { Spark } from '../board/Board';
import { heat, kShort } from '../board/treemap';
import { FirmMark } from '../firms/FirmMark';
import { firmOf, groupOf, kindName, type Group } from '../firms/firms';
import { within, type Range } from '../world/line';
import { Ranges } from '../world/Range';
import { Time } from '../world/Time';
import { moodName, shortMoney, signedMoney } from '../world/words';
import css from './control.module.css';

const kGroups: readonly (readonly [Group, string])[] = [
  ['makers', 'Makers'],
  ['firms', 'Big firms'],
  ['small', 'Small traders'],
];

/** How many values of a figure are shown. */
const kTrail = 60;

/** The last values of a figure that is asked for again and again. */
function useTrail(of: number | undefined): readonly number[] {
  const [trail, setTrail] = useState<readonly number[]>([]);
  useEffect(() => {
    if (of !== undefined) {
      setTrail((before) => [...before, of].slice(-kTrail));
    }
  }, [of]);
  return trail;
}

function Bars({ values }: { values: readonly number[] }) {
  const most = Math.max(1, ...values);
  // A minute's worth across, the newest at the right.
  const wide = 100 / kTrail;
  const from = 100 - values.length * wide;
  const path = values
    .map((value, i) => {
      const height = (value / most) * 46;
      return `M${(from + i * wide).toFixed(2)} ${(48 - height).toFixed(1)}h${(wide * 0.75).toFixed(2)}v${height.toFixed(1)}h${(-wide * 0.75).toFixed(2)}z`;
    })
    .join('');
  return (
    <svg class={css.bars} viewBox="0 0 100 48" preserveAspectRatio="none" aria-hidden="true">
      <path d={path} />
    </svg>
  );
}

/** Who trades, over the last minute: the busiest first. */
function Who() {
  const trades = new Map<string, number>();
  for (const second of moves.value) {
    for (const move of second.moves) {
      const who = move.trader.startsWith('small-') ? 'small' : move.trader;
      trades.set(who, (trades.get(who) ?? 0) + move.trades);
    }
  }
  const all = [...trades].sort((a, b) => b[1] - a[1]).slice(0, 11);
  const most = Math.max(1, ...all.map(([, count]) => count));
  if (all.length === 0) {
    return <Empty>Nobody has traded yet.</Empty>;
  }
  return (
    <ul class={css.who}>
      {all.map(([id, count]) => (
        <li key={id}>
          <FirmMark
            id={id === 'small' ? 'small-001' : id === 'people' ? undefined : id}
            size={18}
          />
          <span>
            {id === 'small'
              ? '120 small traders'
              : id === 'people'
                ? 'People'
                : (firmOf(id)?.[0] ?? id)}
          </span>
          <i aria-hidden="true">
            <b style={{ width: `${(count / most) * 100}%` }} />
          </i>
          <em>{quantity(count)}</em>
        </li>
      ))}
    </ul>
  );
}

/** Money into and out of each industry over the last minute, by who. */
function Flows() {
  const sectorOf = new Map(instruments.value.map((one) => [one.symbol, one.sector]));
  const sectors = [
    ...new Set(instruments.value.filter((one) => one.fund !== true).map((one) => one.sector)),
  ].sort();
  const flow = new Map<string, number>();
  for (const second of moves.value) {
    for (const move of second.moves) {
      const group = groupOf(move.trader);
      const sector = sectorOf.get(move.symbol);
      if (group !== undefined && sector !== undefined) {
        const key = `${group}/${sector}`;
        flow.set(key, (flow.get(key) ?? 0) + move.net);
      }
    }
  }
  // Each against the largest of its own kind: what is much for small traders is little for a firm.
  const most = Object.fromEntries(
    kGroups.map(([group]) => [
      group,
      Math.max(1, ...sectors.map((sector) => Math.abs(flow.get(`${group}/${sector}`) ?? 0))),
    ]),
  );
  return (
    <table class={css.flows}>
      <thead>
        <tr>
          <td />
          {kGroups.map(([group, name]) => (
            <th key={group} scope="col">
              {name}
            </th>
          ))}
        </tr>
      </thead>
      <tbody>
        {sectors.map((sector) => (
          <tr key={sector}>
            <th scope="row">{kShort[sector] ?? sector}</th>
            {kGroups.map(([group]) => {
              const value = flow.get(`${group}/${sector}`) ?? 0;
              return (
                <td key={group} style={{ background: heat((value / (most[group] ?? 1)) * 7) }}>
                  {signedMoney(value)}
                </td>
              );
            })}
          </tr>
        ))}
      </tbody>
    </table>
  );
}

type Figure = 'trades' | 'dollars' | 'index' | 'with_people';
const kFigures = [
  { id: 'trades', name: 'Trades a day' },
  { id: 'dollars', name: 'Traded a day' },
  { id: 'index', name: 'Index' },
  { id: 'with_people', name: 'With people' },
] as const;

/** The exchange by the trading day, for as long as days are kept. */
function OverTime() {
  const { value, failed } = usePolled(api.exchangeHistory);
  const [range, setRange] = useState<Range>('all');
  const [figure, setFigure] = useState<Figure>('trades');
  const nowMs = Date.now();
  if (value === undefined) {
    return <Empty>{failed ? 'The history could not be loaded.' : 'Loading the history…'}</Empty>;
  }
  // The day that goes on has not all of its trades yet: it is in the index and not in the counts.
  const days = figure === 'index' ? value.days : value.days.slice(0, -1);
  const points = within(days, range, nowMs).map((day) => ({
    time: day.time,
    value: Number(day[figure]),
  }));
  const kinds = value.kinds
    .map((kind) => {
      const shown = within(kind.history, range, nowMs);
      const from = range === 'all' ? 0 : Number(shown[0]?.made ?? 0);
      return { ...kind, gained: Number(kind.history.at(-1)?.made ?? 0) - from };
    })
    .sort((a, b) => b.gained - a.gained);
  const most = Math.max(1, ...kinds.map((kind) => Math.abs(kind.gained)));
  return (
    <>
      <div class={css.controls}>
        <Choice label="Figure" options={kFigures} chosen={figure} onChoose={setFigure} />
        <Ranges chosen={range} onChoose={setRange} />
      </div>
      <Time
        points={points}
        label={kFigures.find((one) => one.id === figure)?.name ?? ''}
        say={(at) =>
          figure === 'dollars'
            ? shortMoney(at)
            : figure === 'index'
              ? at.toFixed(2)
              : quantity(Math.round(at))
        }
        height={180}
      />
      <h2>What each kind of trader has made</h2>
      <ul class={css.kinds}>
        {kinds.map((kind) => (
          <li key={kind.kind}>
            <span>
              {kindName(kind.kind)}
              {kind.traders > 1 && <small> {kind.traders}</small>}
            </span>
            <i aria-hidden="true">
              <b
                class={kind.gained >= 0 ? css.right : css.left}
                style={{ width: `${(Math.abs(kind.gained) / most) * 50}%` }}
              />
            </i>
            <em class={kind.gained > 0.5 ? css.up : kind.gained < -0.5 ? css.down : undefined}>
              {signedMoney(kind.gained)}
            </em>
          </li>
        ))}
      </ul>
    </>
  );
}

export function Control() {
  const now = world.value;
  const { value: topology } = usePolled(api.topology, undefined, 2_000);
  const engines = topology?.nodes.filter((node) => node.kind === 'engine') ?? [];
  const handled = engines.reduce((sum, node) => sum + node.messages_per_second, 0);
  const acks = engines.flatMap((node) => (node.ack_p50_us === undefined ? [] : [node.ack_p50_us]));
  const answer = acks.length === 0 ? undefined : Math.max(...acks);
  const orders = useTrail(topology === undefined ? undefined : handled);
  const answers = useTrail(answer);
  // They are counted from when the page is opened, up to a minute.
  const seconds = moves.value.length;
  const seen = seconds >= 60 ? 'last minute' : `last ${seconds} s`;
  useEffect(() => {
    document.title = 'DSE - Control room';
  }, []);
  useEffect(() => want(['world', 'world:trades']), []);
  return (
    <div class={css.control}>
      <h1 class="quiet">Control room</h1>
      <section>
        <h2>Trades a second</h2>
        <strong>{now === undefined ? '–' : quantity(now.trades.at(-1) ?? 0)}</strong>
        <Bars values={now?.trades ?? []} />
      </section>
      <section>
        <h2>Messages a second into the engines</h2>
        <strong>{topology === undefined ? '–' : quantity(handled)}</strong>
        <Bars values={orders} />
      </section>
      <section>
        <h2>Time to answer an order</h2>
        <strong>{answer === undefined ? '–' : duration(answer)}</strong>
        <Spark values={answers} />
      </section>
      <section>
        <h2>Mood, from fear to greed</h2>
        <strong>
          {now === undefined
            ? '–'
            : `${moodName(now.mood.all)} ${Math.round(50 + now.mood.all / 2)}`}
        </strong>
        <i class={css.gauge} aria-hidden="true">
          <b style={{ left: `${50 + (now?.mood.all ?? 0) / 2}%` }} />
        </i>
        <p>
          Firms: {moodName(now?.mood.firms ?? 0).toLowerCase()}. Small traders:{' '}
          {moodName(now?.mood.small ?? 0).toLowerCase()}.
        </p>
      </section>
      <section class={css.half}>
        <h2>Money in and out of each industry, {seen}</h2>
        <Flows />
      </section>
      <section class={css.half}>
        <h2>Who is trading, {seen}</h2>
        <Who />
      </section>
      <section class={css.whole}>
        <h2>Over time</h2>
        <OverTime />
      </section>
      <p class={css.whole}>
        What runs all this is on{' '}
        <a href="/how-it-works" onClick={(event) => follow(event, '/how-it-works')}>
          How it works
        </a>
        .
      </p>
    </div>
  );
}
