// The head of the trade screen (§ Website): which symbol, where it trades now and against
// yesterday, what phase it is in and until when, the day's figures; and under it, when there
// is something to say, that trading is paused or halted, or what an auction would do now.

import { imbalances, stats } from '../../data/store';
import {
  change,
  clock,
  countdown,
  nextName,
  phaseName,
  price,
  quantity,
  until,
} from '../../format';
import { Badge, Moved, tone } from '../../ui';
import { instrument, nowMs, session } from './state';
import { Switcher } from './Switcher';
import css from './trade.module.css';

function Figure({ label, value }: { label: string; value: string }) {
  return (
    <div class={css.figure}>
      <dt>{label}</dt>
      <dd>{value}</dd>
    </div>
  );
}

/** What stands between the header and the screen when trading is not simply going on. */
function Condition() {
  const one = instrument.value;
  const state = session.value;
  if (one === undefined || state === undefined) {
    return null;
  }
  const left = state.until === undefined ? undefined : until(state.until, nowMs.value);
  if (state.phase === 'halted') {
    return (
      <p class={css.condition} role="status">
        <strong>Trading in {one.symbol} is halted.</strong> Orders can be cancelled; new ones wait
        for trading to resume.
      </p>
    );
  }
  if (state.phase === 'paused') {
    return (
      <p class={css.condition} role="status">
        <strong>Trading in {one.symbol} is paused</strong> after its price reached a band.{' '}
        {left === undefined
          ? 'It reopens with an auction.'
          : `It reopens with an auction in ${left}.`}
      </p>
    );
  }
  if (state.phase === 'closed') {
    return (
      <p class={css.closed} role="timer">
        <strong>The market is closed.</strong>
        {state.until === undefined ? (
          <span>Orders are taken again when it opens.</span>
        ) : (
          <>
            <span class={css.countdown}>{countdown(state.until, nowMs.value)}</span>
            <span>until it takes orders again. Trading then opens with an auction.</span>
          </>
        )}
      </p>
    );
  }
  if (state.phase !== 'pre_open' && state.phase !== 'closing_call') {
    return null;
  }
  const would = imbalances.value[one.symbol];
  return (
    <p class={css.auction} role="status">
      <strong>{state.phase === 'pre_open' ? 'Opening auction.' : 'Closing auction.'}</strong>{' '}
      {would?.price === undefined ? (
        'No price would match orders yet.'
      ) : (
        <>
          It would cross at <strong>{price(would.price)}</strong> for {quantity(would.matched)}{' '}
          shares
          {would.imbalance > 0 && would.side !== undefined
            ? `, with ${quantity(would.imbalance)} more to ${would.side} than there is to meet them.`
            : ', with nothing left over.'}
        </>
      )}
    </p>
  );
}

export function Header() {
  const one = instrument.value;
  if (one === undefined) {
    return <div class={css.top} aria-busy="true" />;
  }
  const day = stats.value[one.symbol];
  const last = day?.last ?? one.last;
  const moved = change(last, day?.previous_close ?? one.previous_close);
  const state = session.value;
  const now = state?.phase ?? one.phase;
  const next = nextName(now);
  return (
    <div class={css.top}>
      <header class={css.header}>
        <div class={css.symbol}>
          <Switcher current={one} />
          <span class={css.company}>{one.name}</span>
        </div>
        <div class={css.last} data-tour="price">
          <span class={`${css.price} ${tone(moved?.direction)}`} data-testid="last">
            {price(last)}
          </span>
          <Moved change={moved} />
        </div>
        <div class={css.session}>
          <Badge
            tone={
              now === 'continuous'
                ? 'live'
                : now === 'halted' || now === 'paused'
                  ? 'alarm'
                  : 'plain'
            }
          >
            {phaseName(now)}
          </Badge>
          {state?.until !== undefined && next !== undefined && (
            <span class={css.next}>
              {next} at <time dateTime={state.until}>{clock(state.until).slice(0, 5)}</time>, in{' '}
              {until(state.until, nowMs.value)}
            </span>
          )}
        </div>
        <dl class={css.figures}>
          <Figure label="Open" value={price(day?.open)} />
          <Figure label="High" value={price(day?.high)} />
          <Figure label="Low" value={price(day?.low)} />
          <Figure label="Volume" value={day === undefined ? '–' : quantity(day.volume)} />
          <Figure
            label="Bands"
            value={`${price(day?.lower_band ?? one.lower_band)} to ${price(day?.upper_band ?? one.upper_band)}`}
          />
        </dl>
      </header>
      <Condition />
    </div>
  );
}
