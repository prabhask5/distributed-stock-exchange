// The chart (spec 09): candles and volume of the symbol, the last one moving as it is made.
// The library draws on a canvas; it is loaded with this screen, not with the page.

import { useSignalEffect } from '@preact/signals';
import { token } from '@dse/tokens';
import type { Trade } from '@dse/api';
import type { CandlestickData, HistogramData, ISeriesApi, UTCTimestamp } from 'lightweight-charts';
import { useEffect, useRef, useState } from 'preact/hooks';
import { api } from '../../data/http';
import { candles, returns, stats, tapes } from '../../data/store';
import { Choice } from '../../ui';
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

export type Interval = (typeof kIntervals)[number]['id'];

interface Bar {
  time: string;
  open: string;
  high: string;
  low: string;
  close: string;
  volume: number;
}

function seconds(time: string): UTCTimestamp {
  return Math.floor(new Date(time).getTime() / 1000) as UTCTimestamp;
}

function candle(bar: Bar): CandlestickData<UTCTimestamp> {
  return {
    time: seconds(bar.time),
    open: Number(bar.open),
    high: Number(bar.high),
    low: Number(bar.low),
    close: Number(bar.close),
  };
}

function volume(bar: Bar, up: string, down: string): HistogramData<UTCTimestamp> {
  return {
    time: seconds(bar.time),
    value: bar.volume,
    color: Number(bar.close) >= Number(bar.open) ? up : down,
  };
}

interface Drawn {
  price: ISeriesApi<'Candlestick'>;
  volume: ISeriesApi<'Histogram'>;
  /** The time of the newest bar drawn: an older one is history, not an update. */
  newest: number;
  /** Marks the auctions among these prints on the candles they fell in. */
  mark: (prints: readonly Trade[]) => void;
  remove: () => void;
}

/** The candle that is being made: the channel's, or for a day the day's figures. */
function making(symbol: string, interval: Interval): Bar | undefined {
  if (interval !== kDay) {
    return candles.value[`${symbol}:${interval}`];
  }
  const day = stats.value[symbol];
  if (
    day?.open === undefined ||
    day.high === undefined ||
    day.low === undefined ||
    day.last === undefined
  ) {
    return undefined;
  }
  // A day starts at midnight on the chart's scale, whenever its first print was.
  const midnight = new Date(new Date().setUTCHours(0, 0, 0, 0)).toISOString();
  return {
    time: midnight,
    open: day.open,
    high: day.high,
    low: day.low,
    close: day.last,
    volume: day.volume,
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
  const [state, setState] = useState<'loading' | 'ready' | 'empty' | 'failed'>('loading');
  // The candles made while the connection was away are in the history.
  const connection = returns.value;

  useEffect(() => {
    const element = box.current;
    if (symbol === undefined || element === null) {
      return undefined;
    }
    let gone = false;
    setState('loading');
    const up = token('up');
    const down = token('down');
    void Promise.all([import('lightweight-charts'), api.candles(symbol, Number(interval))])
      .then(([charts, history]) => {
        if (gone) {
          return;
        }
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
            timeVisible: interval !== kDay,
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
        // The exchange answers newest first; the chart wants oldest first.
        const bars = [...history.candles].reverse();
        price.setData(bars.map(candle));
        sizes.setData(bars.map((bar) => volume(bar, `${up}66`, `${down}66`)));
        drawn.current = {
          price,
          volume: sizes,
          newest: bars.length === 0 ? 0 : seconds(bars[bars.length - 1]?.time ?? ''),
          mark: (prints) => {
            const length = Number(interval);
            const own = token('own');
            marks.setMarkers(
              prints
                .filter((print) => kCrosses[print.condition] !== undefined)
                .map((print) => ({
                  time: (Math.floor(seconds(print.time) / length) * length) as UTCTimestamp,
                  position: 'belowBar' as const,
                  shape: 'circle' as const,
                  color: own,
                  text: kCrosses[print.condition] ?? '',
                }))
                .sort((a, b) => a.time - b.time),
            );
          },
          remove: () => chart.remove(),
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
  }, [symbol, interval, connection]);

  // The candle being made.
  useSignalEffect(() => {
    const live = symbol === undefined ? undefined : making(symbol, interval);
    const chart = drawn.current;
    if (live === undefined || chart === undefined || seconds(live.time) < chart.newest) {
      return;
    }
    chart.newest = seconds(live.time);
    chart.price.update(candle(live));
    chart.volume.update(volume(live, `${token('up')}66`, `${token('down')}66`));
    setState('ready');
  });
  // The auctions among the prints the page has.
  useSignalEffect(() => {
    const prints = symbol === undefined ? [] : (tapes.value[symbol] ?? []);
    drawn.current?.mark(prints);
  });

  return (
    <section class={css.chart} aria-label="Price chart">
      <div class={css.chartBar}>
        <Choice
          label="Candle length"
          chosen={interval}
          onChoose={onInterval}
          options={kIntervals}
        />
        <a class={css.credit} href="https://www.tradingview.com/" target="_blank" rel="noreferrer">
          Charts by TradingView
        </a>
      </div>
      <div
        class={css.canvas}
        ref={box}
        role="img"
        aria-label={`Candles of ${symbol ?? 'the symbol'}`}
      />
      {state !== 'ready' && (
        <p class={css.chartSays}>
          {state === 'loading' && 'Loading the chart…'}
          {state === 'empty' && 'Nothing has traded in this symbol yet.'}
          {state === 'failed' && 'The chart could not be loaded. The book and the tape are live.'}
        </p>
      )}
    </section>
  );
}
