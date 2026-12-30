// § Website: the terminal on the windows people have, from the smallest phone to a tablet, both
// ways up: nothing runs off the side, and what a visitor needs can be reached.

import { expect, settled, test } from './exchange';

const kWindows = [
  { what: 'a small phone', width: 320, height: 568 },
  { what: 'a phone', width: 390, height: 844 },
  { what: 'a small phone on its side', width: 568, height: 320 },
  { what: 'a phone on its side', width: 844, height: 390 },
  { what: 'a tablet held upright', width: 768, height: 1024 },
  { what: 'a tablet on its side', width: 1024, height: 768 },
  { what: 'a small laptop', width: 1366, height: 768 },
];
const kScreens = [
  '/',
  '/s/QUILO',
  '/markets',
  '/portfolio',
  '/leaderboard',
  '/leaderboard/firms',
  '/traders',
  '/traders/counterwick-capital',
  '/traders/small-001',
  '/floor',
  '/wire',
  '/control',
  '/speed',
  '/how-it-works',
  '/rules',
];

// The tests make their own window sizes: one browser is enough, and `desk` is it.
const one = (name: string) => name === 'desk';

for (const { what, width, height } of kWindows) {
  test(`fits ${what}, every screen`, async ({ page, visit }, info) => {
    test.skip(!one(info.project.name), 'reason: the test makes its own window sizes');
    await page.setViewportSize({ width, height });
    for (const path of kScreens) {
      await visit(path);
      if (path.startsWith('/s/')) {
        await settled(page);
      }
      // The screen's name in the bar, or More where that is behind it.
      const link = page.locator('nav[aria-label="Screens"] a[aria-current="page"]:visible');
      const more = page.getByRole('button', { name: 'More', exact: true });
      await expect(link.or(more).first()).toBeVisible();
      const here = (await link.count()) > 0 ? link : more;
      await expect(here).toBeInViewport({ ratio: 0.99 });
      await expect(page.getByRole('button', { name: /swift-otter/ })).toBeInViewport({
        ratio: 0.99,
      });
      const wide = await page.evaluate(() => document.documentElement.scrollWidth);
      expect(wide, `${path} at ${width}`).toBeLessThanOrEqual(width);
      const main = await page.getByRole('main').evaluate((it) => it.scrollWidth - it.clientWidth);
      expect(main, `${path} at ${width}`).toBeLessThanOrEqual(0);
      // Nor is a table cut off by the part of the page it is in, which would not say so.
      const cut = await page.evaluate(() =>
        [...document.querySelectorAll('main section:not([aria-label]) table')]
          .filter((table) => {
            const part = table.closest('section');
            const right = part?.getBoundingClientRect().right ?? 0;
            return table.getBoundingClientRect().right > right + 1;
          })
          .map((table) => table.closest('section')?.getAttribute('aria-labelledby')),
      );
      expect(cut, `${path} at ${width}`).toEqual([]);
    }
  });

  test(`an order can be changed and cancelled on ${what}`, async ({ page, visit }, info) => {
    test.skip(!one(info.project.name), 'reason: the test makes its own window sizes');
    await page.setViewportSize({ width, height });
    await visit('/s/QUILO');
    await settled(page);
    const parts = page.getByRole('navigation', { name: 'Parts of the trade screen' });
    const phone = await parts.isVisible();
    if (phone) {
      await parts.getByRole('button', { name: 'Trade' }).click();
    }
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await ticket.getByLabel('Limit price', { exact: true }).fill('48.55');
    await ticket.getByRole('button', { name: 'Buy 100 QUILO' }).click();
    if (phone) {
      await parts.getByRole('button', { name: 'Orders' }).click();
    }
    for (const does of ['Change', 'Cancel']) {
      const button = page.getByRole('button', { name: `${does} buy 100 QUILO at 48.55` });
      await expect(button).toBeInViewport({ ratio: 0.99 });
    }
  });

  test(`can be begun on ${what}`, async ({ page }, info) => {
    test.skip(!one(info.project.name), 'reason: the test makes its own window sizes');
    await page.setViewportSize({ width, height });
    await page.goto('/');
    const heading = page.getByRole('heading', { name: /play money/ });
    await expect(heading).toBeInViewport({ ratio: 0.99 });
    // By scrolling as a person does, not by a click that finds its own way.
    await heading.hover();
    await page.mouse.wheel(0, 600);
    const begin = page.getByRole('button', { name: 'Start trading' });
    await expect(begin).toBeInViewport({ ratio: 0.99 });
    await expect(page.getByRole('button', { name: /quick tour/ })).toBeInViewport({ ratio: 0.99 });
    await begin.click();
    await expect(page.getByRole('dialog')).toHaveCount(0);
  });
}
