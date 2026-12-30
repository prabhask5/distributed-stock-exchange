// A figure over time (§ Website): one line, its ends and its extremes said, and what it was at the
// moment under the pointer or the arrow keys.

import { useState } from 'preact/hooks';
import { clock } from '../../format';
import { kWidth, placed, type Point } from './line';
import css from './world.module.css';

function day(time: string): string {
  return new Date(time).toLocaleDateString(undefined, { day: 'numeric', month: 'short' });
}

function moment(time: string): string {
  return new Date(time).toLocaleString(undefined, {
    day: 'numeric',
    month: 'short',
    hour: '2-digit',
    minute: '2-digit',
  });
}

export function Time({
  points,
  label,
  say,
  height = 160,
  withZero = false,
  hours = false,
  waiting = 'There is a line here once a trading day has gone by.',
}: {
  points: readonly Point[];
  label: string;
  /** A value in words. */
  say: (value: number) => string;
  height?: number;
  /** Money made: the line of nothing is in the picture. */
  withZero?: boolean;
  /** It is a matter of hours: its beginning is a time of day. */
  hours?: boolean;
  /** What stands here while there is no line yet. */
  waiting?: string;
}) {
  const [chosen, setChosen] = useState<number>();
  if (points.length < 2) {
    return <p class={css.waiting}>{waiting}</p>;
  }
  const { low, high, zero, at } = placed(points, height, withZero);
  const line = at.map(({ x, y }) => `${x.toFixed(1)},${y.toFixed(1)}`).join(' ');
  const floor = withZero ? zero : height;
  const point = chosen === undefined ? undefined : points[chosen];
  const place = chosen === undefined ? undefined : at[chosen];
  const nearest = (event: PointerEvent) => {
    const box = (event.currentTarget as Element).getBoundingClientRect();
    const x = ((event.clientX - box.left) / box.width) * kWidth;
    setChosen(
      at.reduce(
        (best, one, i) => (Math.abs(one.x - x) < Math.abs((at[best]?.x ?? 0) - x) ? i : best),
        0,
      ),
    );
  };
  const onKey = (event: KeyboardEvent) => {
    const step = event.key === 'ArrowRight' ? 1 : event.key === 'ArrowLeft' ? -1 : 0;
    if (step !== 0) {
      event.preventDefault();
      setChosen(Math.min(points.length - 1, Math.max(0, (chosen ?? points.length - 1) + step)));
    }
  };
  const last = points.at(-1);
  return (
    <figure class={css.time} style={{ margin: 0 }}>
      <svg
        viewBox={`0 0 ${kWidth} ${height}`}
        height={height}
        preserveAspectRatio="none"
        role="img"
        aria-label={`${label}: ${say(last?.value ?? 0)} now, between ${say(low)} and ${say(high)}`}
        tabIndex={0}
        onPointerMove={nearest}
        onPointerDown={nearest}
        onPointerLeave={() => setChosen(undefined)}
        onKeyDown={onKey}
        onBlur={() => setChosen(undefined)}
      >
        {withZero && <path class={css.zero} d={`M0 ${zero}H${kWidth}`} />}
        <polygon class={css.fill} points={`0,${floor} ${line} ${kWidth},${floor}`} />
        <polyline class={css.line} points={line} />
        {place !== undefined && <path class={css.at} d={`M${place.x} 0V${height}`} />}
      </svg>
      <span class={css.scale} style={{ top: '0' }}>
        {say(high)}
      </span>
      <span class={css.scale} style={{ top: `${height - 16}px` }}>
        {say(low)}
      </span>
      {point !== undefined && place !== undefined && (
        <span
          class={css.tip}
          role="status"
          style={{
            left: `${place.x / 10}%`,
            transform: `translateX(${place.x > kWidth / 2 ? '-105%' : '5%'})`,
          }}
        >
          <b>{say(point.value)}</b> {moment(point.time)}
        </span>
      )}
      <figcaption class={css.ends}>
        <span>{hours ? clock(points[0]?.time ?? '').slice(0, 5) : day(points[0]?.time ?? '')}</span>
        <span>Now</span>
      </figcaption>
    </figure>
  );
}
