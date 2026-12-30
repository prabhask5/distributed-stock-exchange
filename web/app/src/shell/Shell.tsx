// The frame every screen sits in (§ Website): the bar with the way to each screen and who the
// visitor is, what the connection is doing when it is not simply there, and the welcome.

import type { ComponentChildren } from 'preact';
import { useEffect, useRef, useState } from 'preact/hooks';
import {
  balances,
  becomeGuest,
  kicked,
  link,
  logout,
  me,
  merge,
  reconnect,
  signIn,
  site,
} from '../data/store';
import { money } from '../format';
import { follow, route } from '../router';
import { Button, Dialog, Notice } from '../ui';
import { Bells, Happens, SoundItem } from './Bells';
import { Mark } from './Mark';
import { Owner } from './Owner';
import css from './shell.module.css';
import { startTour, Tour } from './Tour';

const kKicks: Record<string, string> = {
  signed_in_elsewhere: 'This account is now open in another window or on another device.',
  account_closed: 'This account was merged into another or is no longer there.',
  rate_limit: 'This page sent more than the exchange takes from one connection.',
};

function To({
  href,
  current,
  tour,
  behind = false,
  children,
}: {
  href: string;
  current: boolean;
  /** Behind More in a window too narrow for every screen. */
  behind?: boolean;
  /** What the tour calls it, for a stop that is about it. */
  tour?: string;
  children: ComponentChildren;
}) {
  const link = useRef<HTMLAnchorElement>(null);
  // On a narrow phone the menu is wider than the screen: it shows where the visitor is.
  useEffect(() => {
    if (current) {
      link.current?.scrollIntoView({ block: 'nearest', inline: 'nearest' });
    }
  }, [current]);
  return (
    <a
      ref={link}
      class={behind ? `${css.to} ${css.behind}` : css.to}
      href={href}
      aria-current={current ? 'page' : undefined}
      data-tour={tour}
      onClick={(event) => follow(event, href)}
    >
      {children}
    </a>
  );
}

/** The screens of a wide bar that a narrow one has behind More. */
const kWide = [
  { href: '/leaderboard', screen: 'leaderboard', name: 'Leaderboard' },
  { href: '/traders', screen: 'traders', name: 'Traders' },
  { href: '/floor', screen: 'floor', name: 'Floor' },
  { href: '/wire', screen: 'wire', name: 'Wire' },
] as const;
/** Those that are behind More in any. */
const kMore = [
  { href: '/control', screen: 'control', name: 'Control room' },
  { href: '/speed', screen: 'speed', name: 'Speed' },
  { href: '/how-it-works', screen: 'how-it-works', name: 'How it works' },
  { href: '/rules', screen: 'rules', name: 'Rules' },
] as const;

/** The screens that are not in the bar, a press away. */
function More({ at }: { at: string }) {
  const [open, setOpen] = useState(false);
  const box = useRef<HTMLDivElement>(null);
  const here = kMore.some((one) => one.screen === at);
  const hereWhenNarrow = here || kWide.some((one) => one.screen === at);
  useEffect(() => setOpen(false), [at]);
  useEffect(() => {
    if (!open) {
      return undefined;
    }
    const onPress = (event: PointerEvent) => {
      if (box.current !== null && !box.current.contains(event.target as Node)) {
        setOpen(false);
      }
    };
    addEventListener('pointerdown', onPress);
    return () => removeEventListener('pointerdown', onPress);
  }, [open]);
  return (
    <div
      class={css.moreBox}
      ref={box}
      onKeyDown={(event) => {
        if (event.key === 'Escape' && open) {
          setOpen(false);
          box.current?.querySelector('button')?.focus();
        }
      }}
    >
      <button
        type="button"
        class={css.moreButton}
        aria-expanded={open}
        aria-controls="more-screens"
        data-here={here ? 'always' : hereWhenNarrow ? 'narrow' : 'no'}
        data-tour="how-it-works leaderboard"
        onClick={() => setOpen(!open)}
      >
        More
      </button>
      <div id="more-screens" class={css.drop} hidden={!open}>
        {[...kWide, ...kMore].map((one, i) => (
          <a
            key={one.href}
            href={one.href}
            class={i < kWide.length ? css.narrow : undefined}
            aria-current={one.screen === at ? 'page' : undefined}
            onClick={(event) => {
              setOpen(false);
              follow(event, one.href);
            }}
          >
            {one.name}
          </a>
        ))}
        <SoundItem />
      </div>
    </div>
  );
}

