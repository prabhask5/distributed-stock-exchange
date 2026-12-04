// Spec 09: the terminal's shell, its welcome, the trade screen and the markets, against a
// fake exchange with a market that is always the same. The screenshots are the look that
// was approved: a change to one is a design change.

import { expect, settled, test } from './exchange';

const desk = (name: string) => name === 'desk';

test.describe('a first visit', () => {
  test('is offered play money, and one button makes the account', async ({ page }) => {
    await page.goto('/');
    const welcome = page.getByRole('dialog', { name: 'Welcome' });
    await expect(welcome.getByRole('heading')).toHaveText('You have $100,000 of play money.');
    await expect(welcome).toContainText('Prices are simulated');
    await expect(page).toHaveScreenshot('welcome.png');

    await welcome.getByRole('button', { name: 'Start trading' }).click();
    await expect(welcome).toHaveCount(0);
    await expect(page.getByText('swift-otter-4821')).toBeVisible();
    // And on coming back it is not asked again.
    await page.reload();
    await expect(page.getByText('swift-otter-4821')).toBeVisible();
    await expect(page.getByRole('dialog')).toHaveCount(0);
  });

  test('says so when the exchange does not open an account, and can be tried again', async ({
    page,
    exchange,
  }) => {
    await exchange.set({ guests: false });
    await page.goto('/');
    const welcome = page.getByRole('dialog', { name: 'Welcome' });
    // The browser reports the 503 itself; that is not the terminal's error.
    page.removeAllListeners('console');
    await welcome.getByRole('button', { name: 'Start trading' }).click();
    await expect(welcome.getByRole('alert')).toHaveText(
      'The exchange did not open an account: exchange busy.',
    );
    await exchange.set({ guests: true });
    await welcome.getByRole('button', { name: 'Start trading' }).click();
    await expect(welcome).toHaveCount(0);
  });
});

