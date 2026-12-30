// One trader, a firm or a small one (§ Website): what it has made over time, how it decides, what
// that means for who trades with it, and its diary.
// What it bought and sold is of the last day that is over; the exchange does not tell today's.

import type { Firms, TraderPage } from '@dse/api';
import { useEffect } from 'preact/hooks';
import { api } from '../../data/http';
import { usePolled } from '../../data/polled';
import { duration, money, price, quantity } from '../../format';
import { follow } from '../../router';
import { Badge, Empty } from '../../ui';
import { Logo } from '../../ui/Logo';
import { RemarkLine, useNow } from '../world/Feed';
import { since } from '../world/words';
import css from './firms.module.css';
import { Fortune } from './Fortune';
import { FirmMark } from './FirmMark';
import { characterOf, kindName, shareOf, type Firm } from './firms';
import { Made } from './Made';
import { kSmall } from './small';
import { doesWhat } from './Traders';

type ClosedFirm = Firms['closed'][number];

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
function Page({
  page,
  firm,
  before,
  all,
}: {
  page: TraderPage;
  firm: Firm | undefined;
  /** The firm it came after. */
  before: ClosedFirm | undefined;
  all: number;
}) {
  const { trader } = page;
  const now = useNow();
  const character = characterOf(trader.id, trader.kind);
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
        <div>
          <dt>From the exchange</dt>
          <dd>{duration(trader.distance_us)}</dd>
        </div>
      </dl>
      {before !== undefined && (
        <p class={css.note}>
          It began when{' '}
          <a
            href={`/traders/${before.id}`}
            onClick={(event) => follow(event, `/traders/${before.id}`)}
          >
            {before.name}
          </a>{' '}
          went under, {since(before.ended, now)}.
        </p>
      )}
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

/** A firm that is no more: when it was, and how it ended. */
function Closed({ firm }: { firm: ClosedFirm }) {
  const character = characterOf(firm.id, firm.kind);
  const day = (time: string) =>
    new Date(time).toLocaleDateString(undefined, {
      day: 'numeric',
      month: 'long',
      year: 'numeric',
    });
  return (
    <>
      <header class={css.title}>
        <FirmMark id={firm.id} size={56} />
        <div>
          <h1>{firm.name}</h1>
          <p>
            <Badge tone="alarm">Closed</Badge> <Badge>{kindName(firm.kind)}</Badge>{' '}
            {character?.does}
          </p>
        </div>
      </header>
      <dl class={css.figures}>
        <div>
          <dt>Began with</dt>
          <dd>{money(firm.capital).slice(0, -3)}</dd>
        </div>
        <div>
          <dt>Made in all</dt>
          <dd>
            <Made value={firm.made} />
          </dd>
        </div>
        <div>
          <dt>Began</dt>
          <dd>{day(firm.began)}</dd>
        </div>
        <div>
          <dt>Went under</dt>
          <dd>{day(firm.ended)}</dd>
        </div>
      </dl>
      <p class={css.note}>
        It had lost nearly everything, so what it had was sold in a night.{' '}
        <a
          href={`/traders/${firm.followed_by}`}
          onClick={(event) => follow(event, `/traders/${firm.followed_by}`)}
        >
          Who came after it
        </a>
      </p>
    </>
  );
}

export function Trader({ id }: { id: string }) {
  const { value, failed } = usePolled(
    async () => {
      // A firm that is no more has no page of its own to ask for: what is left of it is here.
      const firms = await api.firms();
      const closed = firms.closed.find((one) => one.id === id);
      return { firms, closed, page: closed === undefined ? await api.trader(id) : undefined };
    },
    id,
    5_000,
  );
  const { firms, closed, page } = value ?? {};
  useEffect(() => {
    document.title = `DSE - ${page?.trader.name ?? closed?.name ?? 'Traders'}`;
  }, [page?.trader.name, closed?.name]);
  return (
    <div class={css.page}>
      <a class={css.back} href="/traders" onClick={(event) => follow(event, '/traders')}>
        All traders
      </a>
      {closed !== undefined ? (
        <Closed firm={closed} />
      ) : page === undefined ? (
        <Empty>
          {failed ? 'There is no such trader on this exchange.' : 'Loading the trader…'}
        </Empty>
      ) : (
        <Page
          page={page}
          before={firms?.closed.find((one) => one.followed_by === id && one.id !== id)}
          firm={firms?.firms.find((one) => one.id === id)}
          all={firms?.trades ?? 0}
        />
      )}
    </div>
  );
}
