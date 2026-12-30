// Looks at the book of the symbol that is open again and again, for the picture of it over time.

import { effect } from '@preact/signals';
import type { Book } from '../../data/protocol';
import { books, tapes } from '../../data/store';
import { kLookMs, look } from './depth';

/** Looks at the book of `symbol` for as long as the returned function has not been called. */
export function watch(symbol: string): () => void {
  let now: Book | undefined;
  const stop = effect(() => {
    now = books.value[symbol];
  });
  const every = setInterval(() => {
    if (now !== undefined) {
      look(now, Date.now(), tapes.peek()[symbol]);
    }
  }, kLookMs);
  return () => {
    clearInterval(every);
    stop();
  };
}
