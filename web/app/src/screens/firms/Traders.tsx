// The traders (§ Website): the simulated firms, what each does and what it did today.

import { useEffect } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { quantity } from '../../format';
import { follow } from '../../router';
import { Badge, Empty } from '../../ui';
import css from './firms.module.css';
import { FirmMark } from './FirmMark';
import { characterOf, kindName, shareOf, type Firm } from './firms';
import { Made } from './Made';

/** Trades a minute, a bar each. */
function Minutes({ minutes }: { minutes: readonly number[] }) {
  const most = Math.max(1, ...minutes);
  const path = minutes
    .map((trades, i) => {
      const height = trades === 0 ? 1 : Math.max(2, (trades / most) * 26);
      return `M${i * 4} ${26 - height}h3v${height}h-3z`;
    })
    .join('');
  return (
    <svg class={css.minutes} width={minutes.length * 4} height={26} aria-hidden="true">
      <path d={path} />
    </svg>
  );
}

function Row({ firm, all }: { firm: Firm; all: number }) {
  const to = `/traders/${firm.id}`;
  return (
    <li class={css.row}>
      <FirmMark id={firm.id} size={36} />
      <div>
        <a class={css.firm} href={to} onClick={(event) => follow(event, to)}>
          {firm.name}
        </a>{' '}
        <Badge>{kindName(firm.kind)}</Badge>
        <p>{characterOf(firm.id)?.does}</p>
      </div>
      <span class={css.more}>
        <Minutes minutes={firm.minutes} />
        <span class="quiet">
          {quantity(firm.minutes.reduce((sum, trades) => sum + trades, 0))} trades in 30 minutes,
        </span>
      </span>
      <span class={css.more}>
        <span class="quiet">in </span>
        {shareOf(firm.trades, all)}
        <span class="quiet"> of all trades,</span>
        <span class={css.share} aria-hidden="true">
          <i style={{ width: `${all === 0 ? 0 : Math.min(100, (firm.trades / all) * 100)}%` }} />
        </span>
      </span>
      <span class={`${css.more} ${css.number}`}>
        {quantity(firm.open_orders)}
        <span class="quiet"> open orders,</span>
      </span>
      <span class={css.number}>
        <span class="quiet">made today: </span>
        <Made value={firm.made} />
      </span>
    </li>
  );
}

export function Traders() {
  const { value, failed } = usePolled(api.firms);
  useEffect(() => {
    document.title = 'DSE - Traders';
  }, []);
  const firms = value?.firms ?? [];
  return (
    <div class={css.page}>
      <h1>Traders</h1>
      {value === undefined ? (
        <Empty>{failed ? 'The traders could not be loaded.' : 'Loading the traders…'}</Empty>
      ) : firms.length === 0 ? (
        <Empty>Nobody is simulated on this exchange: everyone you trade with is a person.</Empty>
      ) : (
        <>
          <p class={css.note}>
            {firms.length === 10 ? 'Ten' : firms.length} simulated firms keep every company trading,
            day and night. You trade with them as you do with other visitors.
          </p>
          <dl class={css.figures}>
            <div>
              <dt>Trades today</dt>
              <dd>{quantity(value.trades)}</dd>
            </div>
            <div>
              <dt>With a person in them</dt>
              <dd>{quantity(value.with_people)}</dd>
            </div>
            <div>
              <dt>Their orders in the books</dt>
              <dd>{quantity(firms.reduce((sum, firm) => sum + firm.open_orders, 0))}</dd>
            </div>
            <div>
              <dt>Usual gap, buy to sell</dt>
              <dd>{value.spread_percent === undefined ? '–' : `${value.spread_percent}%`}</dd>
            </div>
          </dl>
          <div class={`${css.row} ${css.head}`} aria-hidden="true">
            <span />
            <span>Firm</span>
            <span>Trades, last 30 min</span>
            <span>In trades</span>
            <span class={css.number}>Open orders</span>
            <span class={css.number}>Made today</span>
          </div>
          <ul class={css.rows}>
            {firms.map((firm) => (
              <Row key={firm.id} firm={firm} all={value.trades} />
            ))}
          </ul>
        </>
      )}
    </div>
  );
}
