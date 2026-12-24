// Spec 09: the terminal on the windows people have, from the smallest phone to a tablet, both
// ways up: nothing runs off the side, and what a visitor needs can be reached.

import { expect, settled, test } from './exchange';

const kWindows = [
  { what: 'a small phone', width: 320, height: 568 },
  { what: 'a phone', width: 390, height: 844 },
  { what: 'a small phone on its side', width: 568, height: 320 },
  { what: 'a phone on its side', width: 844, height: 390 },
  { what: 'a tablet held upright', width: 768, height: 1024 },
  { what: 'a tablet on its side', width: 1024, height: 768 },
];
const kScreens = ['/s/QUILO', '/markets', '/portfolio', '/leaderboard', '/how-it-works', '/rules'];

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
      const here = page.locator('nav[aria-label="Screens"] a[aria-current="page"]');
      await expect(here).toBeInViewport({ ratio: 0.99 });
      await expect(page.getByRole('button', { name: /swift-otter/ })).toBeInViewport({
        ratio: 0.99,
      });
      const wide = await page.evaluate(() => document.documentElement.scrollWidth);
      expect(wide, `${path} at ${width}`).toBeLessThanOrEqual(width);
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
