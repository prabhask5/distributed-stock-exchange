// The chart (§ Website): candles and volume of the symbol, the last one moving as it is made.
// The library draws on a canvas; it is loaded with this screen, not with the page.

import { effect } from '@preact/signals';
import { token } from '@dse/tokens';
import type { Trade } from '@dse/api';
import type { CandlestickData, HistogramData, UTCTimestamp } from 'lightweight-charts';
import { useEffect, useRef, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { candles, returns, stats, tapes } from '../../data/store';
import { onTheClock } from '../../format';
import { Choice } from '../../ui';
import { Depth } from './Depth';
import { instrument } from './state';
import css from './trade.module.css';

const kIntervals = [
  { id: '1', name: '1s' },
  { id: '60', name: '1m' },
  { id: '300', name: '5m' },
  { id: '3600', name: '1h' },
  { id: '86400', name: '1D' },
] as const;

/** A day's candle has no channel of its own: it is the day's figures. */
const kDay: Interval = '86400';

const kCrosses: Record<string, string> = {
  opening_cross: 'Open',
  closing_cross: 'Close',
  reopening_cross: 'Reopen',
};

const kViews = [
  { id: 'price', name: 'Price' },
  { id: 'depth', name: 'Book over time' },
] as const;
type View = (typeof kViews)[number]['id'];

export type Interval = (typeof kIntervals)[number]['id'];

interface Bar {
  time: string;
  open: string;
  high: string;
  low: string;
  close: string;
  volume: number;
}

/** How wide a candle is with the gap after it, in pixels: wider when there are few. */
const kWidth = 8;
/** Room kept free at the right, before the prices, in pixels. */
const kAhead = 16;
/** Candles left of the chart's edge below which the ones before them are asked for. */
const kEarly = 20;

/** Whether these are days that are dates, and not days of some hours with a time of their own. */
function areDates(bars: readonly Bar[], interval: Interval): boolean {
  return interval === kDay && bars.every((bar) => bar.time.includes('T00:00:00'));
}

/**
 * Where a candle is on the chart: by the reader's clock, and by its date where the days are dates. It
 * is one or the other for all of a chart: a day that begins at midnight elsewhere is no date among
 * days of four hours, and would stand among them in the wrong place.
 */
function place(time: string, dates: boolean): UTCTimestamp {
  return onTheClock(time, dates ? 0 : undefined) as UTCTimestamp;
}

/**
 * A symbol's newest candles, oldest first: at least `count`, or all there are. A page has few of
 * them, so it may take several; one that does not come leaves the chart shorter, not empty.
 */
async function newest(symbol: string, interval: Interval, count: number) {
  let page = await api.candles(symbol, Number(interval));
  const bars: Bar[] = [...page.candles].reverse();
  while (page.next !== undefined && bars.length < count) {
    try {
      page = await api.candles(symbol, Number(interval), page.next);
    } catch {
      break;
    }
    bars.unshift(...[...page.candles].reverse());
  }
  return { bars, next: page.next };
}

function candle(bar: Bar, dates: boolean): CandlestickData<UTCTimestamp> {
  return {
    time: place(bar.time, dates),
    open: Number(bar.open),
    high: Number(bar.high),
    low: Number(bar.low),
    close: Number(bar.close),
  };
}

function volume(bar: Bar, dates: boolean, up: string, down: string): HistogramData<UTCTimestamp> {
  return {
    time: place(bar.time, dates),
    value: bar.volume,
    color: Number(bar.close) >= Number(bar.open) ? up : down,
  };
}

interface Drawn {
  /** The newest bar drawn. */
  last: () => Bar | undefined;
  /** Draws the bar that is being made: the newest one anew, or the one after it. */
  make: (bar: Bar) => void;
  /** Marks the auctions among these prints on the candles they fell in. */
  mark: (prints: readonly Trade[]) => void;
  remove: () => void;
}

/**
 * The candle that is being made: the channel's, or for a day the day's figures. Those do not say
 * when the day began, which the exchange's history does: `day` is the newest one it has.
 */
function making(symbol: string, interval: Interval, day: Bar | undefined): Bar | undefined {
  if (interval !== kDay) {
    return candles.value[`${symbol}:${interval}`];
  }
  const now = stats.value[symbol];
  if (
    now?.open === undefined ||
    now.high === undefined ||
    now.low === undefined ||
    now.last === undefined ||
    day === undefined ||
    // Another day's, or behind the history.
    Number(now.open) !== Number(day.open) ||
    now.volume < day.volume
  ) {
    return undefined;
  }
  return {
    time: day.time,
    open: now.open,
    high: now.high,
    low: now.low,
    close: now.last,
    volume: now.volume,
  };
}

export function Chart({
  interval,
  onInterval,
}: {
  interval: Interval;
  onInterval: (interval: Interval) => void;
}) {
  const symbol = instrument.value?.symbol;
  const box = useRef<HTMLDivElement>(null);
  const drawn = useRef<Drawn | undefined>(undefined);
  const [view, setView] = useState<View>('price');
  const [state, setState] = useState<'loading' | 'ready' | 'empty' | 'failed'>('loading');
  // The candles made while the connection was away are in the history.
  const connection = returns.value;
  /** Counts the days that began while the chart is open: they are in the history too. */
  const [days, setDays] = useState(0);

  useEffect(() => {
    const element = box.current;
    if (symbol === undefined || element === null) {
      return undefined;
    }
    let gone = false;
    setState('loading');
    const up = token('up');
    const down = token('down');
    const wanted = Math.ceil(element.clientWidth / kWidth);
    void Promise.all([import('lightweight-charts'), newest(symbol, interval, wanted)])
      .then(([charts, history]) => {
        if (gone) {
          return;
        }
        const { bars } = history;
        const dates = areDates(bars, interval);
        const chart = charts.createChart(element, {
          autoSize: true,
          layout: {
            background: { color: 'transparent' },
            textColor: token('text-dim'),
            fontFamily: token('font'),
            fontSize: 11,
            // The library's logo comes with a style element it adds to the page, which the
            // content security policy refuses. The attribution its licence asks for is
            // the link beside the candle lengths.
            attributionLogo: false,
          },
          grid: { vertLines: { color: token('rule') }, horzLines: { color: token('rule') } },
          rightPriceScale: { borderColor: token('rule') },
          timeScale: {
            borderColor: token('rule'),
            // Days shorter than a date have a time too.
            timeVisible: !dates,
            barSpacing: kWidth,
            rightOffset: kAhead / kWidth,
            secondsVisible: interval === '1',
          },
          crosshair: {
            vertLine: { color: token('text-faint') },
            horzLine: { color: token('text-faint') },
          },
        });
        const price = chart.addSeries(charts.CandlestickSeries, {
          upColor: up,
          downColor: down,
          borderUpColor: up,
          borderDownColor: down,
          wickUpColor: up,
          wickDownColor: down,
        });
        // The candles keep clear of the volume under them.
        price.priceScale().applyOptions({ scaleMargins: { top: 0.06, bottom: 0.24 } });
        const sizes = chart.addSeries(charts.HistogramSeries, {
          priceFormat: { type: 'volume' },
          priceScaleId: '',
          lastValueVisible: false,
          priceLineVisible: false,
        });
        sizes.priceScale().applyOptions({ scaleMargins: { top: 0.82, bottom: 0 } });
        const marks = charts.createSeriesMarkers(price, []);
        let { next } = history;
        const draw = () => {
          price.setData(bars.map((bar) => candle(bar, dates)));
          sizes.setData(bars.map((bar) => volume(bar, dates, `${up}66`, `${down}66`)));
        };
        draw();
        const scale = chart.timeScale();
        // The candles fill the chart: where there are too few for that they are drawn wider, until
        // somebody moves or zooms it. (The library does not say how wide a candle is by then.)
        let touched = false;
        const touch = () => (touched = true);
        element.addEventListener('pointerdown', touch);
        element.addEventListener('wheel', touch, { passive: true });
        const fill = () => {
          if (!gone && bars.length > 0 && !touched) {
            const width = Math.max((scale.width() - kAhead) / bars.length, kWidth);
            scale.applyOptions({ barSpacing: width, rightOffset: kAhead / width });
          }
        };
        fill();
        // Once the library is through with the new size: a width set meanwhile is not taken.
        scale.subscribeSizeChange(() => requestAnimationFrame(fill));
        // Whoever looks further back gets the candles before these.
        let asking = false;
        scale.subscribeVisibleLogicalRangeChange((range) => {
          if (range === null || range.from > kEarly || next === undefined || asking) {
            return;
          }
          asking = true;
          api
            .candles(symbol, Number(interval), next)
            .then((page) => {
              if (!gone) {
                next = page.next;
                bars.unshift(...[...page.candles].reverse());
                draw();
              }
            })
            // The next move asks again.
            .catch(() => undefined)
            .finally(() => (asking = false));
        });
        drawn.current = {
          last: () => bars[bars.length - 1],
          make: (bar) => {
            const last = bars[bars.length - 1];
            const after = last === undefined ? 1 : place(bar.time, dates) - place(last.time, dates);
            if (after < 0) {
              // An older one is history, not an update.
              return;
            }
            bars.splice(after === 0 ? bars.length - 1 : bars.length, 1, bar);
            price.update(candle(bar, dates));
            sizes.update(volume(bar, dates, `${up}66`, `${down}66`));
            fill();
          },
          mark: (prints) => {
            const length = Number(interval) * 1000;
            const own = token('own');
            // The candle a print fell in: a day's begins where the history says.
            const of = (time: string) =>
              interval === kDay
                ? (bars.filter((bar) => bar.time <= time).at(-1)?.time ?? time)
                : new Date(Math.floor(new Date(time).getTime() / length) * length).toISOString();
            marks.setMarkers(
              prints
                .filter((print) => kCrosses[print.condition] !== undefined)
                .map((print) => ({
                  time: place(of(print.time), dates),
                  position: 'belowBar' as const,
                  shape: 'circle' as const,
                  color: own,
                  text: kCrosses[print.condition] ?? '',
                }))
                .sort((a, b) => a.time - b.time),
            );
          },
          remove: () => {
            element.removeEventListener('pointerdown', touch);
            element.removeEventListener('wheel', touch);
            chart.remove();
          },
        };
        drawn.current.mark(tapes.peek()[symbol] ?? []);
        setState(bars.length === 0 ? 'empty' : 'ready');
      })
      .catch(() => {
        if (!gone) {
          setState('failed');
        }
      });
    return () => {
      gone = true;
      drawn.current?.remove();
      drawn.current = undefined;
    };
  }, [symbol, interval, connection, days]);

  // What follows is begun anew with the symbol: an effect that has read no signal, for there was no
  // symbol yet, is never run again.
  // The candle being made.
  useEffect(
    () =>
      effect(() => {
        const live =
          symbol === undefined ? undefined : making(symbol, interval, drawn.current?.last());
        if (live !== undefined && drawn.current !== undefined) {
          drawn.current.make(live);
          setState('ready');
        }
      }),
    [symbol, interval],
  );
  // A day that begins is asked for once, when its first print has been recorded.
  const opened = symbol === undefined ? undefined : stats.value[symbol]?.open;
  useEffect(() => {
    if (interval !== kDay || opened === undefined) {
      return undefined;
    }
    const recorded = setTimeout(() => {
      const last = drawn.current?.last();
      if (drawn.current !== undefined && Number(last?.open) !== Number(opened)) {
        setDays((count) => count + 1);
      }
    }, 2000);
    return () => clearTimeout(recorded);
  }, [symbol, interval, opened]);
  // The auctions among the prints the page has.
  useEffect(
    () =>
      effect(() => {
        drawn.current?.mark(symbol === undefined ? [] : (tapes.value[symbol] ?? []));
      }),
    [symbol],
  );

  return (
    <section class={css.chart} aria-label="Price chart">
      <div class={css.chartBar}>
        <Choice label="Picture" chosen={view} onChoose={setView} options={kViews} />
        {view === 'price' ? (
          <>
            <Choice
              label="Candle length"
              chosen={interval}
              onChoose={onInterval}
              options={kIntervals}
            />
            <a
              class={css.credit}
              href="https://www.tradingview.com/"
              target="_blank"
              rel="noreferrer"
            >
              Charts by TradingView
            </a>
          </>
        ) : (
          <p class={css.legend}>
            The brighter, the more shares wait. ▲ somebody bought, ▼ somebody sold.
          </p>
        )}
      </div>
      {view === 'depth' && <Depth />}
      <div
        hidden={view !== 'price'}
        class={css.canvas}
        ref={box}
        role="img"
        aria-label={`Candles of ${symbol ?? 'the symbol'}`}
      />
      {view === 'price' && state !== 'ready' && (
        <p class={css.chartSays}>
          {state === 'loading' && 'Loading the chart…'}
          {state === 'empty' && 'Nothing has traded in this symbol yet.'}
          {state === 'failed' && 'The chart could not be loaded. The book and the tape are live.'}
        </p>
      )}
    </section>
  );
}
