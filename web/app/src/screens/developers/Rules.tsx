// The rules (spec 09): spec 05 in short, for someone who is about to trade.

import { useEffect } from 'preact/hooks';
import css from './developers.module.css';

export function Rules() {
  useEffect(() => {
    document.title = 'The rules of the Distributed Stock Exchange';
  }, []);
  return (
    <div class={css.developers}>
      <h1>The rules</h1>
      <p class={css.lead}>
        The exchange behaves as a US equities venue does. The companies are invented and the money
        is play money; the rules are real.
      </p>

      <section class={css.part} aria-labelledby="day">
        <h2 id="day">The trading day</h2>
        <ol>
          <li>
            <strong>Pre-open.</strong> Orders are taken and wait. An indicative price says where the
            opening auction would cross now.
          </li>
          <li>
            <strong>Opening auction.</strong> One price for everything that crosses: the price that
            trades the most.
          </li>
          <li>
            <strong>Open.</strong> Orders match as they come.
          </li>
          <li>
            <strong>Closing auction.</strong> Again one price, which becomes the day's close.
          </li>
          <li>
            <strong>Closed.</strong> Day orders expire; orders that stand until cancelled wait for
            the next day.
          </li>
        </ol>
      </section>

      <section class={css.part} aria-labelledby="matching">
        <h2 id="matching">Who trades first</h2>
        <p>
          The best price first; at the same price, the order that came first. Changing an order's
          price, or raising its size, sends it to the back of the queue at its price; lowering its
          size keeps its place.
        </p>
      </section>

      <section class={css.part} aria-labelledby="orders">
        <h2 id="orders">Orders</h2>
        <ul>
          <li>
            <strong>Limit</strong>: at its price or better. What does not trade rests in the book.
          </li>
          <li>
            <strong>Market</strong>: at once, at the best prices there are, never beyond the price
            band.
          </li>
          <li>
            <strong>Stop</strong> and <strong>stop limit</strong>: unseen until the last price
            reaches the stop, then a market or a limit order.
          </li>
          <li>
            <strong>Day</strong>, <strong>until cancelled</strong> (90 trading days at most),{' '}
            <strong>immediate or cancel</strong>, <strong>fill or kill</strong>,{' '}
            <strong>at the open</strong> and <strong>at the close</strong> say how long an order
            stands.
          </li>
          <li>
            <strong>All or none</strong>: never filled in part. It takes no part in an auction.
          </li>
        </ul>
      </section>

      <section class={css.part} aria-labelledby="bands">
        <h2 id="bands">Price bands, pauses and halts</h2>
        <p>
          Each symbol has a band around its reference price. Nothing trades outside it: what is left
          of a limit order beyond it rests at the band, and what is left of a market order is
          cancelled. When the best bid or offer stays at a band for 15 seconds, trading in the
          symbol pauses for five minutes and reopens with an auction; during the pause orders wait,
          as before an opening. A halt is a pause that lasts until it is lifted. Market orders are
          refused while a symbol is halted, and every order can still be cancelled.
        </p>
      </section>

      <section class={css.part} aria-labelledby="own">
        <h2 id="own">Your own orders</h2>
        <p>
          Two orders of the same account never trade with each other. By default the newer one is
          cancelled; in the portfolio's settings, or for one order in the ticket, you can have the
          older cancelled, both, or both reduced.
        </p>
      </section>

      <section class={css.part} aria-labelledby="money">
        <h2 id="money">Money</h2>
        <p>
          Every account starts with $100,000. There is no margin and no short selling: a buy needs
          the cash, a sell needs the shares, and an open order sets them aside. There are no fees.
          Reset the account from the portfolio to start again.
        </p>
      </section>
    </div>
  );
}
