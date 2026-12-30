// § Website: the simulated traders' pages, against the fake exchange: who they are, what they have
// made, and how a visitor stands against them.

import { expect, test } from './exchange';

const looked = (name: string) => name === 'desk' || name === 'phone';
const phone = (name: string) => name.startsWith('phone');

test('the traders are the firms, each with what it does, and a page of its own', async ({
  page,
  visit,
}, info) => {
  await visit('/traders');
  await expect(page).toHaveTitle('DSE - Traders');
  const rows = page.getByRole('main').getByRole('listitem');
  // And one that went under.
  await expect(rows).toHaveCount(25);
  const row = rows.filter({ hasText: 'Counterwick Capital' });
  await expect(row).toContainText('Contrarian');
  await expect(row).toContainText('+$5,230');
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('traders.png');
  }
  // Anywhere on the row leads there.
  await row.click();
  await expect(page).toHaveURL(/\/traders\/counterwick-capital$/);
  await expect(page).toHaveTitle('DSE - Counterwick Capital');
  await expect(page.getByRole('heading', { level: 1 })).toHaveText('Counterwick Capital');
  await expect(page.getByText('If a price moved more than 1% in two minutes')).toBeVisible();
  const day = page.getByText('Last trading day, bought and sold').locator('..');
  await expect(day.getByRole('listitem').first()).toContainText('bought +');
  await expect(day.getByRole('listitem').last()).toContainText('sold −');
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('trader.png');
  }
  await page.getByRole('link', { name: 'All traders' }).click();
  await expect(rows).toHaveCount(25);
  await rows.filter({ hasText: 'Ashlock Capital' }).click();
  await expect(page.getByRole('heading', { level: 1 })).toHaveText('Ashlock Capital');
  await expect(page.getByText('Went under')).toBeVisible();
  await page.getByRole('link', { name: 'Who came after it' }).click();
  await expect(page.getByRole('heading', { level: 1 })).toHaveText('Cindervane Capital');
  await expect(page.getByText('It began when Ashlock Capital went under')).toBeVisible();
});

test('the small traders are ranked by what they made, today or for as long as it is kept', async ({
  page,
  visit,
}, info) => {
  await visit('/traders');
  await page.getByRole('radio', { name: 'Small traders' }).click();
  const rows = page.getByRole('main').getByRole('listitem');
  await expect(rows).toHaveCount(120);
  const first = await rows.first().innerText();
  await page.getByRole('radio', { name: 'All time' }).click();
  await expect(rows.first()).not.toHaveText(first);
  await page.getByLabel('In order of').selectOption('name');
  await expect(rows.first()).toContainText('allin_ali');
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('small-traders.png');
  }
  await rows.first().click();
  await expect(page.getByRole('heading', { level: 1 })).toHaveText('allin_ali');
  await expect(page.getByText(/It has lost everything/)).toBeVisible();
  const over = page.getByRole('region', { name: /made over time/ });
  await expect(over.locator('svg')).toBeVisible();
  const all = await over.innerText();
  await over.getByRole('radio', { name: 'Week' }).click();
  await expect(over).not.toHaveText(all);
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('small-trader.png');
  }
});

test('the leaderboard says how the visitor stands against each firm', async ({
  page,
  visit,
}, info) => {
  await visit('/leaderboard');
  await page.getByRole('radio', { name: 'Against the firms' }).click();
  await expect(page).toHaveURL(/\/leaderboard\/firms$/);
  await expect(page.getByText('16 of 24').first()).toBeVisible();
  const row = page.getByRole('row', { name: /Trendrow Partners/ });
  await expect(row).toContainText('−$137.50');
  const own = page.locator('tr[aria-current="true"]');
  await expect(own).toContainText('swift-otter-4821 (you)');
  await expect(own).toContainText('+$220.40');
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('against-the-firms.png');
  }
  await page.getByRole('radio', { name: 'People' }).click();
  await expect(page).toHaveURL(/\/leaderboard$/);
  await expect(page.getByText('212 accounts ranked.')).toBeVisible();
});

test('where the bar has no room for every screen, the others are behind More', async ({
  page,
  visit,
}, info) => {
  await visit('/markets');
  const more = page.getByRole('button', { name: 'More', exact: true });
  const bar = page.getByRole('navigation', { name: 'Screens' });
  if (!phone(info.project.name)) {
    // At a desk only what is seldom asked for is.
    await bar.getByRole('link', { name: 'Floor' }).click();
    await expect(page).toHaveURL(/\/floor$/);
    await more.click();
    await bar.getByRole('link', { name: 'Control room' }).click();
    await expect(page).toHaveURL(/\/control$/);
    await expect(more).toHaveAttribute('data-here', 'always');
    return;
  }
  const traders = bar.getByRole('link', { name: 'Traders' });
  await expect(traders).toBeHidden();
  await more.click();
  await expect(more).toHaveAttribute('aria-expanded', 'true');
  for (const name of ['Traders', 'Floor', 'Wire', 'Control room', 'Rules']) {
    await expect(bar.getByRole('link', { name })).toBeInViewport({ ratio: 0.99 });
  }
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('more.png');
  }
  // It closes with Escape, with a press beside it, and with a choice.
  await page.keyboard.press('Escape');
  await expect(traders).toBeHidden();
  await expect(more).toBeFocused();
  await more.click();
  await page.getByRole('main').click({ position: { x: 20, y: 400 } });
  await expect(traders).toBeHidden();
  await visit('/markets');
  await more.click();
  await traders.click();
  await expect(page).toHaveURL(/\/traders$/);
  await expect(traders).toBeHidden();
  await expect(more).toHaveAttribute('data-here', 'narrow');
});

test('where nobody is simulated the pages say so', async ({ page, visit, exchange }) => {
  await exchange.set({ simulated: false });
  await visit('/traders');
  await expect(page.getByText('everyone you trade with is a person')).toBeVisible();
  await visit('/leaderboard/firms');
  await expect(page.getByText('there are no firms to beat')).toBeVisible();
});
