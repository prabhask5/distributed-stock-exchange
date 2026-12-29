// The quick tour (§ Website): six stops over the trade screen, each about one thing on it, that end
// with what is behind the page and what the game is. Offered with the welcome, and in the account
// menu ever after.

import { signal } from '@preact/signals';
import { useEffect, useLayoutEffect, useRef, useState } from 'preact/hooks';
import { go, route } from '../router';
import { pane, type Pane } from '../screens/trade/state';
import { Button } from '../ui';
import { placeBeside, type Box } from './place';
import css from './shell.module.css';

interface Stop {
  /** What it is about: the element with this `data-tour`. */
  at: string;
  /** The part of the trade screen it is in, which a phone has to show. */
  pane?: Pane;
  title: string;
  text: string;
}

const kStops: readonly Stop[] = [
  {
    at: 'price',
    pane: 'chart',
    title: 'What it trades at',
    text: 'The price of the last trade, and how far that is from yesterday’s close. The badge beside it says which part of the trading day it is: the exchange opens and closes with an auction, like a real one.',
  },
  {
    at: 'book',
    pane: 'book',
    title: 'Who wants what',
    text: 'The order book. Sellers in red above, buyers in green below, the best prices in the middle. Press a price to put it in your order.',
  },
  {
    at: 'ticket',
    pane: 'ticket',
    title: 'Your move',
    text: 'Choose buy or sell, a price and how many shares. A market order trades at the best price there is; a limit order waits in the book for yours.',
  },
  {
    at: 'blotter',
    pane: 'blotter',
    title: 'What you have going',
    text: 'Orders that wait, what has traded, and the shares you own. An order can be changed or cancelled until it trades.',
  },
  {
    at: 'how-it-works',
    title: 'Behind the page',
    text: 'A gateway checks that you can pay, a matching engine writes your order down and matches it, and a data service keeps the record. “How it works” draws them as they run, and follows an order through them.',
  },
  {
    at: 'leaderboard',
    title: 'The game',
    text: 'Grow your $100,000. The leaderboard ranks everyone by return, today, over a week or a month, and of all time; the simulated traders are not on it.',
  },
];

const at = signal<number | undefined>(undefined);

/** From the first stop, on the trade screen. */
export function startTour(): void {
  if (route.value.screen !== 'trade') {
    go('/trade');
  }
  at.value = 0;
}

/** Lengths as CSS has them: Preact adds no unit to a number. */
function px<T extends object>(lengths: T): Record<string, string> {
  return Object.fromEntries(Object.entries(lengths).map(([name, at]) => [name, `${at}px`]));
}

/** `after`, or `before` when it says the same: then nothing is drawn anew. */
function same<T>(before: T, after: T): T {
  return JSON.stringify(before) === JSON.stringify(after) ? before : after;
}

/** How far around a thing its ring is. */
const kRing = 4;

/** Where the element's ring is, if it can be seen. */
function boxOf(name: string): Box | undefined {
  // What is in the bar of a wide window is behind More in a narrow one: the one that is in sight.
  const box = [...document.querySelectorAll(`[data-tour~="${name}"]`)]
    .map((element) => element.getBoundingClientRect())
    .find((one) => one.width > 0);
  return box === undefined || box.left >= innerWidth || box.right <= 0
    ? undefined
    : {
        left: box.left - kRing,
        top: box.top - kRing,
        width: box.width + 2 * kRing,
        height: box.height + 2 * kRing,
      };
}

export function Tour() {
  const number = at.value;
  const stop = number === undefined ? undefined : kStops[number];
  const card = useRef<HTMLDivElement>(null);
  const [spot, setSpot] = useState<Box>();
  const [corner, setCorner] = useState({ left: 0, top: 0 });

  useEffect(() => {
    if (stop?.pane !== undefined) {
      pane.value = stop.pane;
    }
  }, [stop]);

  useLayoutEffect(() => {
    if (stop === undefined) {
      return undefined;
    }
    const place = () => {
      const box = boxOf(stop.at);
      const size = card.current?.getBoundingClientRect() ?? { width: 0, height: 0 };
      const corner = placeBeside(box, size, { width: innerWidth, height: innerHeight });
      setSpot((before) => same(before, box));
      setCorner((before) => same(before, corner));
    };
    place();
    // A phone's pane is there a frame after it is asked for, and a screen that was only just gone
    // to finds its shape by and by.
    const soon = requestAnimationFrame(() => requestAnimationFrame(place));
    const again = setInterval(place, 200);
    card.current?.querySelector<HTMLElement>('[data-next]')?.focus();
    addEventListener('resize', place);
    return () => {
      cancelAnimationFrame(soon);
      clearInterval(again);
      removeEventListener('resize', place);
    };
  }, [stop]);

  if (number === undefined || stop === undefined) {
    return null;
  }
  const last = number === kStops.length - 1;
  const end = () => {
    at.value = undefined;
    pane.value = 'chart';
  };
  return (
    <div
      class={css.tour}
      onKeyDown={(event) => {
        if (event.key === 'Escape') {
          end();
        }
      }}
    >
      {spot !== undefined && <div class={css.spot} style={px(spot)} />}
      <div
        ref={card}
        class={css.stop}
        style={px(corner)}
        role="dialog"
        aria-modal="true"
        aria-label="Quick tour"
      >
        <p class={css.count}>
          {number + 1} of {kStops.length}
        </p>
        <h2>{stop.title}</h2>
        <p>{stop.text}</p>
        <div class={css.steps}>
          {last ? (
            <span />
          ) : (
            <Button kind="quiet" onClick={end}>
              Skip
            </Button>
          )}
          {number > 0 && <Button onClick={() => (at.value = number - 1)}>Back</Button>}
          <Button kind="primary" data-next onClick={() => (last ? end() : (at.value = number + 1))}>
            {last ? 'Start trading' : 'Next'}
          </Button>
        </div>
      </div>
    </div>
  );
}
