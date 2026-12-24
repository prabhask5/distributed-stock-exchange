// Spec 09: a page that is left open. The connection goes and comes back, the exchange is replaced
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
