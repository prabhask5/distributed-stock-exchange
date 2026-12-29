// The big board (§ Website): the first page. Every company on one wall, as large as it is worth
// and as green or red as its day; the index, the mood, and what is happening beside it.

import { useComputed } from '@preact/signals';
import { useEffect, useLayoutEffect, useMemo, useRef, useState } from 'preact/hooks';
import { instruments, phases, stats, want, world, type Instrument } from '../../data/store';
import { price, quantity, ratio } from '../../format';
import { follow, go } from '../../router';
import { Empty } from '../../ui';
import { Logo } from '../../ui/Logo';
import { Feed } from '../world/Feed';
import { moodName, shortMoney } from '../world/words';
import css from './board.module.css';
import { heat, kShort, tiles } from './treemap';

interface Company {
  symbol: string;
  name: string;
  sector: string;
  value: number;
}

function lastOf(instrument: Instrument): string | undefined {
  const now = stats.value[instrument.symbol];
  return now?.last ?? instrument.last ?? instrument.previous_close ?? instrument.reference_price;
}

/** How far it is from its last close, in percent. */
function changeOf(instrument: Instrument): number {
  const now = stats.value[instrument.symbol];
  const last = Number(now?.last ?? instrument.last ?? 0);
  const close = Number(now?.previous_close ?? instrument.previous_close ?? 0);
  return last > 0 && close > 0 ? (last / close - 1) * 100 : 0;
}

/** The size of an element, as it changes. */
function useSize<T extends HTMLElement>() {
  const ref = useRef<T>(null);
  const [size, setSize] = useState({ width: 0, height: 0 });
  useLayoutEffect(() => {
    const element = ref.current;
    if (element === null) {
      return undefined;
    }
    const measure = () => setSize({ width: element.clientWidth, height: element.clientHeight });
    const watcher = new ResizeObserver(measure);
    watcher.observe(element);
    measure();
    return () => watcher.disconnect();
  }, []);
  return { ref, ...size };
}

function Company({
  instrument,
  box,
}: {
  instrument: Instrument;
  box: { x: number; y: number; width: number; height: number };
}) {
  const { symbol } = instrument;
  const change = changeOf(instrument);
  const phase = phases.value[`${instrument.market}/${symbol}`]?.phase;
  const held = phase === 'paused' || phase === 'halted';
  const size = Math.min(30, Math.max(9, Math.min((box.width - 16) / 3.7, box.height / 3.2)));
  // What there is room for: the name first, then how it has gone, the price, and the sign.
  const line = size * 0.62 * 1.2;
  const left = box.height - 12 - size * 1.15;
  const room = {
    change: left >= line,
    price: left >= line * 2,
    logo: left >= line * 2 + Math.min(28, size),
  };
  const to = `/s/${symbol}`;
  return (
    <a
      class={css.tile}
      href={to}
      onClick={(event) => follow(event, to)}
      data-symbol={symbol}
      style={{
        left: `${box.x}px`,
        top: `${box.y}px`,
        width: `${box.width}px`,
        height: `${box.height}px`,
        background: heat(change),
        fontSize: `${size * 0.62}px`,
      }}
    >
      {room.logo && <Logo symbol={symbol} size={Math.min(28, size)} />}
      <b style={{ fontSize: `${size}px` }}>{symbol}</b>
      {room.change && <span>{ratio(change / 100)}</span>}
      {room.price && (
        <span class={css.price}>{price(lastOf(instrument))}</span>
      )}
      {held && <em>{phase === 'paused' ? 'Paused' : 'Halted'}</em>}
    </a>
  );
}

function Wall() {
  const { ref, width, height } = useSize<HTMLDivElement>();
  const listed = instruments.value.filter((one) => one.fund !== true);
  // Laid out by what they are worth when the page opens: tiles that crept about all day could not
  // be read.
  const sizes = useMemo(
    () => Object.fromEntries(listed.map((one) => [one.symbol, Number(lastOf(one) ?? 0)])),
    [listed.length],
  );
  const laid = useMemo(() => {
    if (width === 0 || height === 0) {
      return [];
    }
    const sectors = new Map<string, Company[]>();
    for (const one of listed) {
      const value = Math.max(1, sizes[one.symbol] ?? 1) * (one.shares ?? 1);
      sectors.set(one.sector, [
        ...(sectors.get(one.sector) ?? []),
        { symbol: one.symbol, name: one.name, sector: one.sector, value },
      ]);
    }
    const whole = [...sectors].map(([sector, companies]) => ({
      sector,
      companies: companies.sort((a, b) => b.value - a.value),
      value: 0,
    }));
    // Each a little larger than it is worth: the smallest can still be read and pressed.
    const least =
      Math.max(...listed.map((one) => (sizes[one.symbol] ?? 1) * (one.shares ?? 1))) / 14;
    for (const group of whole) {
      group.companies = group.companies.map((one) => ({ ...one, value: one.value + least }));
      group.value = group.companies.reduce((sum, one) => sum + one.value, 0);
    }
    whole.sort((a, b) => b.value - a.value);
    const kHead = 18;
    return tiles(whole, 0, 0, width, height).map((group) => ({
      ...group,
      companies: tiles(
        group.item.companies,
        group.x,
        group.y + kHead,
        group.width - 2,
        Math.max(0, group.height - kHead - 2),
      ),
    }));
  }, [listed.length, sizes, width, height]);
  const by = new Map(listed.map((one) => [one.symbol, one]));
  return (
    <div class={css.wall} ref={ref}>
      {laid.map((group) => (
        <section key={group.item.sector} aria-label={group.item.sector}>
          <h2 style={{ left: `${group.x}px`, top: `${group.y}px`, width: `${group.width}px` }}>
            {group.width < 170
              ? (kShort[group.item.sector] ?? group.item.sector)
              : group.item.sector}
          </h2>
          {group.companies.map(({ item, ...box }) => {
            const instrument = by.get(item.symbol);
            return instrument === undefined ? null : (
              <Company key={item.symbol} instrument={instrument} box={box} />
            );
          })}
        </section>
      ))}
    </div>
  );
}

