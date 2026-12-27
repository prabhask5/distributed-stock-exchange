// The book (§ Website): asks above, bids below, the spread between them. Each row's bar is
// how much rests from the best price to that one; an amber mark says the visitor has an
// order there. A click on a price hands it to the ticket.

import { books, orders } from '../../data/store';
import type { Level } from '../../data/protocol';
import { price, quantity } from '../../format';
import { Empty } from '../../ui';
import { instrument, picked } from './state';
import css from './trade.module.css';

/** Rows of each side that are shown. */
const kRows = 10;

interface Row extends Level {
  /** What rests from the best price to this one. */
  total: number;
}

function withTotals(levels: readonly Level[]): Row[] {
  let total = 0;
  return levels.slice(0, kRows).map((level) => ({ ...level, total: (total += level.quantity) }));
}

function Side({
  rows,
  side,
  deepest,
  mine,
}: {
  rows: Row[];
  side: 'buy' | 'sell';
  deepest: number;
  mine: Set<string>;
}) {
  return (
    <>
      {rows.map((row) => (
        <button
          key={row.price}
          type="button"
          class={`${css.level} ${side === 'buy' ? css.bid : css.ask}`}
          // Taking an ask is buying; hitting a bid is selling.
          onClick={() =>
            (picked.value = { price: row.price, side: side === 'buy' ? 'sell' : 'buy' })
          }
        >
          <span class={css.depth} style={{ width: `${(row.total / deepest) * 100}%` }} />
          <span class={css.mine} data-mine={mine.has(row.price)} />
          {/* Heard as "Ask 48.72, 1,600 shares in 4 orders"; each figure is seen once. */}
          <span class={css.levelPrice}>
            <span class="quiet">{`${side === 'buy' ? 'Bid' : 'Ask'} ${price(row.price)},`}</span>
            <span aria-hidden="true">{price(row.price)}</span>
          </span>
          <span>
            <span class="quiet">{`${quantity(row.quantity)} shares in`}</span>
            <span aria-hidden="true">{quantity(row.quantity)}</span>
          </span>
          <span class={css.levelOrders}>
            <span class="quiet">
              {`${row.orders} ${row.orders === 1 ? 'order' : 'orders'}${mine.has(row.price) ? ', yours among them' : ''}`}
            </span>
            <span aria-hidden="true">{row.orders}</span>
          </span>
        </button>
      ))}
    </>
  );
}

export function Ladder() {
  const one = instrument.value;
  const book = one === undefined ? undefined : books.value[one.symbol];
  if (one === undefined || book === undefined) {
    return (
      <section class={css.ladder} aria-label="Order book" aria-busy="true">
        <Empty>Waiting for the book…</Empty>
      </section>
    );
  }
  const bids = withTotals(book.bids);
  const asks = withTotals(book.asks);
  const deepest = Math.max(bids.at(-1)?.total ?? 0, asks.at(-1)?.total ?? 0, 1);
  const mine = { buy: new Set<string>(), sell: new Set<string>() };
  for (const order of orders.value.values()) {
    if (order.symbol === one.symbol && order.price !== undefined) {
      mine[order.side].add(order.price);
    }
  }
  const bid = bids[0];
  const ask = asks[0];
  const decimals = Math.max(
    2,
    (bid?.price.split('.')[1] ?? '').length,
    (ask?.price.split('.')[1] ?? '').length,
  );
  return (
    <section class={css.ladder} data-tour="book" aria-label="Order book">
      <div class={css.ladderHead} aria-hidden="true">
        <span>Price</span>
        <span>Shares</span>
        <span>Orders</span>
      </div>
      <div class={css.asks}>
        <Side rows={asks.reverse()} side="sell" deepest={deepest} mine={mine.sell} />
      </div>
      <div class={css.spread}>
        {bid !== undefined && ask !== undefined ? (
          <>
            <span>Spread {(Number(ask.price) - Number(bid.price)).toFixed(decimals)}</span>
            <span>Mid {((Number(ask.price) + Number(bid.price)) / 2).toFixed(decimals + 1)}</span>
          </>
        ) : (
          <span>
            {bid === undefined && ask === undefined
              ? 'No orders rest in this book'
              : 'One side of the book is empty'}
          </span>
        )}
      </div>
      <div class={css.bids}>
        <Side rows={bids} side="buy" deepest={deepest} mine={mine.buy} />
      </div>
    </section>
  );
}
