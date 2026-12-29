// A figure over time as a line (§ Website): which of its points are shown, and where.

export type Range = 'day' | 'week' | 'month' | 'all';

export interface Point {
  time: string;
  value: number;
}

export const kWidth = 1000;

/** Where each point is across, by its time, and how high: in a box `kWidth` wide. */
export function placed(points: readonly Point[], height: number, withZero: boolean) {
  const times = points.map((point) => Date.parse(point.time));
  const values = points.map((point) => point.value);
  const first = times[0] ?? 0;
  const length = Math.max(1, (times.at(-1) ?? 0) - first);
  const low = Math.min(...values, ...(withZero ? [0] : []));
  const high = Math.max(...values, ...(withZero ? [0] : []));
  const range = high - low || 1;
  const down = (value: number) => 4 + (1 - (value - low) / range) * (height - 8);
  return {
    low,
    high,
    zero: down(0),
    at: points.map((point, i) => ({
      x: (((times[i] ?? first) - first) / length) * kWidth,
      y: down(point.value),
    })),
  };
}

const kDays: Readonly<Record<Range, number>> = { day: 1, week: 7, month: 30, all: Infinity };

/** The points within the range, with the last one from before it to begin with. */
export function within<T extends { time: string }>(
  points: readonly T[],
  range: Range,
  nowMs: number,
): readonly T[] {
  const from = nowMs - kDays[range] * 86_400_000;
  const first = points.findIndex((point) => Date.parse(point.time) >= from);
  return first < 0 ? points.slice(-1) : points.slice(Math.max(0, first - 1));
}
