// The book over time (§ Website): every price at which somebody waits as light, brighter for more
// shares, and every trade as a mark on it. Time goes to the right, prices go up.

import { token } from '@dse/tokens';
import { useEffect, useRef, useState } from 'preact/hooks';
import { tapes } from '../../data/store';
import { price, tickAt } from '../../format';
import { extent, kFirstMs, kKeptMs, kLookMs, light, looksAt } from './depth';
import { instrument } from './state';
import css from './trade.module.css';

/** Room for the prices at the right, in pixels. */
const kScale = 64;

function draw(canvas: HTMLCanvasElement, symbol: string): boolean {
  const pen = canvas.getContext('2d');
  const box = canvas.getBoundingClientRect();
  const all = looksAt(symbol);
  const shown = extent(all);
  if (pen === null || shown === undefined || box.width < 1) {
    return false;
  }
  const dots = devicePixelRatio;
  if (canvas.width !== Math.round(box.width * dots)) {
    canvas.width = Math.round(box.width * dots);
  }
  if (canvas.height !== Math.round(box.height * dots)) {
    canvas.height = Math.round(box.height * dots);
  }
  pen.setTransform(dots, 0, 0, dots, 0, 0);
  pen.clearRect(0, 0, box.width, box.height);
  const wide = box.width - kScale;
  const end = all.at(-1)?.at ?? 0;
  // It fills the picture from its first moment, and is of two minutes in the end.
  const long = Math.min(kKeptMs, Math.max(kFirstMs, end - (all[0]?.at ?? end)));
  const across = (at: number) => wide - ((end - at) / long) * wide;
  const up = (at: number) => ((shown.high - at) / (shown.high - shown.low)) * box.height;
  const step = Number(tickAt(instrument.peek()?.ticks ?? [], (shown.high + shown.low) / 2));
  const tall = Math.max(1.5, (step / (shown.high - shown.low)) * box.height);
  all.forEach(({ at, bids, asks }, i) => {
    // As the book was until it was looked at again.
    const x = across(at);
    const column = Math.ceil(across(all[i + 1]?.at ?? at + kLookMs) - x) + 0.5;
    for (const [levels, colour] of [
      [bids, token('up')],
      [asks, token('down')],
    ] as const) {
      pen.fillStyle = colour;
      for (const level of levels) {
        pen.globalAlpha = light(level.quantity, shown.most);
        pen.fillRect(x, up(Number(level.price)) - tall / 2, column, tall);
      }
    }
  });
  pen.globalAlpha = 1;
  // What traded: up for a buyer who did not wait, down for a seller.
  const start = all[0]?.at ?? end;
  pen.fillStyle = token('text');
  pen.strokeStyle = token('ground');
  for (const print of tapes.peek()[symbol] ?? []) {
    const at = Date.parse(print.time);
    if (at < start || at > end) {
      continue;
    }
    const size = Math.min(9, 2.5 + Math.sqrt(print.quantity) / 6);
    const x = across(at);
    const y = up(Number(print.price));
    const way = print.aggressor === 'buy' ? -1 : 1;
    pen.beginPath();
    pen.moveTo(x, y + way * size);
    pen.lineTo(x - size * 0.8, y - way * size * 0.6);
    pen.lineTo(x + size * 0.8, y - way * size * 0.6);
    pen.closePath();
    pen.fill();
    pen.stroke();
  }
  // The prices, about every fifty pixels.
  pen.fillStyle = token('text-dim');
  pen.font = `11px ${token('font')}`;
  pen.textBaseline = 'middle';
  const marks = Math.max(2, Math.floor(box.height / 50));
  for (let i = 0; i < marks; i += 1) {
    const at = shown.high - ((i + 0.5) / marks) * (shown.high - shown.low);
    pen.fillText(price(at.toFixed(at < 1 ? 4 : 2)), wide + 8, up(at));
  }
  return true;
}

export function Depth() {
  const symbol = instrument.value?.symbol;
  const canvas = useRef<HTMLCanvasElement>(null);
  const [seen, setSeen] = useState(false);
  useEffect(() => {
    if (symbol === undefined) {
      return undefined;
    }
    setSeen(false);
    const again = () => canvas.current !== null && setSeen(draw(canvas.current, symbol));
    again();
    const every = setInterval(again, kLookMs);
    return () => clearInterval(every);
  }, [symbol]);
  return (
    <>
      <canvas
        class={css.depthPicture}
        ref={canvas}
        role="img"
        aria-label={`The book of ${symbol ?? 'the symbol'} over the last two minutes. The book itself is beside the chart, in figures.`}
      />
      {!seen && <p class={css.chartSays}>The picture begins as soon as somebody quotes.</p>}
    </>
  );
}
