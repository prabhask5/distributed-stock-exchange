// The rules (§ Website): § Market rules in short, for someone who is about to trade.

import { useEffect } from 'preact/hooks';
import css from './about.module.css';

export function Rules() {
  useEffect(() => {
    document.title = 'DSE - Rules';
  }, []);
  return (
    <div class={css.page}>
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
          <li>
            <strong>Others see</strong> all of a limit order, a part of it at a time, or nothing. At
            one price the orders that show go first. One in the middle of the spread is not seen
            either, and trades halfway between the best bid and the best offer.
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
          Every account starts with $100,000. A buy needs the cash, a sell needs the shares, and an
          open order sets them aside. An order can be allowed to borrow what is missing, money or
          shares: up to twice what you are worth. When too little of it is your own, the exchange
          closes positions for you. Reset the account from the portfolio to start again.
        </p>
        <p>
          An order that trades at once pays 0.3 cents a share; one that waited in the book gets 0.2.
          Auctions are free.
        </p>
      </section>

      <section class={css.part} aria-labelledby="night">
        <h2 id="night">The night</h2>
        <p>
          While the market is closed the exchange settles: fees and rewards, interest on what you
          owe, dividends for whoever had the shares at the close. A split gives you more shares,
          each worth that much less. A company that cannot pay its lenders trades for one last day,
          and then its shares are worth nothing; new companies come in its place. Orders of a market
          whose companies have changed are cancelled.
        </p>
      </section>

      <section class={css.part} aria-labelledby="makers">
        <h2 id="makers">Lead market makers</h2>
        <p>
          Each company has a simulated market maker that has promised to be there all day, with a
          bid and an offer at most 4 % apart. How well it keeps that is on the trade screen, under
          the company's name.
        </p>
      </section>
    </div>
  );
}
