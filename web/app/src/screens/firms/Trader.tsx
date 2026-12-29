// One trader, a firm or a small one (§ Website): what it has made over time, how it decides, what
// that means for who trades with it, and its diary.
// What it bought and sold is of the last day that is over; the exchange does not tell today's.

import type { TraderPage } from '@dse/api';
import { useEffect } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { money, price, quantity } from '../../format';
import { follow } from '../../router';
import { Badge, Empty } from '../../ui';
import { Logo } from '../../ui/Logo';
import { RemarkLine, useNow } from '../world/Feed';
import css from './firms.module.css';
import { Fortune } from './Fortune';
import { FirmMark } from './FirmMark';
import { characterOf, kindName, shareOf, type Firm } from './firms';
import { Made } from './Made';
import { kSmall } from './small';
import { doesWhat } from './Traders';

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

/** A trader that is there, with what the exchange says of it. */
function Page({ page, firm, all }: { page: TraderPage; firm: Firm | undefined; all: number }) {
  const { trader } = page;
  const now = useNow();
  const character = characterOf(trader.id);
  const small = kSmall[trader.kind];
  const decides = character?.decides ?? small?.decides ?? [];
  return (
    <>
      <header class={css.title}>
        <FirmMark id={trader.id} size={56} />
        <div>
          <h1>{trader.name}</h1>
          <p>
            <Badge>{kindName(trader.kind)}</Badge> {doesWhat(trader)}
          </p>
        </div>
      </header>
      <dl class={css.figures}>
        <div>
          <dt>Made today</dt>
          <dd>
            <Made value={trader.made.day} />
          </dd>
        </div>
        <div>
          <dt>Made in all</dt>
          <dd>
            <Made value={trader.made.all} />
          </dd>
        </div>
        <div>
          <dt>Trades today</dt>
          <dd>
            {quantity(trader.trades)}
            {firm !== undefined && all > 0 && <small> {shareOf(trader.trades, all)} of all</small>}
          </dd>
        </div>
        {trader.worth !== undefined ? (
          <div>
            <dt>Worth now</dt>
            <dd>{money(trader.worth).slice(0, -3)}</dd>
          </div>
        ) : (
          <div>
            <dt>Open orders</dt>
            <dd>{quantity(trader.open_orders)}</dd>
          </div>
        )}
      </dl>
      {trader.times_broke !== undefined && (
        <p class={css.note}>
          It has lost everything {trader.times_broke === 1 ? 'once' : `${trader.times_broke} times`}{' '}
          and begun again. What it lost is in the line below.
        </p>
      )}
      <Fortune made={trader.made} history={page.history} who={trader.name} />
      <div class={css.two}>
        <section>
          <h2>How it decides</h2>
          <ol>
            {decides.map((step) => (
              <li key={step}>{step}</li>
            ))}
          </ol>
          {character !== undefined && (
            <>
              <h2>What that means for you</h2>
              <p class={css.note}>{character.means}</p>
            </>
          )}
        </section>
        <section>
          <h2>Diary</h2>
          {page.diary.length === 0 ? (
            <p class={css.note}>
              {trader.kind === 'market_maker' || trader.kind === 'high_speed'
                ? 'It trades too often to say a word about each.'
                : 'Nothing lately.'}
            </p>
          ) : (
            <ul class={css.diary}>
              {page.diary.map((remark) => (
                <RemarkLine key={remark.time} remark={remark} now={now} />
              ))}
            </ul>
          )}
        </section>
      </div>
      <div class={css.two}>
        <section>
          <h2>Last trading day, bought and sold</h2>
          {page.last_day.length === 0 ? (
            <p class={css.note}>Told once a trading day is over: what it holds now is its own.</p>
          ) : (
            <Shares shares={page.last_day} />
          )}
        </section>
        {firm !== undefined && (
          <section>
            <h2>Last trading day, largest trades</h2>
            {firm.last_day_largest.length === 0 ? (
              <p class={css.note}>Told once a trading day is over.</p>
            ) : (
              <Largest trades={firm.last_day_largest} />
            )}
          </section>
        )}
      </div>
    </>
  );
}

export function Trader({ id }: { id: string }) {
  const { value: page, failed } = usePolled(() => api.trader(id), id, 5_000);
  const { value: firms } = usePolled(api.firms);
  useEffect(() => {
    document.title = `DSE - ${page?.trader.name ?? 'Traders'}`;
  }, [page?.trader.name]);
  return (
    <div class={css.page}>
      <a class={css.back} href="/traders" onClick={(event) => follow(event, '/traders')}>
        All traders
      </a>
      {page === undefined ? (
        <Empty>
          {failed ? 'There is no such trader on this exchange.' : 'Loading the trader…'}
        </Empty>
      ) : (
        <Page
          page={page}
          firm={firms?.firms.find((one) => one.id === id)}
          all={firms?.trades ?? 0}
        />
      )}
    </div>
  );
}
