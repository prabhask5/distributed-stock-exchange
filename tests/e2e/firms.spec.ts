// § Website: the simulated firms' pages, against the fake exchange: who they are, what they do on
// the floor, and how a visitor stands against them.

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
  await expect(rows).toHaveCount(10);
  await expect(page.getByText('812,400')).toBeVisible();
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
  await expect(rows).toHaveCount(10);
});

test('the floor opens on the company that moves the most and goes on by the second', async ({
  page,
  visit,
  exchange,
}, info) => {
  await visit('/floor');
  await expect(page).toHaveTitle('DSE - Floor');
  const lanes = page.getByRole('main').locator('ul').first().getByRole('listitem');
  // Its price, ten firms and people.
  await expect(lanes).toHaveCount(12);
  await expect(page.getByText('KORVI falls 3.4%')).toBeVisible();
  await expect(page.getByText('Waits for the closing bell, in 6 h 30 min')).toBeVisible();
  const happened = page.getByRole('complementary', { name: 'What just happened' });
  await expect(happened).toContainText(
    'Counterwick Capital buys KORVI, betting that it comes back.',
  );
  await expect(happened).toContainText('sold $168,420 of ZEPHA at once');
  await expect(happened).toContainText('traded in the auction of 8 companies.');
  await expect(happened).toContainText('9 s ago');
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('floor.png');
  }

  const trend = page.getByRole('img', { name: /^Trendrow Partners: 33 trades/ });
  await expect(trend).toBeVisible();
  await exchange.say({
    type: 'floor.update',
    v: 1,
    symbol: 'KORVI',
    time: '2026-12-02T14:30:01.000000Z',
    price: '64.20',
    sides: [{ firm: 'trendrow-partners', bought: 0, sold: 25000, trades: 2 }],
  });
  await expect(page.getByRole('img', { name: /^Trendrow Partners: 35 trades/ })).toBeVisible();
  if (!phone(info.project.name)) {
    await expect(lanes.first()).toContainText('64.20');
  }

  const company = page.getByLabel('Company');
  await company.selectOption('*');
  // No price of all of them.
  await expect(lanes).toHaveCount(11);
  await company.selectOption('QUILO');
  await expect(lanes).toHaveCount(12);
  await expect
    .poll(async () =>
      (await exchange.heard()).filter(
        (message) =>
          message.type === 'unsubscribe' &&
          (message.channels as string[] | undefined)?.includes('floor:KORVI'),
      ),
    )
    .toHaveLength(1);
});

test('a second that is missing on the floor has it asked for anew', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/floor');
  await expect(page.getByText('KORVI falls 3.4%')).toBeVisible();
  await exchange.say({
    type: 'floor.update',
    v: 1,
    symbol: 'KORVI',
    time: '2026-12-02T14:30:05.000000Z',
    sides: [],
  });
  await expect
    .poll(async () =>
      (await exchange.heard()).filter(
        (message) =>
          message.type === 'subscribe' &&
          (message.channels as string[] | undefined)?.includes('floor:KORVI'),
      ),
    )
    .toHaveLength(2);
  await expect(page.getByText('KORVI falls 3.4%')).toBeVisible();
});

test('a trade of the visitor is on the floor in amber', async ({ page, visit, exchange }) => {
  await visit('/floor');
  const people = page.getByRole('img', { name: /^People/ });
  // Its middle, what was bought, what was sold, and the mark of the move.
  await expect(people.locator('path')).toHaveCount(4);
  await exchange.say({
    type: 'exec',
    v: 1,
    exec_type: 'trade',
    exec_id: 'E1-8001',
    order_id: '8001',
    symbol: 'KORVI',
    side: 'buy',
    order_type: 'market',
    time_in_force: 'ioc',
    quantity: 100,
    last_price: '64.05',
    last_quantity: 100,
    leaves: 0,
    filled: 100,
    status: 'filled',
    trade_id: '990',
    time: '2026-12-02T14:29:40.000000Z',
  });
  await expect(people.locator('path')).toHaveCount(5);
});

test('the leaderboard says how the visitor stands against each firm', async ({
  page,
  visit,
}, info) => {
  await visit('/leaderboard');
  await page.getByRole('radio', { name: 'Against the firms' }).click();
  await expect(page).toHaveURL(/\/leaderboard\/firms$/);
  await expect(page.getByText('7 of 10').first()).toBeVisible();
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
    await expect(more).toBeHidden();
    await bar.getByRole('link', { name: 'Floor' }).click();
    await expect(page).toHaveURL(/\/floor$/);
    return;
  }
  const traders = bar.getByRole('link', { name: 'Traders' });
  await expect(traders).toBeHidden();
  await more.click();
  await expect(more).toHaveAttribute('aria-expanded', 'true');
  for (const name of ['Traders', 'Floor', 'How it works', 'Rules']) {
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
  await expect(more).toHaveAttribute('data-here', 'true');
});

test('where nobody is simulated the pages say so', async ({ page, visit, exchange }) => {
  await exchange.set({ simulated: false });
  await visit('/traders');
  await expect(page.getByText('everyone you trade with is a person')).toBeVisible();
  await visit('/floor');
  await expect(page.getByText('there are no firms to watch')).toBeVisible();
  await visit('/leaderboard/firms');
  await expect(page.getByText('there are no firms to beat')).toBeVisible();
});
