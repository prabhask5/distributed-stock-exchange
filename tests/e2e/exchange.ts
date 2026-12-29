// What every browser test starts from: a fake exchange of its own (tests/fakes/exchange)
// serving the built terminal, a clock that stands still at the fake market's moment, and a
// page that fails its test when the browser reports an error (a refused script or style
// under the content security policy is one).

import { spawn, type ChildProcess } from 'node:child_process';
import { resolve } from 'node:path';
import { test as base, expect, type Page } from '@playwright/test';

/** The moment the fake market stands at. */
export const kNow = '2026-12-02T14:30:00Z';

const kFake = resolve(__dirname, '../fakes/exchange/fake_exchange.mjs');
const kTerminal = resolve(__dirname, '../../web/app/dist');

export class Exchange {
  constructor(
    readonly url: string,
    private readonly process: ChildProcess,
  ) {}

  private async post(path: string, body: unknown): Promise<void> {
    const answer = await fetch(`${this.url}/__fake/${path}`, {
      method: 'POST',
      body: JSON.stringify(body),
    });
    expect(answer.status).toBe(200);
  }

  /** Has the exchange say these messages to whoever follows their channels. */
  say(...messages: object[]): Promise<void> {
    return this.post('say', { messages });
  }

  set(what: {
    guests?: boolean;
    simulated?: boolean;
    github?: boolean;
    silent?: boolean;
    sessions?: boolean;
    owner?: boolean;
  }): Promise<void> {
    return this.post('set', what);
  }

  /** Has the exchange change `symbol`'s book `rate` times a second for `seconds`. */
  stream(symbol: string, rate: number, seconds: number): Promise<void> {
    return this.post('stream', { symbol, rate, seconds });
  }

  /** Closes every WebSocket, as a network that went away does; the open orders may end meanwhile. */
  drop(orders?: 'end'): Promise<void> {
    return this.post('drop', { orders });
  }

  /** Every message clients have sent, oldest first. */
  async heard(): Promise<{ type: string; [member: string]: unknown }[]> {
    return (await (await fetch(`${this.url}/__fake/heard`)).json()) as { type: string }[];
  }

  stop(): void {
    this.process.kill();
  }
}

function startExchange(): Promise<Exchange> {
  return new Promise((done, failed) => {
    const child = spawn(process.execPath, [kFake, kTerminal], {
      stdio: ['ignore', 'pipe', 'inherit'],
    });
    child.once('error', failed);
    child.once('exit', (code) => failed(new Error(`the fake exchange ended with status ${code}`)));
    child.stdout?.once('data', (line: Buffer) => {
      const port = /listening on (\d+)/.exec(line.toString())?.[1];
      if (port === undefined) {
        failed(new Error(`the fake exchange said ${line.toString()}`));
      } else {
        done(new Exchange(`http://127.0.0.1:${port}`, child));
      }
    });
  });
}

interface Fixtures {
  exchange: Exchange;
  /** Opens a path of the terminal as a visitor who already has a guest account. */
  visit: (path: string) => Promise<void>;
  /** The test takes files of the page away, or has it name some that are refused: the browser reports those. */
  filesGoMissing: boolean;
}

export const test = base.extend<Fixtures>({
  // Playwright reads a fixture's needs from this pattern, and this one needs none.
  // eslint-disable-next-line no-empty-pattern
  exchange: async ({}, use) => {
    const exchange = await startExchange();
    await use(exchange);
    exchange.stop();
  },
  baseURL: async ({ exchange }, use) => {
    await use(exchange.url);
  },
  filesGoMissing: [false, { option: true }],
  page: async ({ page, filesGoMissing, browserName }, use) => {
    const errors: string[] = [];
    // WebKit says this of a request that is on its way when the page is left: the page asks nobody
    // but the server it came from, whose answers no such check is made of.
    const leaves = (text: string): boolean =>
      browserName === 'webkit' && text.includes('due to access control checks');
    page.on('console', (message) => {
      // A visitor without a session is told so with a 401, which the browser itself reports.
      const expected =
        (message.text().includes('401') && message.location().url.endsWith('/api/v1/account')) ||
        leaves(message.text()) ||
        (filesGoMissing &&
          ((message.text().includes('404') && message.location().url.includes('/assets/')) ||
            /beacon\.min\.js|cdn-cgi/.test(message.text() + message.location().url)));
      if (message.type() === 'error' && !expected) {
        const from = message.location();
        errors.push(`${message.text()} (${from.url}:${from.lineNumber})`);
      }
    });
    page.on('pageerror', (error) => {
      if (!leaves(String(error))) {
        errors.push(String(error));
      }
    });
    await page.clock.setFixedTime(new Date(kNow));
    await use(page);
    expect(errors, 'the browser reported no error').toEqual([]);
  },
  visit: async ({ page, context, exchange }, use) => {
    await use(async (path) => {
      await context.addCookies([
        { name: 'dse_session', value: 'dse_FAKEFAKEFAKE.FAKE', url: exchange.url, httpOnly: true },
      ]);
      await page.goto(path);
    });
  },
});

/** A part of the trade screen, which a phone shows one at a time and opens on the chart. */
export type Part = 'Chart' | 'Book' | 'Trade' | 'Orders';

/** Waits until the trade screen has its book, its tape and its chart; a phone is then on `part`. */
export async function settled(page: Page, part: Part = 'Book'): Promise<void> {
  await expect(
    page.locator('section[aria-label="Order book"], [aria-label="Order book"]').first(),
  ).toBeAttached();
  await expect(page.locator('[aria-label="Trades"] li').first()).toBeAttached();
  await expect(page.getByText('Loading the chart…')).toHaveCount(0);
  const parts = page.getByRole('navigation', { name: 'Parts of the trade screen' });
  if (await parts.isVisible()) {
    await parts.getByRole('button', { name: part }).click();
  }
}

export { expect };
