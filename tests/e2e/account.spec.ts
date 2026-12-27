// § Website: the portfolio, the leaderboard, and who the visitor is (the account menu, sign-in
// with GitHub and what becomes of a guest account), against the fake exchange.

import { readFileSync } from 'node:fs';
import { expect, test } from './exchange';

const desk = (name: string) => name.startsWith('desk');

test.describe('the portfolio', () => {
  test('says what the account is worth and how it got there', async ({ page, visit }, info) => {
    await visit('/portfolio');
    await expect(page).toHaveTitle('Portfolio on the Distributed Stock Exchange');
    await expect(page.getByRole('heading', { name: 'swift-otter-4821' })).toBeVisible();
    await expect(page.getByText('Guest account')).toBeVisible();
    const account = page.getByRole('region', { name: 'Account' });
    // 300 QUILO at 48.62 and $100,000.00: 114,586.00; bought at 48.10.
    await expect(account.getByRole('definition').nth(0)).toHaveText('$114,586.00');
    await expect(account).toContainText('Today+$126.00');
    await expect(account).toContainText('Since the start+$14,586.00');
    await expect(account).toContainText('Return+14.59%');
    await expect(account).toContainText('Unrealized+$156.00');
    const positions = page.getByRole('region', { name: 'Positions' });
    // A phone has no room for what it cost.
    await expect(
      positions.getByRole('row', {
        name: desk(info.project.name)
          ? /QUILO 300 48\.10 48\.62 \$14,586\.00 \+\$156\.00/
          : /QUILO 300 48\.62 \$14,586\.00 \+\$156\.00/,
      }),
    ).toBeVisible();
    const executions = page.getByRole('region', { name: 'Executions' });
    await expect(executions.getByRole('row', { name: /QUILO Buy Fill 48\.10 300/ })).toBeVisible();
    if (desk(info.project.name)) {
      await expect(page).toHaveScreenshot('portfolio.png');
    }
  });

  test('gives the executions as CSV', async ({ page, visit }) => {
    await visit('/portfolio');
    const executions = page.getByRole('region', { name: 'Executions' });
    await expect(executions.getByRole('row')).toHaveCount(2);
    const saved = page.waitForEvent('download');
    await executions.getByRole('button', { name: 'Download CSV' }).click();
    const file = await saved;
    expect(file.suggestedFilename()).toBe('executions.csv');
    const text = readFileSync((await file.path()) ?? '', 'utf8');
    expect(text).toBe(
      'time,symbol,side,type,order_id,exec_id,price,quantity,last_price,last_quantity,status\n' +
        '2026-12-02T14:02:11.000000Z,QUILO,buy,trade,6990,E1-6990,48.10,300,48.10,300,filled\n',
    );
  });

  test('resets the account after asking, and keeps a setting', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/portfolio');
    await expect(page.getByRole('region', { name: 'Positions' }).getByRole('row')).toHaveCount(2);
    await page.getByRole('button', { name: 'Reset the account' }).click();
    const asking = page.getByRole('dialog', { name: 'Reset the account' });
    await expect(asking.getByRole('heading')).toHaveText('Start again with $100,000.00?');
    await asking.getByRole('button', { name: 'Keep the account as it is' }).click();
    await expect(asking).toHaveCount(0);
    await page.getByRole('button', { name: 'Reset the account' }).click();
    await page
      .getByRole('dialog', { name: 'Reset the account' })
      .getByRole('button', { name: 'Reset', exact: true })
      .click();
    await expect(page.getByRole('dialog')).toHaveCount(0);
    await expect(page.getByRole('region', { name: 'Positions' })).toContainText(
      'No shares held yet.',
    );

    await page.getByLabel('When an order meets one of your own').selectOption('cancel_both');
    await expect
      .poll(
        async () =>
          (
            await (
              await fetch(`${exchange.url}/api/v1/account`, {
                headers: { Cookie: 'dse_session=x' },
              })
            ).json()
          ).self_trade,
      )
      .toBe('cancel_both');
  });
});

