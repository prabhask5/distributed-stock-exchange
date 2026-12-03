// The frame every screen sits in (spec 09): the bar with the way to each screen and who the
// visitor is, what the connection is doing when it is not simply there, and the welcome.

import type { ComponentChildren } from 'preact';
import { useState } from 'preact/hooks';
import { balances, becomeGuest, kicked, link, me, reconnect } from '../data/store';
import { money } from '../format';
import { follow, route } from '../router';
import { Button, Dialog, Notice } from '../ui';
import css from './shell.module.css';

const kKicks: Record<string, string> = {
  signed_in_elsewhere: 'This account is now open in another window or on another device.',
  account_closed: 'This account was merged into another or is no longer there.',
  rate_limit: 'This page sent more than the exchange takes from one connection.',
  reconnect: 'The exchange asked this page to connect again.',
};

function To({
  href,
  current,
  children,
}: {
  href: string;
  current: boolean;
  children: ComponentChildren;
}) {
  return (
    <a
      class={css.to}
      href={href}
      aria-current={current ? 'page' : undefined}
      onClick={(event) => follow(event, href)}
    >
      {children}
    </a>
  );
}

function Welcome() {
  const [busy, setBusy] = useState(false);
  const [fault, setFault] = useState<string>();
  const begin = () => {
    setBusy(true);
    setFault(undefined);
    becomeGuest().catch((error: unknown) => {
      setBusy(false);
      setFault(
        error instanceof Error && error.message !== ''
          ? `The exchange did not open an account: ${error.message}.`
          : 'The exchange did not answer. Try again in a moment.',
      );
    });
  };
  return (
    <Dialog title="Welcome">
      <div class={css.welcome}>
        <h1>You have $100,000 of play money.</h1>
        <p>
          This is a working stock exchange with invented companies. Prices are simulated; the
          matching, the order book and the rules are real.
        </p>
        <Button kind="primary" wide disabled={busy} onClick={begin}>
          {busy ? 'Opening your account…' : 'Start trading'}
        </Button>
        {fault !== undefined && (
          <p class={css.fault} role="alert">
            {fault}
          </p>
        )}
      </div>
    </Dialog>
  );
}

export function Shell({ children }: { children: ComponentChildren }) {
  const at = route.value.screen;
  const who = me.value;
  const kick = kicked.value;
  return (
    <div class={css.shell}>
      <header class={css.bar}>
        <a class={css.name} href="/" onClick={(event) => follow(event, '/')}>
          DSE
        </a>
        <nav class={css.nav} aria-label="Screens">
          <To href="/" current={at === 'trade'}>
            Trade
          </To>
          <To href="/markets" current={at === 'markets'}>
            Markets
          </To>
        </nav>
        <div class={css.right}>
          <span class={css.simulated}>Simulated prices, play money</span>
          {who !== null && who !== undefined && (
            <span class={css.who}>
              <span>{who.account.name}</span>
              <span class={css.power}>{money(balances.value?.buying_power ?? who.cash)}</span>
            </span>
          )}
        </div>
      </header>
      <div aria-live="polite">
        {kick !== undefined && (
          <Notice>
            {kKicks[kick] ?? 'The exchange closed this connection.'}{' '}
            <Button kind="quiet" onClick={reconnect}>
              Connect again
            </Button>
          </Notice>
        )}
        {kick === undefined && link.value === 'closed' && (
          <Notice>Connection lost. Connecting again…</Notice>
        )}
      </div>
      <main class={css.screen}>{children}</main>
      {who === null && <Welcome />}
    </div>
  );
}

export function Lost() {
  return (
    <div class={css.lost}>
      <h1>There is no page at this address.</h1>
      <a href="/" onClick={(event) => follow(event, '/')}>
        Go to the trade screen
      </a>
    </div>
  );
}
