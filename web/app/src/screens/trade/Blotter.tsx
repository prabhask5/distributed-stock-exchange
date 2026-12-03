// The blotter (spec 09): what the account has open, what it traded, what it holds.

import { useState } from 'preact/hooks';
import { balances, fills, orders, request, stats } from '../../data/store';
import { clock, money, price, quantity } from '../../format';
import { go } from '../../router';
import { Button, Empty, Tabs } from '../../ui';
import css from './trade.module.css';

type Tab = 'orders' | 'fills' | 'positions';

function Side({ side }: { side: 'buy' | 'sell' }) {
  return (
    <span class={side === 'buy' ? css.bought : css.sold}>{side === 'buy' ? 'Buy' : 'Sell'}</span>
  );
}

function Orders() {
  const open = [...orders.value.values()].reverse();
  if (open.length === 0) {
    return (
      <Empty>
        No open orders. An order that does not trade at once rests here until it does or you cancel
        it.
      </Empty>
    );
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Time</th>
          <th>Symbol</th>
          <th>Side</th>
          <th class={css.number}>Price</th>
          <th class={css.number}>Shares</th>
          <th class={css.number}>Filled</th>
          <th>
            <span class="quiet">Actions</span>
          </th>
        </tr>
      </thead>
      <tbody>
        {open.map((order) => (
          <tr key={order.order_id}>
            <td>{clock(order.time)}</td>
            <td>{order.symbol}</td>
            <td>
              <Side side={order.side} />
            </td>
            <td class={css.number}>
              {order.order_type === 'market' ? 'Market' : price(order.price)}
            </td>
            <td class={css.number}>{quantity(order.quantity)}</td>
            <td class={css.number}>{quantity(order.filled)}</td>
            <td class={css.number}>
              <Button
                kind="quiet"
                aria-label={`Cancel ${order.side} ${order.quantity} ${order.symbol} at ${price(order.price)}`}
                onClick={() => {
                  if (order.order_id !== undefined) {
                    // What becomes of it comes back as a report, and the row goes with it.
                    void request({ type: 'order.cancel', order_id: order.order_id }).catch(
                      () => undefined,
                    );
                  }
                }}
              >
                Cancel
              </Button>
            </td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

function Fills() {
  const done = fills.value;
  if (done.length === 0) {
    return <Empty>No fills in this session yet.</Empty>;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Time</th>
          <th>Symbol</th>
          <th>Side</th>
          <th class={css.number}>Price</th>
          <th class={css.number}>Shares</th>
          <th class={css.number}>Value</th>
        </tr>
      </thead>
      <tbody>
        {done.map((fill) => (
          <tr key={fill.exec_id}>
            <td>{clock(fill.time)}</td>
            <td>{fill.symbol}</td>
            <td>
              <Side side={fill.side} />
            </td>
            <td class={css.number}>{price(fill.last_price)}</td>
            <td class={css.number}>{quantity(fill.last_quantity ?? 0)}</td>
            <td class={css.number}>
              {money(Number(fill.last_price ?? 0) * (fill.last_quantity ?? 0))}
            </td>
          </tr>
        ))}
      </tbody>
    </table>
  );
}

function Positions() {
  const held = balances.value?.positions ?? [];
  if (held.length === 0) {
    return <Empty>No shares held. Cash: {money(balances.value?.cash)}.</Empty>;
  }
  return (
    <table class={css.table}>
      <thead>
        <tr>
          <th>Symbol</th>
          <th class={css.number}>Shares</th>
          <th class={css.number}>Average cost</th>
          <th class={css.number}>Last</th>
          <th class={css.number}>Value</th>
          <th class={css.number}>Gain</th>
        </tr>
      </thead>
      <tbody>
        {held.map((position) => {
          const last = stats.value[position.symbol]?.last;
          const value = last === undefined ? undefined : Number(last) * position.quantity;
          const cost =
            position.average_cost === undefined
              ? undefined
              : Number(position.average_cost) * position.quantity;
          const gain = value === undefined || cost === undefined ? undefined : value - cost;
          return (
            <tr key={position.symbol}>
              <td>
                <button type="button" class={css.link} onClick={() => go(`/s/${position.symbol}`)}>
                  {position.symbol}
                </button>
              </td>
              <td class={css.number}>{quantity(position.quantity)}</td>
              <td class={css.number}>{price(position.average_cost)}</td>
              <td class={css.number}>{price(last)}</td>
              <td class={css.number}>{money(value)}</td>
              <td
                class={`${css.number} ${gain === undefined || gain === 0 ? '' : gain > 0 ? css.bought : css.sold}`}
              >
                {gain === undefined ? '–' : `${gain > 0 ? '+' : ''}${money(gain)}`}
              </td>
            </tr>
          );
        })}
      </tbody>
    </table>
  );
}

export function Blotter() {
  const [tab, setTab] = useState<Tab>('orders');
  return (
    <section class={css.blotter} aria-label="Your orders and positions">
      <Tabs
        label="Your orders and positions"
        chosen={tab}
        onChoose={setTab}
        tabs={[
          { id: 'orders', name: 'Open orders', count: orders.value.size },
          { id: 'fills', name: 'Fills', count: fills.value.length },
          { id: 'positions', name: 'Positions', count: balances.value?.positions.length ?? 0 },
        ]}
      />
      <div class={css.blotterBody} role="tabpanel">
        {tab === 'orders' && <Orders />}
        {tab === 'fills' && <Fills />}
        {tab === 'positions' && <Positions />}
      </div>
    </section>
  );
}
