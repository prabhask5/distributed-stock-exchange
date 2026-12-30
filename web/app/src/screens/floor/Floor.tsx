// The floor (§ Website): the trading hall from above. The firms sit at desks, the small traders
// walk about, and every line is a trade that was made. Press anyone to see who it is.

import { useEffect, useRef, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import {
  breaking,
  instruments,
  moves,
  stats,
  want,
  world,
  type Instrument,
} from '../../data/store';
import { price } from '../../format';
import { follow } from '../../router';
import { Badge, Empty } from '../../ui';
import { tileOf } from '../../ui/Logo';
import { kShort } from '../board/treemap';
import { FirmMark } from '../firms/FirmMark';
import { characterOf, firmOf, kindName } from '../firms/firms';
import { Made } from '../firms/Made';
import { kSmall, smallKind } from '../firms/small';
import { Feed } from '../world/Feed';
import css from './floor.module.css';
import { Hall, type HallCompany } from './hall';

function companyOf(instrument: Instrument): HallCompany {
  const now = stats.value[instrument.symbol];
  const last = now?.last ?? instrument.last ?? instrument.previous_close ?? '';
  const close = Number(now?.previous_close ?? instrument.previous_close ?? 0);
  return {
    symbol: instrument.symbol,
    sector: instrument.sector,
    ...tileOf(instrument.symbol),
    last: price(last),
    change: close > 0 && Number(last) > 0 ? (Number(last) / close - 1) * 100 : 0,
  };
}

/** Who was pressed: what it is, what it has made, and the way to its page. */
function Chosen({ id, onClose }: { id: string; onClose: () => void }) {
  const { value } = usePolled(api.traders);
  const trader = value?.traders.find((one) => one.id === id);
  const kind = trader?.kind ?? firmOf(id)?.[1] ?? smallKind(id);
  const to = `/traders/${id}`;
  return (
    <div class={css.chosen} role="status">
      <FirmMark id={id} size={40} />
      <div>
        <a href={to} onClick={(event) => follow(event, to)}>
          {trader?.name ?? firmOf(id)?.[0] ?? 'A small trader'}
        </a>{' '}
        <Badge>{kindName(kind)}</Badge>
        <p>{characterOf(id, kind)?.does ?? kSmall[kind]?.does}</p>
        {trader !== undefined && (
          <p>
            Today <Made value={trader.made.day} />, all time <Made value={trader.made.all} />
          </p>
        )}
      </div>
      <button type="button" aria-label="Close" onClick={onClose}>
        ×
      </button>
    </div>
  );
}

function Picture({
  chosen,
  onChoose,
}: {
  chosen: string | undefined;
  onChoose: (id: string | undefined) => void;
}) {
  const box = useRef<HTMLDivElement>(null);
  const canvas = useRef<HTMLCanvasElement>(null);
  const hall = useRef<Hall | undefined>(undefined);
  const marked = useRef(chosen);
  marked.current = chosen;
  useEffect(() => {
    const element = canvas.current;
    const around = box.current;
    const pen = element?.getContext('2d');
    if (element === null || around === null || pen === null || pen === undefined) {
      return undefined;
    }
    const now = new Hall();
    hall.current = now;
    const calm = matchMedia('(prefers-reduced-motion: reduce)');
    let last = performance.now();
    let listedAt = 0;
    let told: string | undefined;
    let shaken = breaking.value?.id;
    let frame = 0;
    let placed = false;
    const draw = (at: number) => {
      frame = requestAnimationFrame(draw);
      // Who asked for less motion has a picture every second and a half, and nobody hops in it.
      if (calm.matches && at - last < 1500 && placed) {
        return;
      }
      const seconds = Math.min(calm.matches ? 1.5 : 0.1, (at - last) / 1000);
      last = at;
      if (at - listedAt > 500) {
        listedAt = at;
        now.list(
          instruments.value.filter((one) => one.fund !== true).map(companyOf),
          (sector) => kShort[sector] ?? sector,
        );
      }
      const second = moves.value.at(-1);
      if (second !== undefined && second.time !== told) {
        told = second.time;
        now.traded(second);
      }
      if (breaking.value !== undefined && breaking.value.id !== shaken) {
        shaken = breaking.value.id;
        now.shake(breaking.value.about.map((one) => one.symbol));
      }
      // Wider than a phone held upright: it is moved with a finger, and begins in the middle.
      const height = around.clientHeight;
      const width = Math.max(around.clientWidth, height * 1.2);
      const dots = Math.min(2, devicePixelRatio || 1);
      if (
        element.width !== Math.floor(width * dots) ||
        element.height !== Math.floor(height * dots)
      ) {
        element.width = Math.floor(width * dots);
        element.height = Math.floor(height * dots);
        element.style.width = `${width}px`;
        element.style.height = `${height}px`;
      }
      if (!placed && width > 0) {
        placed = true;
        around.scrollLeft = (width - around.clientWidth) / 2;
      }
      pen.setTransform(dots, 0, 0, dots, 0, 0);
      now.draw(pen, width, height, seconds, calm.matches, marked.current);
    };
    frame = requestAnimationFrame(draw);
    return () => cancelAnimationFrame(frame);
  }, []);
  return (
    <div
      class={css.picture}
      ref={box}
      role="group"
      aria-label="The hall, which can be moved sideways where it is wider than the screen"
      tabIndex={0}
    >
      <canvas
        ref={canvas}
        role="img"
        aria-label="The trading hall: firms at desks along two walls, small traders on foot, and a post for each industry"
        onClick={(event) => {
          const place = event.currentTarget.getBoundingClientRect();
          onChoose(hall.current?.at(event.clientX - place.left, event.clientY - place.top));
        }}
      />
    </div>
  );
}

export function Floor() {
  const [chosen, setChosen] = useState<string>();
  const symbols = instruments.value.map((one) => one.symbol).join(' ');
  useEffect(() => {
    document.title = 'DSE - Floor';
  }, []);
  useEffect(() => want(['world', 'world:trades']), []);
  useEffect(
    () =>
      symbols === '' ? undefined : want(symbols.split(' ').map((symbol) => `stats:${symbol}`)),
    [symbols],
  );
  return (
    <div class={css.floor}>
      <h1 class="quiet">Floor</h1>
      <div class={css.hall}>
        {world.value === undefined ? (
          <Empty>Connecting to the exchange…</Empty>
        ) : (
          <Picture chosen={chosen} onChoose={setChosen} />
        )}
        {chosen === undefined ? (
          <p class={css.key}>
            Firms sit at the desks, small traders walk the floor. A line is a trade: green buys, red
            sells. Press anyone, or see{' '}
            <a href="/traders" onClick={(event) => follow(event, '/traders')}>
              all of them
            </a>
            .
          </p>
        ) : (
          <Chosen key={chosen} id={chosen} onClose={() => setChosen(undefined)} />
        )}
      </div>
      <aside class={css.feed} aria-label="What is happening">
        <Feed most={24} />
      </aside>
    </div>
  );
}