test.describe('the trade screen', () => {
  test('shows the symbol, its book, its tape and its chart', async ({ page, visit }, info) => {
    await visit('/s/QUILO');
    await settled(page);
    await expect(page).toHaveTitle('QUILO on the Distributed Stock Exchange');
    await expect(page.getByTestId('last')).toHaveText('48.62');
    await expect(page.getByRole('banner').first()).toContainText('DSE');
    const book = page.getByRole('region', { name: 'Order book' });
    await expect(book.getByRole('button')).toHaveCount(20);
    await expect(book).toContainText('Spread 0.02');
    await expect(book).toContainText('Mid 48.620');
    if (desk(info.project.name)) {
      await expect(page.getByText('Quillon Logistics')).toBeVisible();
      await expect(page.getByText('43.38 to 53.02')).toBeVisible();
    }
    // The ticket proposes the price that would trade now and one round lot.
    if (desk(info.project.name)) {
      const ticket = page.getByRole('region', { name: 'Order ticket' });
      await expect(ticket.getByLabel('Limit price', { exact: true })).toHaveValue('48.63');
      await expect(ticket.getByRole('button', { name: 'Buy 100 QUILO' })).toBeEnabled();
      await ticket.getByRole('radio', { name: 'Sell' }).click();
      await expect(ticket.getByLabel('Limit price', { exact: true })).toHaveValue('48.61');
      await ticket.getByRole('radio', { name: 'Buy' }).click();
    }
    await expect(page).toHaveScreenshot('trade.png');
  });

  test('takes a price from the book into the ticket, places the order, shows it and cancels it', async ({
    page,
    visit,
    exchange,
  }, info) => {
    await visit('/s/QUILO');
    await settled(page);
    const pane = (name: string) =>
      desk(info.project.name)
        ? Promise.resolve()
        : page
            .getByRole('navigation', { name: 'Parts of the trade screen' })
            .getByRole('button', { name })
            .click();
    // The best bid: selling there would trade, so the ticket turns to sell.
    await page.getByRole('button', { name: /^Bid 48\.61,/ }).click();
    await pane('Trade');
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await expect(ticket.getByRole('radio', { name: 'Sell' })).toBeChecked();
    await expect(ticket.getByLabel('Limit price', { exact: true })).toHaveValue('48.61');

    // A bid of the visitor's own, below the market: it rests.
    await ticket.getByRole('radio', { name: 'Buy' }).click();
    await ticket.getByLabel('Limit price', { exact: true }).fill('48.55');
    await ticket.getByRole('button', { name: 'Limit price up' }).click();
    await expect(ticket.getByLabel('Limit price', { exact: true })).toHaveValue('48.56');
    await ticket.getByRole('button', { name: '500' }).click();
    await expect(ticket).toContainText('$24,280.00');
    await ticket.getByRole('button', { name: 'Buy 500 QUILO' }).click();

    // The ticket is ready for the next one.
    await expect(ticket.getByRole('button', { name: 'Buy 500 QUILO' })).toBeEnabled();
    await pane('Orders');
    const blotter = page.getByRole('region', { name: 'Your orders and positions' });
    await expect(blotter.getByRole('row', { name: /QUILO Buy 48\.56 500 0/ })).toBeVisible();
    const sent = (await exchange.heard()).find((message) => message.type === 'order.new');
    expect(sent).toMatchObject({
      symbol: 'QUILO',
      side: 'buy',
      order_type: 'limit',
      time_in_force: 'day',
      quantity: 500,
      price: '48.56',
    });
    // The book says an order of the visitor's rests at that price, and the money is set aside.
    await pane('Book');
    await expect(
      page.getByRole('button', { name: /^Bid 48\.56,.*yours among them$/ }),
    ).toBeVisible();
    if (desk(info.project.name)) {
      await expect(page.getByRole('banner').first()).toContainText('$75,720.00');
      await expect(page).toHaveScreenshot('trade-with-an-order.png');
    }

    await pane('Orders');
    await blotter.getByRole('button', { name: 'Cancel buy 500 QUILO at 48.56' }).click();
    await expect(blotter).toContainText('No open orders.');
  });

  test('says before sending what the account cannot pay for, and after what the exchange refused', async ({
    page,
    visit,
  }, info) => {
    await visit('/s/ZEPHA');
    await settled(page);
    if (!desk(info.project.name)) {
      await page
        .getByRole('navigation', { name: 'Parts of the trade screen' })
        .getByRole('button', { name: 'Trade' })
        .click();
    }
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await ticket.getByLabel('Limit price', { exact: true }).fill('880.00');
    await ticket.getByLabel('Shares', { exact: true }).fill('200');
    await expect(ticket.getByRole('status')).toHaveText(
      'That is $176,000.00; you have $100,000.00 to buy with.',
    );
    await expect(ticket.getByRole('button', { name: 'Buy 200 ZEPHA' })).toBeDisabled();
    await ticket.getByRole('radio', { name: 'Sell' }).click();
    await expect(ticket.getByRole('status')).toHaveText('You have no ZEPHA to sell.');

    // An odd lot: the terminal lets it by, the exchange does not.
    await ticket.getByRole('radio', { name: 'Buy' }).click();
    await ticket.getByLabel('Shares', { exact: true }).fill('50');
    await ticket.getByRole('button', { name: 'Buy 50 ZEPHA' }).click();
    await expect(ticket.getByRole('status')).toHaveText(
      'quantity must be a multiple of the round lot',
    );
  });

  test('moves with the exchange: a level, a print, the last price', async ({
    page,
    visit,
    exchange,
  }, info) => {
    await visit('/s/QUILO');
    await settled(page);
    await exchange.say(
      {
        type: 'book.update',
        v: 1,
        symbol: 'QUILO',
        seq: 41,
        bids: [{ price: '48.61', quantity: 0, orders: 0 }],
        asks: [{ price: '48.63', quantity: 7700, orders: 9 }],
      },
      {
        type: 'trade',
        v: 1,
        symbol: 'QUILO',
        trade_id: '901',
        price: '48.63',
        quantity: 300,
        aggressor: 'buy',
        condition: 'regular',
        time: '2026-12-02T14:30:01.000000Z',
      },
      {
        type: 'stats',
        v: 1,
        symbol: 'QUILO',
        open: '48.20',
        high: '48.81',
        low: '47.96',
        last: '48.63',
        previous_close: '48.20',
        lower_band: '43.38',
        upper_band: '53.02',
        volume: 158300,
      },
    );
    await expect(page.getByTestId('last')).toHaveText('48.63');
    await expect(page.getByRole('button', { name: /^Bid 48\.61,/ })).toHaveCount(0);
    await expect(
      page.getByRole('button', { name: 'Ask 48.63, 7,700 shares in 9 orders' }),
    ).toBeVisible();
    await expect(
      page.getByRole('region', { name: 'Trades' }).getByRole('listitem').first(),
    ).toContainText('14:30:01');
    if (desk(info.project.name)) {
      await expect(page.getByText('158,300')).toBeVisible();
    }
  });

  test('asks for the book again when an update is missing', async ({ page, visit, exchange }) => {
    await visit('/s/QUILO');
    await settled(page);
    const before = (await exchange.heard()).filter(
      (message) => message.type === 'subscribe',
    ).length;
    // 41 never comes.
    await exchange.say({ type: 'book.update', v: 1, symbol: 'QUILO', seq: 42, bids: [], asks: [] });
    await expect
      .poll(
        async () =>
          (await exchange.heard()).filter((message) => message.type === 'subscribe').length,
      )
      .toBe(before + 1);
    const again = (await exchange.heard()).filter((message) => message.type === 'subscribe').at(-1);
    expect(again?.channels).toEqual(['book:QUILO:20']);
    await expect(page.getByRole('region', { name: 'Order book' }).getByRole('button')).toHaveCount(
      20,
    );
  });

  test('says when the connection is lost and comes back by itself', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    await exchange.drop();
    await expect(page.getByText('Connection lost. Connecting again…')).toBeVisible();
    await expect(page.getByText('Connection lost. Connecting again…')).toHaveCount(0, {
      timeout: 10_000,
    });
    await expect(page.getByRole('region', { name: 'Order book' }).getByRole('button')).toHaveCount(
      20,
    );
  });

  test('says why when the exchange ends the connection, and connects again when asked', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    await exchange.say({ type: 'kick', v: 1, reason: 'signed_in_elsewhere' });
    await expect(
      page.getByText('This account is now open in another window or on another device.'),
    ).toBeVisible();
    await exchange.drop();
    // It does not come back by itself: the other window would be put out in turn.
    const subscriptions = (await exchange.heard()).filter(
      (message) => message.type === 'subscribe',
    ).length;
    await page.waitForTimeout(1500);
    expect((await exchange.heard()).filter((message) => message.type === 'subscribe').length).toBe(
      subscriptions,
    );
    await page.getByRole('button', { name: 'Connect again' }).click();
    await expect(page.getByText('This account is now open')).toHaveCount(0);
    await expect
      .poll(
        async () =>
          (await exchange.heard()).filter((message) => message.type === 'subscribe').length,
      )
      .toBeGreaterThan(subscriptions);
  });

  test('changes symbol from the header and remembers the last one', async ({ page, visit }) => {
    await visit('/s/QUILO');
    await settled(page);
    await page.getByLabel('Symbol').selectOption('NIMBQ');
    await expect(page).toHaveURL(/\/s\/NIMBQ$/);
    await expect(page.getByTestId('last')).toHaveText('24.02');
    await page.goto('/');
    await expect(page.getByTestId('last')).toHaveText('24.02');
    await page.goBack();
    await page.goBack();
    await expect(page.getByTestId('last')).toHaveText('48.62');
  });
});

