// Spec 09's performance budgets, measured in Chromium at a desk: the largest paint of the
// trade screen, and no long task while the book changes 200 times a second. The bundle's
// size is held by scripts/e2e.sh when it builds.

import type { CDPSession } from '@playwright/test';
import { expect, settled, test } from './exchange';

/** How much slower than this machine the CPU is made, as a modest laptop is (spec 09). */
const kSlower = 4;

// Chromium tells long tasks, and its processor can be slowed; the budgets are a desk's.
const elsewhere = ({
  browserName,
  viewport,
}: {
  browserName: string;
  viewport: { width: number } | null;
}) => browserName !== 'chromium' || (viewport?.width ?? 0) < 1000;
test.skip(elsewhere, 'reason: Chromium at a desk');

async function slowed(session: CDPSession): Promise<void> {
  await session.send('Emulation.setCPUThrottlingRate', { rate: kSlower });
}

test('the trade screen paints within 1.5 s', async ({ page, context, visit }) => {
  await slowed(await context.newCDPSession(page));
  await visit('/s/QUILO');
  await settled(page);
  const largest = await page.evaluate(
    () =>
      new Promise<number>((done) => {
        new PerformanceObserver((list) => {
          const entries = list.getEntries();
          done(entries.at(-1)?.startTime ?? 0);
        }).observe({ type: 'largest-contentful-paint', buffered: true });
      }),
  );
  test.info().annotations.push({ type: 'lcp', description: `${Math.round(largest)} ms` });
  expect(largest).toBeGreaterThan(0);
  expect(largest).toBeLessThanOrEqual(1500);
});

test('no task takes more than 50 ms while the book changes 200 times a second', async ({
  page,
  context,
  visit,
  exchange,
}) => {
  await visit('/s/QUILO');
  await settled(page);
  await slowed(await context.newCDPSession(page));
  await page.evaluate(() => {
    const seen: number[] = [];
    (window as unknown as { longTasks: number[] }).longTasks = seen;
    new PerformanceObserver((list) => {
      for (const entry of list.getEntries()) {
        seen.push(entry.duration);
      }
    }).observe({ type: 'longtask' });
  });
  await exchange.stream('QUILO', 200, 5);
  // The book moves under it; the last of the stream is drawn.
  await expect.poll(async () => (await exchange.heard()).length).toBeGreaterThan(0);
  await page.waitForTimeout(5500);
  const longest = await page.evaluate(
    () => (window as unknown as { longTasks: number[] }).longTasks,
  );
  test
    .info()
    .annotations.push({ type: 'long tasks', description: JSON.stringify(longest.map(Math.round)) });
  expect(longest.filter((duration) => duration > 50)).toEqual([]);
  // And what is drawn is the book as it ended, not one that fell behind.
  await expect(
    page.getByRole('region', { name: 'Trades' }).getByRole('listitem').first(),
  ).toContainText('48.62');
});
