// The HTTP API (spec 08), as far as the terminal asks it.

import type {
  AccountView,
  Candles,
  Credentials,
  Executions,
  Instruments,
  Leaderboard,
  Markets,
  NewCredential,
  Orders,
  SiteConfig,
  Topology,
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
  const said = (await answer.json().catch(() => ({}))) as T & { error?: string };
  if (!answer.ok) {
    throw new ApiError(answer.status, said.error ?? answer.statusText);
  }
  return said;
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
  candles: (symbol: string, interval: number) =>
    ask<Candles>('GET', `/candles?symbol=${encodeURIComponent(symbol)}&interval=${interval}`),
  openOrders: () => ask<Orders>('GET', '/orders'),
  /** A page of the account's execution reports, newest first; `before` is a page's `next`. */
  executions: (before?: string) =>
    ask<Executions>('GET', before === undefined ? '/executions' : `/executions?before=${before}`),
  leaderboard: (period: 'day' | 'all') => ask<Leaderboard>('GET', `/leaderboard?period=${period}`),
  /** Back to the starting balance: open orders cancelled, positions gone. */
  reset: () => ask<AccountView>('POST', '/account/reset', {}),
  settings: (settings: { self_trade: AccountView['self_trade'] }) =>
    ask<AccountView>('PATCH', '/account/settings', settings),
  /** What becomes of the guest account a browser had when its person signed in. */
  merge: (keep: 'both' | 'guest' | 'github') => ask<AccountView>('POST', '/auth/merge', { keep }),
  logout: () => ask<unknown>('POST', '/auth/logout', {}),
  credentials: (kind: 'fix' | 'tokens') => ask<Credentials>('GET', `/credentials/${kind}`),
  /** A new credential; its secret is in the answer and nowhere after. */
  makeCredential: (
    kind: 'fix' | 'tokens',
    made: { label: string; scope?: 'read' | 'trade'; cancel_on_disconnect?: boolean },
  ) => ask<NewCredential>('POST', `/credentials/${kind}`, made),
  revoke: (kind: 'fix' | 'tokens', id: string) =>
    // As everything that changes the account (spec 08), it is JSON from the exchange's page.
    ask<unknown>('DELETE', `/credentials/${kind}?id=${encodeURIComponent(id)}`, {}),
  topology: () => ask<Topology>('GET', '/topology'),
  /** Every order of the account, newest first: the first page, which is what a blotter shows. */
  everyOrder: () => ask<Orders>('GET', '/orders?status=all'),
};