test.describe('on a phone', () => {
  test('the trade screen is one part at a time, chosen at the bottom', async ({
    page,
    visit,
  }, info) => {
    test.skip(desk(info.project.name), 'reason: a desk shows every part at once');
    await visit('/s/QUILO');
    await settled(page);
    const parts = page.getByRole('navigation', { name: 'Parts of the trade screen' });
    await expect(page.getByRole('region', { name: 'Order ticket' })).toBeHidden();
    await parts.getByRole('button', { name: 'Trade' }).click();
    await expect(page.getByRole('region', { name: 'Order ticket' })).toBeVisible();
    await expect(page.getByRole('region', { name: 'Order book' })).toBeHidden();
    await expect(page).toHaveScreenshot('trade-ticket.png');
    await parts.getByRole('button', { name: 'Chart' }).click();
    await expect(page.getByRole('img', { name: 'Candles of QUILO' })).toBeVisible();
    await parts.getByRole('button', { name: 'Orders' }).click();
    await expect(page.getByRole('tab', { name: /Open orders/ })).toBeVisible();
  });
});

test.describe('the markets', () => {
  test('lists every market with its phase and its symbols with where they trade', async ({
    page,
    visit,
  }, info) => {
    await visit('/markets');
    await expect(page).toHaveTitle('Markets on the Distributed Stock Exchange');
    const main = page.getByRole('region', { name: 'main' });
    await expect(main).toContainText('Open');
    await expect(main.getByRole('row')).toHaveCount(5);
    await expect(page.getByRole('region', { name: 'micro' })).toContainText('Closed');
    const quilo = main.getByRole('row', { name: /QUILO/ });
    await expect(quilo).toContainText('48.62');
    await expect(quilo).toContainText('▲ +0.87%');
    await expect(main.getByRole('row', { name: /MIRRW/ })).toContainText('▼ −0.49%');
    await expect(main.getByRole('row', { name: /KORVI/ })).toContainText('0.00%');
    if (desk(info.project.name)) {
      await expect(quilo).toContainText('Quillon Logistics');
    }
    await expect(page).toHaveScreenshot('markets.png');

    await quilo.getByRole('link', { name: 'QUILO' }).click();
    await expect(page).toHaveURL(/\/s\/QUILO$/);
    await settled(page);
    await page.getByRole('link', { name: 'Markets' }).click();
    await expect(page.getByRole('link', { name: 'Markets' })).toHaveAttribute(
      'aria-current',
      'page',
    );
  });
});

test('an address that is no screen says so and leads back', async ({ page, visit }) => {
  await visit('/nowhere/at/all');
  await expect(
    page.getByRole('heading', { name: 'There is no page at this address.' }),
  ).toBeVisible();
  await page.getByRole('link', { name: 'Go to the trade screen' }).click();
  await expect(page.getByTestId('last')).toBeVisible();
});

test('every answer of the terminal carries the content security policy, and the page breaks none of it', async ({
  page,
  visit,
}) => {
  const policies: (string | undefined)[] = [];
  page.on('response', (response) => {
    if (response.request().resourceType() === 'document') {
      policies.push(response.headers()['content-security-policy']);
    }
  });
  await visit('/s/QUILO');
  await settled(page);
  expect(policies).toHaveLength(1);
  expect(policies[0]).toContain("script-src 'self'");
  expect(policies[0]).toContain("style-src 'self'");
  // The fixture fails the test if the browser refused anything.
});