/** A few figures as a line, without a scale: which way it went. */
export function Spark({ values, height = 48 }: { values: readonly number[]; height?: number }) {
  if (values.length < 2) {
    return <svg height={height} aria-hidden="true" />;
  }
  const low = Math.min(...values);
  const range = Math.max(...values) - low || 1;
  const points = values
    .map(
      (value, i) =>
        `${((i / (values.length - 1)) * 100).toFixed(2)},${(height - 3 - ((value - low) / range) * (height - 6)).toFixed(1)}`,
    )
    .join(' ');
  return (
    <svg
      class={css.spark}
      viewBox={`0 0 100 ${height}`}
      height={height}
      preserveAspectRatio="none"
      aria-hidden="true"
    >
      <polyline points={points} />
    </svg>
  );
}

export function Up({ percent }: { percent: string }) {
  const value = Number(percent);
  const way = value > 0 ? 'up' : value < 0 ? 'down' : 'flat';
  return (
    <span class={way === 'flat' ? undefined : css[way]}>
      {way === 'up' ? '▲ ' : way === 'down' ? '▼ ' : ''}
      {ratio(value / 100)}
    </span>
  );
}

function Figures() {
  const now = world.value;
  const trades = now?.trades ?? [];
  const recent = trades.slice(-5);
  const rate = recent.length === 0 ? 0 : recent.reduce((sum, one) => sum + one, 0) / recent.length;
  const mood = now?.mood.all ?? 0;
  return (
    <div class={css.figures}>
      <div class={css.index}>
        <span class={css.label}>All companies</span>
        <strong>
          {now === undefined ? '–' : price(now.index.value)}{' '}
          <small>{now !== undefined && <Up percent={now.index.change_percent} />}</small>
        </strong>
      </div>
      <Spark values={now?.trail ?? []} />
      <div>
        <span class={css.label}>Trades a second</span>
        <strong class={css.small}>{now === undefined ? '–' : quantity(Math.round(rate))}</strong>
      </div>
      <div class={css.wide}>
        <span class={css.label}>Traded a second</span>
        <strong class={css.small}>{now === undefined ? '–' : shortMoney(now.dollars)}</strong>
      </div>
      <div>
        <span class={css.label}>Mood</span>
        <strong class={css.small}>
          {now === undefined ? '–' : `${moodName(mood)} ${Math.round(50 + mood / 2)}`}
        </strong>
      </div>
    </div>
  );
}

/** Every company passing by, as on the tape of an exchange. Who asked for less motion has it still. */
function Tape() {
  const listed = instruments.value;
  const line = (again: boolean) => (
    <ul aria-hidden={again ? 'true' : undefined}>
      {listed.map((one) => {
        const change = changeOf(one);
        return (
          <li key={one.symbol}>
            <button type="button" tabIndex={-1} onClick={() => go(`/s/${one.symbol}`)}>
              <b>{one.symbol}</b>{' '}
              <span class={change >= 0 ? css.up : css.down}>
                {change >= 0 ? '▲' : '▼'} {price(lastOf(one))}
              </span>
            </button>
          </li>
        );
      })}
    </ul>
  );
  return (
    <div class={css.tape} aria-hidden="true">
      <div>
        {line(false)}
        {line(true)}
      </div>
    </div>
  );
}

export function Board() {
  const symbols = useComputed(() => instruments.value.map((one) => one.symbol)).value;
  const names = symbols.join(' ');
  const marketNames = [...new Set(instruments.value.map((one) => one.market))].join(' ');
  useEffect(() => {
    document.title = 'DSE - Big board';
  }, []);
  useEffect(() => want(['world']), []);
  // The figures of every company, and their pauses.
  useEffect(
    () =>
      names === ''
        ? undefined
        : want([
            ...names.split(' ').map((symbol) => `stats:${symbol}`),
            ...marketNames.split(' ').map((market) => `market:${market}`),
          ]),
    [names, marketNames],
  );
  return (
    <div class={css.board}>
      <h1 class="quiet">Big board</h1>
      <Tape />
      <Figures />
      {symbols.length === 0 ? <Empty>Connecting to the exchange…</Empty> : <Wall />}
      <aside class={css.feed} aria-label="What is happening">
        <Feed most={24} />
      </aside>
    </div>
  );
}
