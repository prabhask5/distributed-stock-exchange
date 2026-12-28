// One firm (§ Website): how it decides, what that means for who trades with it, and what it did.
// What it bought and sold is of the last day that is over; the exchange does not tell today's.

import { useEffect } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { price, quantity } from '../../format';
import { follow } from '../../router';
import { Badge, Empty } from '../../ui';
import { Logo } from '../../ui/Logo';
import css from './firms.module.css';
import { FirmMark } from './FirmMark';
import { characterOf, kindName, shareOf, type Firm } from './firms';
import { Made } from './Made';

/** Of what it bought and what it sold, those there is room for. */
const kBought = 5;
const kSold = 5;

function Shares({ shares }: { shares: Firm['last_day'] }) {
  const bought = shares.filter((one) => one.quantity > 0).slice(0, kBought);
  const sold = shares.filter((one) => one.quantity < 0).slice(-kSold);
  const shown = [...bought, ...sold];
  const most = Math.max(1, ...shown.map((one) => Math.abs(one.quantity)));
  return (
    <ul class={css.lines}>
      {shown.map(({ symbol, quantity: shares }) => {
        const up = shares > 0;
        const width = `${(Math.abs(shares) / most) * 48}%`;
        return (
          <li key={symbol} class={css.held}>
            <Logo symbol={symbol} />
            <b>{symbol}</b>
            <span class={css.axis} aria-hidden="true">
              <i class={up ? css.right : css.left} style={{ width }} />
            </span>
            <span class={`${css.number} ${up ? css.up : css.down}`}>
              <span class="quiet">{up ? 'bought' : 'sold'} </span>
              {up ? '+' : '−'}
              {quantity(Math.abs(shares))}
            </span>
          </li>
        );
      })}
    </ul>
  );
}

function Largest({ trades }: { trades: Firm['last_day_largest'] }) {
  return (
    <ul class={css.lines}>
      {trades.map((trade, i) => (
        <li key={i} class={css.trade}>
          <Logo symbol={trade.symbol} />
          <b>{trade.symbol}</b>
          <span class={trade.side === 'buy' ? css.up : css.down}>
            {trade.side === 'buy' ? 'Buy' : 'Sell'}
          </span>
          <span class={css.number}>{price(trade.price)}</span>
          <span class={css.number}>{quantity(trade.quantity)}</span>
        </li>
      ))}
    </ul>
  );
}

export function Trader({ id }: { id: string }) {
  const { value, failed } = usePolled(api.firms);
  const firm = value?.firms.find((one) => one.id === id);
  const character = characterOf(id);
  useEffect(() => {
    document.title = `DSE - ${firm?.name ?? 'Traders'}`;
  }, [firm?.name]);
  const back = (
    <a class={css.back} href="/traders" onClick={(event) => follow(event, '/traders')}>
      All traders
    </a>
  );
  if (value === undefined || firm === undefined) {
    return (
      <div class={css.page}>
        <h1>Traders</h1>
        <Empty>
          {value !== undefined
            ? 'There is no such firm on this exchange.'
            : failed
              ? 'The firm could not be loaded.'
              : 'Loading the firm…'}
        </Empty>
        {back}
      </div>
    );
  }
  return (
    <div class={css.page}>
      {back}
      <header class={css.title}>
        <FirmMark id={id} size={56} />
        <div>
          <h1>{firm.name}</h1>
          <p>
            <Badge>{kindName(firm.kind)}</Badge> {character?.does}
          </p>
        </div>
      </header>
      <dl class={css.figures}>
        <div>
          <dt>Made today</dt>
          <dd>
            <Made value={firm.made} />
          </dd>
        </div>
        <div>
          <dt>Trades today</dt>
          <dd>{quantity(firm.trades)}</dd>
        </div>
        <div>
          <dt>Average size</dt>
          <dd>
            {firm.trades === 0 ? '–' : `${quantity(Math.round(firm.shares / firm.trades))} shares`}
          </dd>
        </div>
        <div>
          <dt>In trades</dt>
          <dd>{shareOf(firm.trades, value.trades)}</dd>
        </div>
      </dl>
      {character !== undefined && (
        <div class={css.two}>
          <section>
            <h2>How it decides</h2>
            <ol>
              {character.decides.map((step) => (
                <li key={step}>{step}</li>
              ))}
            </ol>
          </section>
          <section>
            <h2>What that means for you</h2>
            <p class={css.note}>{character.means}</p>
          </section>
        </div>
      )}
      <div class={css.two}>
        <section>
          <h2>Last trading day, bought and sold</h2>
          {firm.last_day.length === 0 ? (
            <p class={css.note}>
              Told once a trading day is over. It has not traded in one that is, yet.
            </p>
          ) : (
            <Shares shares={firm.last_day} />
          )}
        </section>
        <section>
          <h2>Last trading day, largest trades</h2>
          {firm.last_day_largest.length === 0 ? (
            <p class={css.note}>Told once a trading day is over.</p>
          ) : (
            <Largest trades={firm.last_day_largest} />
          )}
        </section>
      </div>
    </div>
  );
}
