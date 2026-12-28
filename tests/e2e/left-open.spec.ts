// § Website: a page that is left open. The connection goes and comes back, the exchange is replaced
// under it, the tab is hidden for hours, the computer sleeps: what the page then shows is what is.

import { expect, settled, test } from './exchange';

// A desk shows every part of the trade screen at once.
test.skip(
  ({ viewport }) => (viewport?.width ?? 0) < 1000,
  'reason: a desk shows every part at once',
);

test('an order that ended while the connection was away is gone when it is back', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/s/QUILO');
  await settled(page);
  const ticket = page.getByRole('region', { name: 'Order ticket' });
  await ticket.getByLabel('Limit price', { exact: true }).fill('48.55');
  await ticket.getByRole('button', { name: 'Buy 100 QUILO' }).click();
  const blotter = page.getByRole('region', { name: 'Your orders and positions' });
  await expect(blotter.getByRole('row', { name: /QUILO Buy Limit 48\.55/ })).toBeVisible();
  await exchange.drop('end');
  await expect(page.getByText('Connection lost. Connecting again…')).toBeVisible();
  await expect(blotter).toContainText('No open orders.');
});

test('an order the connection was lost under is said to be unanswered, and the ticket is free', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/s/QUILO');
  await settled(page);
  await exchange.set({ silent: true });
  const ticket = page.getByRole('region', { name: 'Order ticket' });
  const buy = ticket.getByRole('button', { name: 'Buy 100 QUILO' });
  await buy.click();
  await expect(buy).toBeDisabled();
  await exchange.set({ silent: false });
  await exchange.drop();
  await expect(ticket).toContainText('The connection was lost before the exchange answered.');
  await expect(buy).toBeEnabled();
});

test('a gateway that is replaced by a newer one is no more than a moment to its visitor', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/s/QUILO');
  await settled(page);
  await exchange.say({ type: 'kick', v: 1, reason: 'reconnect' });
  await exchange.drop();
  await expect(page.getByText('Connection lost. Connecting again…')).toBeVisible();
  await expect(page.getByText('Connection lost. Connecting again…')).toHaveCount(0);
  await expect(page.getByRole('button', { name: 'Connect again' })).toHaveCount(0);
  await exchange.stream('QUILO', 200, 1);
  await expect(page.getByRole('region', { name: 'Trades' }).getByRole('listitem')).toHaveCount(32);
});

test('a page whose session ended goes on showing the market, and offers an account', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/s/QUILO');
  await settled(page);
  await exchange.set({ sessions: false });
  await exchange.drop();
  await expect(page.getByRole('dialog', { name: 'Welcome' })).toBeVisible();
  await expect(page.getByRole('button', { name: /swift-otter/ })).toHaveCount(0);
  // The prints of a stream that begins now: the page follows the market still.
  await exchange.stream('QUILO', 200, 1);
  await expect(page.locator('[aria-label="Trades"] li')).toHaveCount(32);
  await exchange.set({ sessions: true });
  await page.getByRole('button', { name: 'Start trading' }).click();
  await expect(page.getByRole('button', { name: /swift-otter/ })).toBeVisible();
});

test('opened while the exchange starts, the page is whole as soon as the exchange is', async ({
  page,
  visit,
}) => {
  let refusals = 0;
  await page.route(/\/api\/v1\/(instruments|markets|config|account)$/, async (route) => {
    refusals += 1;
    await (refusals <= 6
      ? route.fulfill({ status: 200, contentType: 'text/html', body: 'not yet' })
      : route.continue());
  });
  await visit('/s/QUILO');
  await settled(page);
  await expect(page.getByRole('button', { name: /swift-otter/ })).toBeVisible();
});

test('a tab nobody looks at keeps up without drawing, and holds no more for it', async ({
  page,
  visit,
  exchange,
}) => {
  // What a hidden tab is to a page: no animation frame ever comes.
  await page.addInitScript(() => {
    window.requestAnimationFrame = () => 0;
  });
  await visit('/s/QUILO');
  await exchange.stream('QUILO', 200, 3);
  // The stream's last print of the 600 updates.
  await expect(page.locator('[aria-label="Trades"] li')).not.toHaveCount(0);
  await expect(page.getByRole('region', { name: 'Order book' }).getByRole('button')).toHaveCount(
    20,
  );
});

test.describe('while a new version is put in place', () => {
  test.use({ filesGoMissing: true });

  test('a page whose files the gateway does not have, for it is another version, loads itself again', async ({
    page,
    visit,
  }) => {
    // The page is the new gateway's, and its first files are asked of the old one: all of them, then
    // only the parts that load later.
    let missing = 0;
    await page.route(/\/assets\/.*\.js$/, async (route) => {
      const first = /\/assets\/index-/.test(route.request().url());
      if (missing < 2 && first === (missing === 0)) {
        missing += 1;
        await route.fulfill({ status: 404, body: 'not found' });
        return;
      }
      await route.continue();
    });
    await visit('/s/QUILO');
    await settled(page);
    expect(missing).toBe(2);
    await expect(page.getByRole('region', { name: 'Order ticket' })).toBeVisible();
  });

  // What a proxy in front of the gateway puts into its pages (Cloudflare its Web Analytics), and
  // the content security policy or the visitor's ad blocker then refuses, is no file of the page.
  for (const src of [
    'https://static.cloudflareinsights.com/beacon.min.js',
    '/cdn-cgi/scripts/injected.js',
  ]) {
    test(`a script of somebody else's that does not load is no reason to: ${src}`, async ({
      page,
      visit,
    }) => {
      let loads = 0;
      await page.route(/\/s\/QUILO$/, async (route) => {
        loads += 1;
        const answer = await route.fetch();
        const html = (await answer.text()).replace(
          '</body>',
          `<script src="${src}"></script></body>`,
        );
        await route.fulfill({ response: answer, body: html });
      });
      await page.route(/beacon\.min\.js|cdn-cgi/, (route) => route.abort());
      await visit('/s/QUILO');
      await settled(page);
      // Longer than a page that loads itself again waits.
      await new Promise((later) => setTimeout(later, 2_500));
      expect(loads).toBe(1);
    });
  }
});
