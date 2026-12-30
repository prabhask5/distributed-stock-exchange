// How figures are written (§ Website). Prices come from the exchange as decimal strings and
// are shown with the decimals they came with, never through a float that could change them.

const kThousands = /\B(?=(\d{3})+(?!\d))/g;

/** `1234567` as `1,234,567`. */
export function quantity(value: number): string {
  return String(Math.trunc(value)).replace(kThousands, ',');
}

/** A price as it came, with thousands marked and at least two decimals: `1,872.50`. */
export function price(value: string | undefined): string {
  if (value === undefined || value === '') {
    return '–';
  }
  const [whole = '0', decimals = ''] = value.split('.');
  return `${whole.replace(kThousands, ',')}.${decimals.padEnd(2, '0')}`;
}

/** A sum of money to the cent: `$100,000.00`. */
export function money(value: string | number | undefined): string {
  if (value === undefined) {
    return '–';
  }
  const amount = typeof value === 'number' ? value : Number(value);
  const sign = amount < 0 ? '−' : '';
  const [whole = '0', cents = '00'] = Math.abs(amount).toFixed(2).split('.');
  return `${sign}$${whole.replace(kThousands, ',')}.${cents}`;
}

/** A share of one as `+2.63%`, `−0.40%`; what rounds to nothing has no sign. */
export function ratio(value: number): string {
  const text = Math.abs(value * 100).toFixed(2);
  const sign = Number(text) === 0 ? '' : value > 0 ? '+' : '−';
  return `${sign}${text}%`;
}

export interface Change {
  /** `+1.25`, `−0.40`, `0.00`. */
  amount: string;
  /** `+2.63%`. */
  percent: string;
  direction: 'up' | 'down' | 'flat';
}

/** Where `last` stands against `from` (the previous close). */
export function change(last: string | undefined, from: string | undefined): Change | undefined {
  if (last === undefined || from === undefined || Number(from) === 0) {
    return undefined;
  }
  const decimals = Math.max(2, (last.split('.')[1] ?? '').length);
  const difference = Number(last) - Number(from);
  const direction = difference > 0 ? 'up' : difference < 0 ? 'down' : 'flat';
  const sign = direction === 'up' ? '+' : direction === 'down' ? '−' : '';
  return {
    amount: `${sign}${Math.abs(difference).toFixed(decimals)}`,
    percent: ratio(difference / Number(from)),
    direction,
  };
}

export interface Stand {
  price: string | undefined;
  /** Nothing has traded today: the price is the one the day before closed at. */
  closed: boolean;
  /** Since the day before closed. */
  moved: Change | undefined;
}

/**
 * Where a symbol stands: at its last trade of the day, and until there is one at the close of the
 * day before. All of it is from the same figures, the newest there are: a last price of an earlier
 * day against today's previous close would be a change that never was.
 */
export function stand(figures: { last?: string; previous_close?: string } | undefined): Stand {
  const { last, previous_close: close } = figures ?? {};
  return {
    price: last ?? close,
    closed: last === undefined && close !== undefined,
    moved: change(last, close),
  };
}

/** The time of day of an exchange's time, in the reader's own zone: `14:30:05`. */
export function clock(time: string): string {
  const at = new Date(time);
  const two = (part: number) => String(part).padStart(2, '0');
  return `${two(at.getHours())}:${two(at.getMinutes())}:${two(at.getSeconds())}`;
}

/** An exchange's time in seconds for the chart, whose scale knows no time zones: moved by the
 * reader's own, so that it reads as the clock on the tape does. By the zone's offset now for all
 * of them, because times that jump back in autumn are not in order. */
export function onTheClock(time: string, offsetMinutes = new Date().getTimezoneOffset()): number {
  return Math.floor(new Date(time).getTime() / 1000) - offsetMinutes * 60;
}

/** How long from `nowMs` until an exchange's time: `6 h 30 min`, `4 min 12 s`, `9 s`, or `a moment`. */
export function until(time: string, nowMs: number): string {
  const seconds = Math.round((new Date(time).getTime() - nowMs) / 1000);
  if (seconds <= 0) {
    return 'a moment';
  }
  const hours = Math.floor(seconds / 3600);
  const minutes = Math.floor((seconds % 3600) / 60);
  if (hours > 0) {
    return minutes === 0 ? `${hours} h` : `${hours} h ${minutes} min`;
  }
  return minutes > 0 ? `${minutes} min ${seconds % 60} s` : `${seconds} s`;
}

export type Ticks = readonly { from: string; tick: string }[];

/** The tick a price moves by at `at`, from an instrument's table (`from` ascending). */
export function tickAt(ticks: Ticks, at: number): string {
  let tick = ticks[0]?.tick ?? '0.01';
  for (const step of ticks) {
    if (at >= Number(step.from)) {
      tick = step.tick;
    }
  }
  return tick;
}

/** `value` moved by `steps` ticks, onto the grid, written with the tick's decimals. */
export function stepPrice(value: string, steps: number, ticks: Ticks): string {
  const now = Number(value) || 0;
  // Going down from the first price of a band, the tick is that of the band below.
  const tick = tickAt(ticks, steps < 0 ? Math.max(0, now - 1e-9) : now);
  const decimals = (tick.split('.')[1] ?? '').length;
  const scale = 10 ** decimals;
  const unit = Math.round(Number(tick) * scale);
  // In ticks, and onto the grid first: a price typed between two ticks moves to the next
  // one in the direction asked. The small allowance is for what a binary fraction is off by.
  const ticksNow = (now * scale) / unit;
  const from =
    steps > 0
      ? Math.floor(ticksNow + 1e-6)
      : steps < 0
        ? Math.ceil(ticksNow - 1e-6)
        : Math.round(ticksNow);
  return ((Math.max(1, from + steps) * unit) / scale).toFixed(Math.max(2, decimals));
}

const kPhases: Record<string, string> = {
  closed: 'Closed',
  pre_open: 'Pre-open',
  continuous: 'Open',
  closing_call: 'Closing auction',
  paused: 'Paused',
  halted: 'Halted',
};

export function phaseName(phase: string): string {
  return kPhases[phase] ?? phase;
}

const kNext: Record<string, string> = {
  closed: 'Opens',
  pre_open: 'Opening auction',
  continuous: 'Closing auction',
  closing_call: 'Closes',
  paused: 'Reopens',
};

/** What comes after a phase, as said before its time; `undefined` where no time is known. */
export function nextName(phase: string): string | undefined {
  return kNext[phase];
}

/** A short time given in microseconds: `74 µs`, `2.2 ms`, `1.3 s`. */
export function duration(microseconds: number): string {
  if (microseconds < 1000) {
    const shown = microseconds < 9.95 ? microseconds.toFixed(1) : Math.round(microseconds);
    return `${shown} µs`;
  }
  const [value, unit] =
    microseconds < 999_950 ? [microseconds / 1000, 'ms'] : [microseconds / 1_000_000, 's'];
  return `${value < 10 ? value.toFixed(1) : Math.round(value)} ${unit}`;
}

/** What is left until an exchange's time, as a clock counts down: `12:05`, `1:02:09`, `0:00`. */
export function countdown(time: string, nowMs: number): string {
  const seconds = Math.max(0, Math.ceil((new Date(time).getTime() - nowMs) / 1000));
  const two = (part: number) => String(part).padStart(2, '0');
  const [hours, minutes] = [Math.floor(seconds / 3600), Math.floor((seconds % 3600) / 60)];
  return hours > 0
    ? `${hours}:${two(minutes)}:${two(seconds % 60)}`
    : `${minutes}:${two(seconds % 60)}`;
}