function Welcome() {
  const [busy, setBusy] = useState(false);
  const [fault, setFault] = useState<string>();
  const begin = (withTour: boolean) => {
    setBusy(true);
    setFault(undefined);
    becomeGuest()
      .then(() => {
        if (withTour) {
          startTour();
        }
      })
      .catch((error: unknown) => {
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
          DSE is a game played on a working stock exchange. The companies are invented and prices
          are simulated; the order book, the matching and the rules are a real exchange’s.
        </p>
        <p>
          You trade with other visitors and with simulated traders. Whoever grows their account the
          most leads the board.
        </p>
        <div class={css.begin}>
          <Button kind="primary" wide disabled={busy} onClick={() => begin(false)}>
            {busy ? 'Opening your account…' : 'Start trading'}
          </Button>
          <Button wide disabled={busy} onClick={() => begin(true)}>
            Take a quick tour first
          </Button>
        </div>
        {site.value?.github === true && (
          <a class={css.github} href="/api/v1/auth/github">
            Sign in with GitHub instead
          </a>
        )}
        {fault !== undefined && (
          <p class={css.fault} role="alert">
            {fault}
          </p>
        )}
      </div>
    </Dialog>
  );
}

/** Who is signed in, their buying power, and what they can do about who they are. */
function Who() {
  const who = me.value;
  const [open, setOpen] = useState(false);
  const menu = useRef<HTMLDivElement>(null);
  useEffect(() => {
    if (!open) {
      return undefined;
    }
    const onPress = (event: PointerEvent) => {
      if (menu.current !== null && !menu.current.contains(event.target as Node)) {
        setOpen(false);
      }
    };
    addEventListener('pointerdown', onPress);
    return () => removeEventListener('pointerdown', onPress);
  }, [open]);
  if (who === null || who === undefined) {
    return null;
  }
  const guest = who.account.kind === 'guest';
  return (
    <div class={css.whoBox} ref={menu}>
      <button
        type="button"
        class={css.who}
        aria-haspopup="menu"
        aria-expanded={open}
        onClick={() => setOpen(!open)}
        onKeyDown={(event) => event.key === 'Escape' && setOpen(false)}
      >
        {who.account.avatar !== undefined && (
          <img src={who.account.avatar} alt="" width={20} height={20} />
        )}
        <span>{who.account.name}</span>
        <span class={css.power}>{money(balances.value?.buying_power ?? who.cash)}</span>
      </button>
      {open && (
        <div
          class={css.menu}
          role="menu"
          onKeyDown={(event) => event.key === 'Escape' && setOpen(false)}
        >
          <p>{guest ? 'A guest account lives in this browser.' : 'Signed in with GitHub.'}</p>
          {guest && site.value?.github === true && (
            <a role="menuitem" href="/api/v1/auth/github">
              Sign in with GitHub to keep it
            </a>
          )}
          <a
            role="menuitem"
            href="/portfolio"
            onClick={(event) => (setOpen(false), follow(event, '/portfolio'))}
          >
            Portfolio and settings
          </a>
          <button type="button" role="menuitem" onClick={() => (setOpen(false), startTour())}>
            Take the tour
          </button>
          <button
            type="button"
            role="menuitem"
            onClick={() => {
              setOpen(false);
              void logout();
            }}
          >
            {guest ? 'Leave this guest account' : 'Sign out'}
          </button>
        </div>
      )}
    </div>
  );
}

/**
 * Back from GitHub with a guest account in this browser and an account of the person's own
 * already there (§ Web API): what becomes of the guest is theirs to say.
 */
function Merge() {
  const [busy, setBusy] = useState(false);
  const [fault, setFault] = useState<string>();
  const choose = (keep: 'both' | 'guest' | 'github') => {
    setBusy(true);
    setFault(undefined);
    merge(keep).catch((error: unknown) => {
      setBusy(false);
      setFault(error instanceof Error ? error.message : 'The exchange did not answer.');
    });
  };
  return (
    <Dialog title="Your guest account">
      <div class={css.welcome}>
        <h1>You traded here as a guest.</h1>
        <p>
          Your GitHub account already has its own money and shares. What should become of the
          guest's?
        </p>
        <div class={css.begin}>
          <Button kind="primary" wide disabled={busy} onClick={() => choose('both')}>
            Add the guest's to my account
          </Button>
          <Button wide disabled={busy} onClick={() => choose('guest')}>
            Keep the guest's, drop my account's
          </Button>
          <Button wide disabled={busy} onClick={() => choose('github')}>
            Drop the guest's
          </Button>
        </div>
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
          <Mark />
          DSE
        </a>
        <nav class={css.nav} aria-label="Screens">
          <To href="/" current={at === 'board'}>
            Big board
          </To>
          <To href="/trade" current={at === 'trade'}>
            Trade
          </To>
          <To href="/markets" current={at === 'markets'}>
            Markets
          </To>
          <To href="/portfolio" current={at === 'portfolio'}>
            Portfolio
          </To>
          {kWide.map((one) => (
            <To
              key={one.href}
              href={one.href}
              behind
              current={at === one.screen}
              {...(one.screen === 'leaderboard' ? { tour: one.screen } : {})}
            >
              {one.name}
            </To>
          ))}
          <More at={at} />
        </nav>
        <div class={css.right}>
          <span class={css.simulated}>Simulated prices, play money</span>
          <Bells />
          <Owner />
          {who !== null && who !== undefined && <Who />}
        </div>
      </header>
      <div aria-live="polite">
        <Happens />
        {kick !== undefined && (
          <Notice>
            {kKicks[kick] ?? 'The exchange closed this connection.'}{' '}
            <Button kind="quiet" onClick={reconnect}>
              Connect again
            </Button>
          </Notice>
        )}
        {signIn.value === 'failed' && (
          <Notice>
            The sign-in with GitHub did not complete. Nothing changed.{' '}
            <Button kind="quiet" onClick={() => (signIn.value = undefined)}>
              Dismiss
            </Button>
          </Notice>
        )}
        {kick === undefined && link.value === 'closed' && (
          <Notice>Connection lost. Connecting again…</Notice>
        )}
      </div>
      {/* It scrolls, so the keyboard can reach it. */}
      <main class={css.screen} tabIndex={0}>
        {children}
      </main>
      <Tour />
      {who === null && <Welcome />}
      {signIn.value === 'merge' && who !== null && who !== undefined && <Merge />}
    </div>
  );
}

export function Lost() {
  return (
    <div class={css.lost}>
      <h1>There is no page at this address.</h1>
      <a href="/" onClick={(event) => follow(event, '/')}>
        Go to the big board
      </a>
    </div>
  );
}
