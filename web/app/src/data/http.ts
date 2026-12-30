// The HTTP API (§ Web API), as far as the terminal asks it.

import type {
  AccountHistory,
  AccountView,
  Candles,
  Companies,
  ExchangeHistory,
  Executions,
  FirmResults,
  Firms,
  Instruments,
  Leaderboard,
  Markets,
  Movers,
  News,
  Orders,
  Races,
  SiteConfig,
  Speed,
  Stories,
  Topology,
  TraderPage,
  Traders,
  Trades,
} from '@dse/api';

/** An answer that was not `2xx`: its status and what the exchange said. */
class ApiError extends Error {
  constructor(
    readonly status: number,
    text: string,
  ) {
    super(text);
  }
}

async function ask<T>(
  method: 'GET' | 'POST' | 'PATCH' | 'DELETE',
  path: string,
  body?: unknown,
): Promise<T> {
  const answer = await fetch(`/api/v1${path}`, {
    method,
    credentials: 'same-origin',
    ...(body === undefined
      ? {}
      : { headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(body) }),
  });
  if (!answer.ok) {
    // The exchange says why; a proxy that does not reach it says it in its own way.
    const said = (await answer.json().catch(() => ({}))) as { error?: string };
    throw new ApiError(answer.status, said.error ?? answer.statusText);
  }
  return (await answer.json()) as T;
}

export const api = {
  config: () => ask<SiteConfig>('GET', '/config'),
  markets: () => ask<Markets>('GET', '/markets'),
  instruments: () => ask<Instruments>('GET', '/instruments'),
  /** Who the browser's session is; `undefined` when it has none. */
  account: async (): Promise<AccountView | undefined> => {
    try {
      return await ask<AccountView>('GET', '/account');
    } catch (error) {
      if (error instanceof ApiError && error.status === 401) {
        return undefined;
      }
      throw error;
    }
  },
  /** A new guest account with play money; the session comes as a cookie. */
  guest: (turnstile?: string) =>
    ask<AccountView>('POST', '/auth/guest', turnstile === undefined ? {} : { turnstile }),
  /** A page of a symbol's candles, newest first; `before` is a page's `next`. */
  candles: (symbol: string, interval: number, before?: string) =>
    ask<Candles>(
      'GET',
      `/candles?symbol=${encodeURIComponent(symbol)}&interval=${interval}${before === undefined ? '' : `&before=${before}`}`,
    ),
  /** A symbol's latest prints, newest first. */
  trades: (symbol: string) => ask<Trades>('GET', `/trades?symbol=${encodeURIComponent(symbol)}`),
  /** Every open order of the account: all the pages of them. */
  openOrders: async (): Promise<Orders['orders']> => {
    const open: Orders['orders'] = [];
    let before = '';
    do {
      const page = await ask<Orders>('GET', `/orders${before}`);
      open.push(...page.orders);
      before = page.next === undefined ? '' : `?before=${page.next}`;
    } while (before !== '');
    return open;
  },
  /** A page of the account's execution reports, newest first; `before` is a page's `next`. */
  executions: (before?: string) =>
    ask<Executions>('GET', before === undefined ? '/executions' : `/executions?before=${before}`),
  leaderboard: (period: 'day' | 'week' | 'month' | 'all') =>
    ask<Leaderboard>('GET', `/leaderboard?period=${period}`),
  /** The simulated firms and what they did today. */
  firms: () => ask<Firms>('GET', '/firms'),
  /** Every simulated trader, the firms and the small ones, and what each has made. */
  traders: () => ask<Traders>('GET', '/traders'),
  trader: (id: string) => ask<TraderPage>('GET', `/traders/one?id=${encodeURIComponent(id)}`),
  news: () => ask<News>('GET', '/news'),
  /** Who bought and who sold a symbol over the last seconds. */
  movers: (symbol: string, seconds: number) =>
    ask<Movers>('GET', `/movers?symbol=${encodeURIComponent(symbol)}&seconds=${seconds}`),
  /** What the companies do beside their price. */
  companies: () => ask<Companies>('GET', '/companies'),
  /** The last races for a price: of a symbol, or of all. */
  races: (symbol?: string) =>
    ask<Races>(
      'GET',
      symbol === undefined ? '/races' : `/races?symbol=${encodeURIComponent(symbol)}`,
    ),
  /** The last hour of the exchange, by the minute. */
  speed: () => ask<Speed>('GET', '/speed'),
  /** The exchange by the trading day, for as long as days are kept. */
  exchangeHistory: () => ask<ExchangeHistory>('GET', '/exchange/history'),
  accountHistory: () => ask<AccountHistory>('GET', '/account/history'),
  /** What the owner of the exchange may let happen, and that it does. */
  stories: () => ask<Stories>('GET', '/stories'),
  letOut: (story: string, symbol?: string) =>
    ask<unknown>('POST', '/headlines', symbol === undefined ? { story } : { story, symbol }),
  /** How people stand against them. */
  firmResults: () => ask<FirmResults>('GET', '/firms/results'),
  /** Back to the starting balance: open orders cancelled, positions gone. */
  reset: () => ask<AccountView>('POST', '/account/reset', {}),
  settings: (settings: { self_trade: AccountView['self_trade'] }) =>
    ask<AccountView>('PATCH', '/account/settings', settings),
  /** What becomes of the guest account a browser had when its person signed in. */
  merge: (keep: 'both' | 'guest' | 'github') => ask<AccountView>('POST', '/auth/merge', { keep }),
  logout: () => ask<unknown>('POST', '/auth/logout', {}),
  topology: () => ask<Topology>('GET', '/topology'),
  /** Every order of the account, newest first: the first page, which is what a blotter shows. */
  everyOrder: () => ask<Orders>('GET', '/orders?status=all'),
};
