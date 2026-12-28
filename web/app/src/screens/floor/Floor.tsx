// The floor (§ Website): who trades what, by the second, over the last five minutes: a lane for
// each simulated firm and one for people, for the company that moves the most, another, or all.

import { useEffect, useMemo, useState } from 'preact/hooks';
import { api } from '../../data/http';
import type { FloorView } from '../../data/protocol';
import { usePolled } from '../../data/polled';
import {
  fills,
  floorNews,
  floors,
  instruments,
  link,
  markets,
  me,
  phases,
  want,
} from '../../data/store';
import { change, price, quantity, until } from '../../format';
import { follow } from '../../router';
import { Empty, Moved, Select } from '../../ui';
import { Logo } from '../../ui/Logo';
import { FirmMark } from '../firms/FirmMark';
import { kindName, kNames } from '../firms/firms';
import { across, bar, bars, fullOf, heightOf, kSeconds, line } from './draw';
import { ago, movedBy, said } from './events';
import css from './floor.module.css';

const kEvery = '*';
const kMoving = 'moving';

function sum(values: readonly number[]): number {
  return values.reduce((all, one) => all + one, 0);
}

/** How many seconds before the newest of `view` a time was. */
function backOf(view: FloorView, time: string): number {
  return Math.floor(Date.parse(view.time) / 1000) - Math.floor(Date.parse(time) / 1000);
}

function Lane({
  name,
  under,
  mark,
  count,
  children,
}: {
  name: string;
  under: string;
  mark: preact.ComponentChildren;
  count: preact.ComponentChildren;
  children: preact.ComponentChildren;
}) {
  return (
    <li class={css.lane}>
      <div class={css.who}>
        {mark}
        <span class={css.text}>
          <b>{name}</b>
          <span class={css.faint}>{under}</span>
        </span>
      </div>
      {children}
      <div class={css.count}>{count}</div>
    </li>
  );
}

function Drawing({
  label,
  movedAt,
  children,
}: {
  label: string;
  movedAt: number | undefined;
  children: preact.ComponentChildren;
}) {
  return (
    <svg
      class={css.drawing}
      viewBox="0 0 1000 100"
      preserveAspectRatio="none"
      role="img"
      aria-label={label}
    >
      {children}
      {movedAt !== undefined && <path class={css.moved} d={`M${across(movedAt)} 0V100`} />}
    </svg>
  );
}

/** Whether a time on the axis at `left` percent keeps clear of the words about the move at `label`,
 * which reach to either side of it as far as it is from the ends. */
function isClear(left: number, label: number | undefined): boolean {
  if (label === undefined) {
    return true;
  }
  const [words, time] = innerWidth < 700 ? [28, 11] : [12, 5];
  const from = label - (label / 100) * words;
  return left > from + words || left + time < from;
}

/** What the firm that trades at the bells alone waits for. */
function waitsFor(market: string | undefined): string {
  const phase = market === undefined ? undefined : phases.value[market];
  const bell =
    phase?.phase === 'continuous' || phase?.phase === 'closing_call' ? 'closing' : 'opening';
  // Until the auction begins, which is when it sends its orders.
  const soon =
    phase?.until !== undefined && (phase.phase === 'continuous' || phase.phase === 'closed')
      ? `, in ${until(phase.until, Date.now())}`
      : '';
  return `Waits for the ${bell} bell${soon}`;
}

