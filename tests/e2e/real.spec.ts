// § Website and § Product, against the real exchange: the three services of `dse-all-in-one`
// serving the built terminal, as `docker run` of the gateway's image does. What only the
// whole can show: a first visit to a placed order, and what one visitor does seen by another.

import { spawn, type ChildProcess } from 'node:child_process';
import { mkdtempSync, writeFileSync, mkdirSync, rmSync } from 'node:fs';
import { createServer } from 'node:net';
import { tmpdir } from 'node:os';
import { join, resolve } from 'node:path';
import { test as base, expect, type Page } from '@playwright/test';

const kRoot = resolve(__dirname, '../..');
const kBuild = join(kRoot, process.env.DSE_BUILD_DIR ?? 'build/dev');

/**
 * The seconds of continuous trading of a market that is open for as long as a test runs: its day is
 * half over now (tests/fakes/open-day.sh says why one of 24 hours will not do).
 */
function openDay(now: number): number {
  return Math.floor((2 * now) / (2 * Math.floor(now / 86000) + 1)) - 3;
}

/** One market, open all day, one symbol. */
const kSeed = `
[[market]]
id = 1
name = "main"
closed_seconds = 1
pre_open_seconds = 1
continuous_seconds = ${openDay(Math.floor(Date.now() / 1000))}
closing_call_seconds = 1
closing_cutoff_seconds = 0

[[instrument]]
symbol = "TESTA"
market = 1
name = "Example A"
sector = "Technology"
reference_price = "100.00"
volatility = 2000
`;

function freePort(): Promise<number> {
  return new Promise((done) => {
    const probe = createServer();
    probe.listen(0, '127.0.0.1', () => {
      const address = probe.address();
      probe.close(() => done(typeof address === 'object' && address !== null ? address.port : 0));
    });
  });
}

interface Real {
  url: string;
}

const test = base.extend<{ real: Real }>({
  // Playwright reads a fixture's needs from this pattern, and this one needs none.
  // eslint-disable-next-line no-empty-pattern
  real: async ({}, use) => {
    const directory = mkdtempSync(join(tmpdir(), 'dse-e2e-'));
    mkdirSync(join(directory, 'seed'));
    writeFileSync(join(directory, 'seed', 'exchange.toml'), kSeed);
    const http = await freePort();
    const health = await freePort();
    const child: ChildProcess = spawn(
      join(kBuild, 'deploy/all-in-one/dse-all-in-one'),
      [
        join(kBuild, 'data-service/dse-data-service'),
        join(kBuild, 'matching-engine/dse-matching-engine'),
        join(kBuild, 'fix-gateway/dse-fix-gateway'),
      ],
      {
        env: {
          PATH: process.env.PATH ?? '',
          DSE_DATA_DIR: join(directory, 'state'),
          DSE_SEED_DIR: join(directory, 'seed'),
          DSE_HEALTH_ADDR: `127.0.0.1:${health}`,
          DSE_FIX_ADDR: `127.0.0.1:${await freePort()}`,
          DSE_HTTP_ADDR: `127.0.0.1:${http}`,
          DSE_WEB_DIR: join(kRoot, 'web/app/dist'),
          DSE_JOURNAL_SYNC: 'none',
          // What is tested here is one visitor's order seen by another: no bots in the book.
          DSE_SIM: 'off',
          DSE_MAX_ORDERS: '10000',
          DSE_JOURNAL_SEGMENT_RECORDS: '4096',
        },
        stdio: 'ignore',
      },
    );
    const url = `http://127.0.0.1:${http}`;
    // Ready when the whole says so (the gateway's health is the container's: it is ready when
    // the other two are) and the market is open, which only its engine can say.
    const deadline = Date.now() + 90_000;
    for (;;) {
      const healthy = await fetch(`http://127.0.0.1:${health}/health`)
        .then((answer) => answer.ok)
        .catch(() => false);
      const ready =
        healthy &&
        (await fetch(`${url}/api/v1/instruments`)
          .then(async (answer) =>
            answer.ok
              ? (
                  (await answer.json()) as { instruments: { phase: string; upper_band?: string }[] }
                ).instruments.some(
                  (one) => one.phase === 'continuous' && one.upper_band !== undefined,
                )
              : false,
          )
          .catch(() => false));
      if (ready) {
        break;
      }
      if (Date.now() > deadline || child.exitCode !== null) {
        child.kill();
        throw new Error('the exchange did not become ready');
      }
      await new Promise((wait) => setTimeout(wait, 200));
    }
    await use({ url });
    child.kill('SIGTERM');
    await new Promise((done) => child.once('exit', done));
    rmSync(directory, { recursive: true, force: true });
  },
});