test.describe('the leaderboard', () => {
  test('ranks the people and marks the visitor, below the rest when not among them', async ({
    page,
    visit,
  }, info) => {
    await visit('/leaderboard');
    await expect(page).toHaveTitle('Leaderboard of the Distributed Stock Exchange');
    const rows = page.getByRole('row');
    await expect(rows.nth(1)).toContainText('octo-fake');
    await expect(rows.nth(1)).toContainText('+31.25%');
    await expect(rows.nth(4)).toContainText('-3.07%');
    const own = page.locator('tr[aria-current="true"]');
    await expect(own).toContainText('17');
    await expect(own).toContainText('swift-otter-4821');
    await expect(page.getByText('212 accounts ranked.')).toBeVisible();
    await expect(page.getByText(/as of 14:29:50\./)).toBeVisible();
    const asked = page.waitForRequest((request) =>
      request.url().endsWith('/api/v1/leaderboard?period=all'),
    );
    await page.getByRole('radio', { name: 'All time' }).click();
    await asked;
    if (desk(info.project.name)) {
      await expect(page).toHaveScreenshot('leaderboard.png');
    }
  });
});

test.describe('who the visitor is', () => {
  test('the account menu leads to the portfolio and out of the account', async ({
    page,
    visit,
  }) => {
    await visit('/s/QUILO');
    await page.getByRole('button', { name: /swift-otter-4821/ }).click();
    const menu = page.getByRole('menu');
    await expect(menu).toContainText('A guest account lives in this browser.');
    // No sign-in where the exchange has none.
    await expect(menu.getByRole('menuitem', { name: /GitHub/ })).toHaveCount(0);
    await menu.getByRole('menuitem', { name: 'Portfolio and settings' }).click();
    await expect(page).toHaveURL(/\/portfolio$/);
    await page.getByRole('button', { name: /swift-otter-4821/ }).click();
    await page.getByRole('menuitem', { name: 'Leave this guest account' }).click();
    await expect(page.getByRole('dialog', { name: 'Welcome' })).toBeVisible();
  });

  test('is offered sign-in with GitHub where the exchange has it', async ({
    page,
    visit,
    exchange,
  }) => {
    await exchange.set({ github: true });
    await page.goto('/');
    const welcome = page.getByRole('dialog', { name: 'Welcome' });
    await expect(
      welcome.getByRole('link', { name: 'Sign in with GitHub instead' }),
    ).toHaveAttribute('href', '/api/v1/auth/github');
    await visit('/');
    await page.getByRole('button', { name: /swift-otter-4821/ }).click();
    await expect(
      page.getByRole('menuitem', { name: 'Sign in with GitHub to keep it' }),
    ).toHaveAttribute('href', '/api/v1/auth/github');
  });

  test('back from GitHub with a guest account, chooses what becomes of it', async ({
    page,
    visit,
    exchange,
  }, info) => {
    await visit('/?auth=merge');
    const choosing = page.getByRole('dialog', { name: 'Your guest account' });
    await expect(choosing.getByRole('heading')).toHaveText('You traded here as a guest.');
    // The address no longer says it: a reload does not ask again.
    await expect(page).toHaveURL(/\/$/);
    if (desk(info.project.name)) {
      await expect(page).toHaveScreenshot('merge.png');
    }
    await choosing.getByRole('button', { name: "Add the guest's to my account" }).click();
    await expect(choosing).toHaveCount(0);
    await expect(page.getByRole('button', { name: /octo-fake/ })).toBeVisible();
    const merged = (await exchange.heard()).length;
    expect(merged).toBeGreaterThan(0);
  });

  test('says when the sign-in with GitHub did not complete', async ({ page, visit }) => {
    await visit('/?auth=failed');
    await expect(
      page.getByText('The sign-in with GitHub did not complete. Nothing changed.'),
    ).toBeVisible();
    await page.getByRole('button', { name: 'Dismiss' }).click();
    await expect(page.getByText('The sign-in with GitHub did not complete.')).toHaveCount(0);
  });
});