function Lanes({ view, market }: { view: FloorView; market: string | undefined }) {
  const all = view.of === kEvery;
  const moving = floorNews.value?.moving;
  const moved =
    moving?.symbol === view.of &&
    moving.moved_at !== undefined &&
    moving.moved_percent !== undefined
      ? { back: backOf(view, moving.moved_at), words: movedBy(moving.moved_percent) }
      : undefined;
  const movedAt =
    moved !== undefined && moved.back >= 0 && moved.back < kSeconds ? moved.back : undefined;
  const full = fullOf(view.sides);
  const drawn = useMemo(
    () =>
      view.sides.map((side) => ({
        firm: side.firm,
        up: bars(side.bought, full, true),
        down: bars(side.sold, full, false),
        bought: sum(side.bought),
        sold: sum(side.sold),
        trades: sum(side.trades),
      })),
    [view],
  );
  const own = fills.value
    .filter((fill) => all || fill.symbol === view.of)
    .map((fill) => ({
      back: backOf(view, fill.time),
      buy: fill.side === 'buy',
      dollars: Number(fill.last_price ?? 0) * (fill.last_quantity ?? 0),
    }))
    .filter((fill) => fill.back >= 0 && fill.back < kSeconds);
  const minutes = Array.from({ length: 5 }, (_, i) => {
    const newest = Math.floor(Date.parse(view.time) / 1000);
    const at = Math.floor(newest / 60) * 60 - i * 60;
    const when = new Date(at * 1000);
    return {
      left: across(newest - at) / 10,
      text: `${String(when.getHours()).padStart(2, '0')}:${String(when.getMinutes()).padStart(2, '0')}`,
    };
  });
  const label = movedAt === undefined ? undefined : across(movedAt) / 10;
  const last = view.prices.at(-1);
  return (
    <ul class={css.lanes}>
      {!all && (
        <Lane
          name={view.of}
          under="Price"
          mark={<Logo symbol={view.of} size={28} />}
          count={
            <>
              <b>{price(last)}</b>
              <Moved change={change(last, view.prices[0])} part="percent" />
            </>
          }
        >
          <Drawing label={`The price of ${view.of} over five minutes`} movedAt={movedAt}>
            {view.prices.length > 1 && <polyline class={css.price} points={line(view.prices)} />}
          </Drawing>
        </Lane>
      )}
      {drawn.map((side) => {
        const known = side.firm === undefined ? undefined : kNames[side.firm];
        const name = side.firm === undefined ? 'People' : (known?.[0] ?? side.firm);
        const under =
          side.firm === undefined ? 'You in amber' : known === undefined ? '' : kindName(known[1]);
        return (
          <Lane
            key={side.firm ?? 'people'}
            name={name}
            under={under}
            mark={<FirmMark id={side.firm} size={28} />}
            count={
              <>
                <b>{quantity(side.trades)}</b>
                <span class={css.faint}>{side.trades === 1 ? 'trade' : 'trades'}</span>
              </>
            }
          >
            {known?.[1] === 'auctions' && side.trades === 0 ? (
              <p class={css.waits}>{waitsFor(market)}</p>
            ) : (
              <Drawing
                label={`${name}: ${side.trades} trades, $${quantity(side.bought)} bought and $${quantity(side.sold)} sold`}
                movedAt={movedAt}
              >
                <path class={css.middle} d="M0 50H1000" />
                <path class={css.bought} d={side.up} />
                <path class={css.sold} d={side.down} />
                {side.firm === undefined &&
                  own.map((fill, i) => (
                    <path
                      key={i}
                      class={css.own}
                      d={bar(fill.back, heightOf(fill.dollars, full), fill.buy, 4)}
                    />
                  ))}
              </Drawing>
            )}
          </Lane>
        );
      })}
      <li class={css.axis} aria-hidden="true">
        <span />
        <span class={css.times}>
          {minutes
            .filter(({ left }) => left >= 0 && left < 94 && isClear(left, label))
            .map(({ left, text }) => (
              <span key={text} style={{ left: `${left}%` }}>
                {text}
              </span>
            ))}
          {label !== undefined && (
            <span
              class={css.movedBy}
              style={{
                left: `${label}%`,
                transform: `translateX(${-Math.min(100, Math.max(0, label))}%)`,
              }}
            >
              {view.of} {moved?.words}
            </span>
          )}
        </span>
      </li>
    </ul>
  );
}

function Happened({ now }: { now: string | undefined }) {
  const events = floorNews.value?.events ?? [];
  return (
    <aside class={css.happened} aria-labelledby="happened">
      <h2 id="happened">What just happened</h2>
      {events.length === 0 ? (
        <Empty>Nothing out of the ordinary in the last few minutes.</Empty>
      ) : (
        <ul>
          {events.map((event) => {
            const to = `/traders/${event.firm}`;
            return (
              <li key={`${event.time}-${event.firm}-${event.symbol ?? ''}`}>
                <FirmMark id={event.firm} size={24} />
                <p>
                  <a href={to} onClick={(click) => follow(click, to)}>
                    {kNames[event.firm]?.[0] ?? event.firm}
                  </a>{' '}
                  {said(event)}
                  {now !== undefined && <span class={css.faint}>{ago(event.time, now)}</span>}
                </p>
              </li>
            );
          })}
        </ul>
      )}
    </aside>
  );
}

export function Floor() {
  const [chosen, setChosen] = useState<string>(kMoving);
  const { value: firms } = usePolled(api.firms);
  const moving = floorNews.value?.moving?.symbol;
  const of = chosen === kMoving ? (moving ?? kEvery) : chosen;
  // Every company together has the first market's bells: they ring at one time on most exchanges.
  const market =
    instruments.value.find((one) => one.symbol === of)?.market ?? markets.value[0]?.name;
  useEffect(() => {
    document.title = 'DSE - Floor';
  }, []);
  // The account too, for the visitor's own trades.
  const signedIn = me.value !== null && me.value !== undefined;
  useEffect(() => want(['floor', ...(signedIn ? ['account'] : [])]), [signedIn]);
  // Not before the news has said which one moves the most: that is a floor nobody asked for.
  const known = floorNews.value !== undefined || chosen !== kMoving;
  useEffect(
    () =>
      known
        ? want([`floor:${of}`, ...(market === undefined ? [] : [`market:${market}`])])
        : undefined,
    [known, of, market],
  );
  const view = floors.value[of];
  if (firms !== undefined && firms.firms.length === 0) {
    return (
      <div class={css.none}>
        <h1>Floor</h1>
        <Empty>Nobody is simulated on this exchange, so there are no firms to watch.</Empty>
      </div>
    );
  }
  return (
    <div class={css.floor}>
      <div>
        <header class={css.head}>
          <div>
            <h1>Floor</h1>
            <p>The last 5 minutes. One bar is one second: bought above the line, sold below.</p>
          </div>
          <div class={css.pick}>
            <Select
              bare
              label="Company"
              chosen={chosen}
              onChoose={setChosen}
              options={[
                {
                  id: kMoving,
                  name: moving === undefined ? 'Moving most' : `${moving}, moving most`,
                },
                { id: kEvery, name: 'All companies' },
                ...instruments.value.map((one) => ({
                  id: one.symbol,
                  name: `${one.symbol}, ${one.name}`,
                })),
              ]}
            />
          </div>
        </header>
        {view === undefined ? (
          <Empty>
            {link.value === 'open' ? 'Loading the floor…' : 'Connecting to the exchange…'}
          </Empty>
        ) : (
          <Lanes view={view} market={market} />
        )}
      </div>
      <Happened now={view?.time} />
    </div>
  );
}
