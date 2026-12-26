// What the parts of the trade screen share: which symbol it is on, and the price a click
// on the book hands to the ticket.

import { computed, signal } from '@preact/signals';
import { instruments, phases } from '../../data/store';
import { route } from '../../router';

const kRemembered = 'dse.symbol';

function remembered(): string | undefined {
  try {
    return localStorage.getItem(kRemembered) ?? undefined;
  } catch {
    // A browser that keeps nothing for the site: the first symbol it is, every time.
    return undefined;
  }
}

/** The instrument the screen is on: the address's, else the last one looked at, else the first. */
export const instrument = computed(() => {
  const at = route.value;
  const wanted = at.screen === 'trade' ? (at.symbol ?? remembered()) : undefined;
  const all = instruments.value;
  return all.find((one) => one.symbol === wanted) ?? all[0];
});

export function remember(symbol: string): void {
  try {
    localStorage.setItem(kRemembered, symbol);
  } catch {
    // Nothing is kept; nothing depends on it.
  }
}

/** The phase the instrument is in, and until when: its own (a pause, a halt) before its market's. */
export const session = computed(() => {
  const one = instrument.value;
  if (one === undefined) {
    return undefined;
  }
  const known = phases.value;
  const own = known[`${one.market}/${one.symbol}`];
  // It is told once more when it trades with the rest again: from then on it is as its market is.
  const said = own?.phase === 'paused' || own?.phase === 'halted' ? own : known[one.market];
  return said === undefined
    ? { phase: one.phase, until: undefined }
    : { phase: said.phase, until: said.until };
});

export const phase = computed(() => session.value?.phase);

/** The time, to the second: what a countdown counts from. */
export const nowMs = signal(Date.now());
setInterval(() => (nowMs.value = Date.now()), 1000);

/** The parts of the trade screen that a phone shows one at a time. */
export type Pane = 'chart' | 'book' | 'ticket' | 'blotter';
export const pane = signal<Pane>('chart');

/** A price picked on the book, for the ticket to take. */
export const picked = signal<{ price: string; side: 'buy' | 'sell' } | undefined>(undefined);
