// § Website: every screen and every dialog passes axe's checks (WCAG 2.1 A and AA), at a desk
// and on a phone. A rule is never switched off to make a screen pass.

import AxeBuilder from '@axe-core/playwright';
import type { Page } from '@playwright/test';
import { expect, settled, test } from './exchange';

// axe reads the page, which is the same in every browser.
const notChromium = ({ browserName }: { browserName: string }) => browserName !== 'chromium';
test.skip(notChromium, 'reason: Chromium only');

async function violations(page: Page): Promise<string[]> {
  const found = await new AxeBuilder({ page })
    .withTags(['wcag2a', 'wcag2aa', 'wcag21a', 'wcag21aa'])
    .analyze();
  return found.violations.map(
    (violation) =>
      `${violation.id}: ${violation.help} (${violation.nodes.map((node) => node.target.join(' ')).join('; ')})`,
  );
}

for (const [name, path] of [
  ['the big board', '/'],
  ['the trade screen', '/s/QUILO'],
  ['the markets', '/markets'],
  ['the portfolio', '/portfolio'],
  ['the leaderboard', '/leaderboard'],
  ['the results against the firms', '/leaderboard/firms'],
  ['the traders', '/traders'],
  ['a trader', '/traders/counterwick-capital'],
  ['a small trader', '/traders/small-001'],
  ['the floor', '/floor'],
  ['the wire', '/wire'],
  ['the control room', '/control'],
  ['how fast it is', '/speed'],
  ['how it works', '/how-it-works'],
  ['the rules', '/rules'],
  ['an address that is none', '/nowhere'],
] as const) {
  test(`${name} has no accessibility violation`, async ({ page, visit }) => {
    await visit(path);
    if (path === '/s/QUILO') {
      await settled(page);
    } else {
      await expect(page.getByRole('main')).not.toBeEmpty();
      await page.waitForLoadState('networkidle');
    }
    expect(await violations(page)).toEqual([]);
  });
}

test('the welcome, the tour, the ticket in full, the search and the menus have no accessibility violation', async ({
  page,
  visit,
}, info) => {
  await page.goto('/');
  await expect(page.getByRole('dialog', { name: 'Welcome' })).toBeVisible();
  expect(await violations(page)).toEqual([]);
  await page.getByRole('button', { name: 'Take a quick tour first' }).click();
  await expect(page.getByRole('dialog', { name: 'Quick tour' })).toBeVisible();
  expect(await violations(page)).toEqual([]);

  await visit('/s/QUILO');
  await settled(page);
  if (info.project.name.startsWith('phone')) {
    await page
      .getByRole('navigation', { name: 'Parts of the trade screen' })
      .getByRole('button', { name: 'Trade' })
      .click();
  }
  const ticket = page.getByRole('region', { name: 'Order ticket' });
  await ticket.getByRole('radio', { name: 'Stop limit' }).click();
  await ticket.getByText('More').click();
  expect(await violations(page)).toEqual([]);

  await page.getByRole('button', { name: 'Symbol: QUILO. Change symbol' }).click();
  await expect(page.getByRole('combobox', { name: 'Search symbols' })).toBeFocused();
  expect(await violations(page)).toEqual([]);
  await page.keyboard.press('Escape');

  await page.getByRole('button', { name: /swift-otter-4821/ }).click();
  await expect(page.getByRole('menu')).toBeVisible();
  expect(await violations(page)).toEqual([]);
  await page.keyboard.press('Escape');

  if (info.project.name.startsWith('phone')) {
    await page.getByRole('button', { name: 'More', exact: true }).click();
    await expect(page.getByRole('link', { name: 'Traders' })).toBeVisible();
    expect(await violations(page)).toEqual([]);
  }
});