// Once, in Chromium at a desk: what is tested here is the exchange, not the browser.
const elsewhere = ({
  browserName,
  viewport,
}: {
  browserName: string;
  viewport: { width: number } | null;
}) => browserName !== 'chromium' || (viewport?.width ?? 0) < 1000;
test.skip(elsewhere, 'reason: once');
// A whole exchange starts for each: one at a time.
test.describe.configure({ mode: 'serial', timeout: 120_000 });

async function guest(page: Page, url: string): Promise<void> {
  await page.goto(`${url}/s/TESTA`);
  await page.getByRole('button', { name: 'Start trading' }).click();
  await expect(page.getByRole('dialog', { name: 'Welcome' })).toHaveCount(0);
}

test('a first visit reaches a funded account and a placed order in under 2 s', async ({
  page,
  real,
}) => {
  const began = Date.now();
  await page.goto(`${real.url}/s/TESTA`);
  await page.getByRole('button', { name: 'Start trading' }).click();
  const ticket = page.getByRole('region', { name: 'Order ticket' });
  await ticket.getByLabel('Limit price', { exact: true }).fill('99.50');
  await ticket.getByRole('button', { name: 'Buy 100 TESTA' }).click();
  const blotter = page.getByRole('region', { name: 'Your orders and positions' });
  await expect(blotter.getByRole('row', { name: /TESTA Buy Limit 99\.50 100 0/ })).toBeVisible();
  const took = Date.now() - began;
  test.info().annotations.push({ type: 'first byte to a placed order', description: `${took} ms` });
  expect(took).toBeLessThan(2000);
  // The money is set aside, as the gateway counts it.
  await expect(page.getByRole('banner').first()).toContainText('$90,050.00');
});

test('what one visitor does is seen by another, and each sees only their own', async ({
  browser,
  real,
}) => {
  const one = await (await browser.newContext()).newPage();
  const two = await (await browser.newContext()).newPage();
  await guest(one, real.url);
  await guest(two, real.url);

  const ticket = one.getByRole('region', { name: 'Order ticket' });
  await ticket.getByLabel('Limit price', { exact: true }).fill('99.00');
  await ticket.getByLabel('Shares', { exact: true }).fill('300');
  await ticket.getByRole('button', { name: 'Buy 300 TESTA' }).click();

  // The other visitor's book has the bid, and it is not marked as theirs.
  const theirs = two
    .getByRole('region', { name: 'Order book' })
    .getByRole('button', { name: /^Bid 99\.00, 300 shares in 1 order$/ });
  await expect(theirs).toBeVisible();
  // The first sees it as their own.
  await expect(
    one.getByRole('button', { name: /^Bid 99\.00, 300 shares in 1 order, yours among them$/ }),
  ).toBeVisible();
  await expect(two.getByRole('region', { name: 'Your orders and positions' })).toContainText(
    'No open orders.',
  );

  // A change of price moves the level for both; a cancel takes it away for both.
  const blotter = one.getByRole('region', { name: 'Your orders and positions' });
  await blotter.getByRole('button', { name: 'Change buy 300 TESTA at 99.00' }).click();
  await blotter.getByLabel('Price', { exact: true }).fill('99.10');
  await blotter.getByRole('button', { name: 'Change order' }).click();
  await expect(
    two.getByRole('button', { name: /^Bid 99\.10, 300 shares in 1 order$/ }),
  ).toBeVisible();
  await blotter.getByRole('button', { name: 'Cancel all', exact: true }).click();
  await expect(two.getByRole('region', { name: 'Order book' })).toContainText(
    'No orders rest in this book',
  );
  await expect(blotter).toContainText('No open orders.');
});

test('the exchange refuses what its market rules refuse, and the ticket says why', async ({
  page,
  real,
}) => {
  await guest(page, real.url);
  const ticket = page.getByRole('region', { name: 'Order ticket' });
  // Off the tick: the engine's reason.
  await ticket.getByLabel('Limit price', { exact: true }).fill('99.005');
  await ticket.getByRole('button', { name: 'Buy 100 TESTA' }).click();
  await expect(ticket.getByRole('status')).toContainText('price');
  // Beyond what the account can pay: the ticket's own, before anything is sent.
  await ticket.getByLabel('Limit price', { exact: true }).fill('99.00');
  await ticket.getByLabel('Shares', { exact: true }).fill('2000');
  await expect(ticket.getByRole('status')).toHaveText(
    'That is $198,000.00; you have $100,000.00 to buy with.',
  );
});
