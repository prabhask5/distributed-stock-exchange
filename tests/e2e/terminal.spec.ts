// § Website: the terminal's shell, its welcome, the trade screen and the markets, against a
// fake exchange with a market that is always the same. The screenshots are the look that
// was approved: a change to one is a design change.

import { expect, settled, test } from './exchange';

const desk = (name: string) => name.startsWith('desk');

test.describe('a first visit', () => {
  test('is offered play money, and one button makes the account', async ({ page }) => {
    await page.goto('/');
    const welcome = page.getByRole('dialog', { name: 'Welcome' });
    await expect(welcome.getByRole('heading')).toHaveText('You have $100,000 of play money.');
    await expect(welcome).toContainText('prices are simulated');
    await expect(welcome).toContainText('Whoever grows their account the most leads the board.');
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

test('the quick tour shows what is where, part by part, and ends on the trade screen', async ({
  page,
}, info) => {
  await page.goto('/');
  await page.getByRole('button', { name: 'Take a quick tour first' }).click();
  const tour = page.getByRole('dialog', { name: 'Quick tour' });
  await expect(tour.getByRole('heading')).toHaveText('What it trades at');
  // It made the account too.
  await expect(page.getByText('swift-otter-4821')).toBeVisible();
  await tour.getByRole('button', { name: 'Next' }).click();
  await expect(tour.getByRole('heading')).toHaveText('Who wants what');
  // A phone turns to the part it speaks of; and the card does not stand on it.
  const book = page.getByRole('region', { name: 'Order book' });
  await expect(book).toBeVisible();
  if (desk(info.project.name)) {
    // Beside it, once the screen that was only just gone to has its shape.
    await expect(async () => {
      const [about, card] = [await book.boundingBox(), await tour.boundingBox()];
      const gap = (about?.x ?? 0) - (card?.x ?? 0) - (card?.width ?? 0);
      expect(gap).toBeGreaterThan(0);
      expect(gap).toBeLessThan(24);
    }).toPass({ timeout: 2_000 });
  }
  await expect(page).toHaveScreenshot('tour.png');
  await tour.getByRole('button', { name: 'Back' }).click();
  await expect(tour.getByRole('heading')).toHaveText('What it trades at');
  for (const title of [
    'Who wants what',
    'Your move',
    'What you have going',
    'Behind the page',
    'The game',
  ]) {
    await tour.getByRole('button', { name: 'Next' }).click();
    await expect(tour.getByRole('heading')).toHaveText(title);
  }
  await tour.getByRole('button', { name: 'Start trading' }).click();
  await expect(tour).toHaveCount(0);
  // Again from the account menu, wherever one is; Escape ends it.
  await page.goto('/markets');
  await page.getByRole('button', { name: /swift-otter-4821/ }).click();
  await page.getByRole('menuitem', { name: 'Take the tour' }).click();
  await expect(page).toHaveURL(/\/trade$/);
  await expect(tour).toBeVisible();
  await page.keyboard.press('Escape');
  await expect(tour).toHaveCount(0);
});

test.describe('the trade screen', () => {
  test('shows the symbol, its book, its tape and its chart', async ({ page, visit }, info) => {
    await visit('/s/QUILO');
    // A phone opens on the chart.
    await expect(page.getByRole('img', { name: 'Candles of QUILO' })).toBeVisible();
    await settled(page);
    await expect(page).toHaveTitle('DSE - QUILO');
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
    await settled(page, 'Chart');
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
    await expect(blotter.getByRole('row', { name: /QUILO Buy Limit 48\.56 500 0/ })).toBeVisible();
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
    await expect(ticket).toHaveScreenshot('ticket-refused.png');
    // Changed, it is a new order: what was said of the old one goes.
    await ticket.getByLabel('Shares', { exact: true }).fill('100');
    await expect(ticket.getByRole('status')).toHaveText('');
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
    await page.getByRole('button', { name: 'Symbol: QUILO. Change symbol' }).click();
    await page.getByRole('option', { name: /NIMBQ/ }).click();
    await expect(page).toHaveURL(/\/s\/NIMBQ$/);
    await expect(page.getByTestId('last')).toHaveText('24.02');
    await page.goto('/trade');
    await expect(page.getByTestId('last')).toHaveText('24.02');
    await page.goBack();
    await page.goBack();
    await expect(page.getByTestId('last')).toHaveText('48.62');
  });
});

test.describe('the header', () => {
  test('has the last close until the day has a trade, and so have the list and the markets', async ({
    page,
    visit,
    exchange,
  }) => {
    const figures = {
      type: 'stats',
      v: 1,
      symbol: 'QUILO',
      previous_close: '49.10',
      lower_band: '44.19',
      upper_band: '54.01',
    };
    await visit('/s/QUILO');
    await settled(page);
    const last = page.getByTestId('last');
    await expect(last).toHaveText('48.62');
    // The day is over: its last price is the new day's previous close, and there is none yet.
    await exchange.say({ ...figures, volume: 0 });
    await expect(last).toHaveText('49.10');
    await expect(last.getByTitle('Last close')).toBeVisible();
    await expect(page.getByText('last close', { exact: true })).toBeVisible();
    await page.getByRole('button', { name: 'Symbol: QUILO. Change symbol' }).click();
    const listed = page.getByRole('option', { name: /^QUILO/ });
    await expect(listed.getByTitle('Last close')).toHaveText('49.10');
    await expect(listed).not.toContainText('%');
    await page.getByRole('combobox', { name: 'Search symbols' }).press('Escape');
    // The first trade of the day is a price like any other.
    await exchange.say({
      ...figures,
      open: '49.59',
      high: '49.59',
      low: '49.59',
      last: '49.59',
      volume: 100,
    });
    await expect(last).toHaveText('49.59');
    await expect(page.getByTitle('Last close')).toHaveCount(0);
    await expect(page.getByText('+1.00%')).toBeVisible();

    await visit('/markets');
    const row = page.getByRole('row', { name: /QUILO/ });
    // (Its volume is there once the page follows the symbol; the price is from the list before that.)
    await expect(row).toContainText('%');
    await expect(row).not.toContainText('–');
    await exchange.say({ ...figures, volume: 0 });
    await expect(row.getByTitle('Last close')).toHaveText('49.10');
    await expect(row).not.toContainText('%');
  });

  test('finds a symbol by its ticker or its company, with the keyboard alone', async ({
    page,
    visit,
  }, info) => {
    await visit('/s/QUILO');
    await settled(page);
    if (desk(info.project.name)) {
      await page.keyboard.press('/');
    } else {
      await page.getByRole('button', { name: 'Symbol: QUILO. Change symbol' }).click();
    }
    const search = page.getByRole('combobox', { name: 'Search symbols' });
    const found = page.getByRole('listbox', { name: 'Symbols' });
    await expect(search).toBeFocused();
    await expect(found.getByRole('option')).toHaveCount(8);
    await search.fill('cloud');
    await expect(found.getByRole('option')).toHaveCount(1);
    await expect(found.getByRole('option', { name: /NIMBQ Nimbiq Cloud 24\.02/ })).toHaveAttribute(
      'aria-selected',
      'true',
    );
    await search.fill('zz');
    await expect(page.getByText('No symbol or company matches “zz”.')).toBeVisible();
    await search.fill('w');
    // Four have a w in ticker or company; the second of them.
    await expect(found.getByRole('option')).toHaveCount(4);
    await search.press('ArrowDown');
    await expect(found.getByRole('option', { name: /WYNDL/ })).toHaveAttribute(
      'aria-selected',
      'true',
    );
    await search.press('Enter');
    await expect(page).toHaveURL(/\/s\/WYNDL$/);
    await expect(page.getByTestId('last')).toHaveText('9.31');
    await expect(search).toHaveCount(0);
    // Escape closes it and changes nothing.
    await page.getByRole('button', { name: 'Symbol: WYNDL. Change symbol' }).click();
    await page.getByRole('combobox', { name: 'Search symbols' }).press('Escape');
    await expect(page.getByRole('combobox', { name: 'Search symbols' })).toHaveCount(0);
    await expect(page).toHaveURL(/\/s\/WYNDL$/);
  });

  test('the list of symbols says where each trades now, also when the page came before their prices', async ({
    page,
    visit,
    exchange,
  }) => {
    // Between two trading days the list of instruments has no prices.
    await page.route('**/api/v1/instruments', async (route) => {
      const answer = await route.fetch();
      const body = (await answer.json()) as { instruments: Record<string, unknown>[] };
      body.instruments.forEach((one) => delete one.last);
      await route.fulfill({ response: answer, json: body });
    });
    await visit('/s/QUILO');
    await settled(page);
    await page.getByRole('button', { name: 'Symbol: QUILO. Change symbol' }).click();
    const found = page.getByRole('listbox', { name: 'Symbols' });
    await expect(
      found.getByRole('option', { name: /MIRRW Mirrowfield Bank 111\.85/ }),
    ).toContainText('0.49%');
    await expect(found.getByRole('option', { name: /–/ })).toHaveCount(0);
    await exchange.say({
      type: 'stats',
      v: 1,
      symbol: 'MIRRW',
      open: '112.40',
      high: '114.70',
      low: '111.20',
      last: '114.65',
      previous_close: '112.40',
      lower_band: '101.16',
      upper_band: '123.64',
      volume: 151000,
    });
    await expect(
      found.getByRole('option', { name: /MIRRW Mirrowfield Bank 114\.65/ }),
    ).toContainText('2.00%');
    // Nobody looks at the others any more: only the symbol on the screen is followed.
    await page.getByRole('combobox', { name: 'Search symbols' }).press('Escape');
    await expect
      .poll(async () =>
        (await exchange.heard())
          .filter((message) => message.type === 'unsubscribe')
          .flatMap((message) => message.channels as string[]),
      )
      .toContain('stats:MIRRW');
  });

  test('says what phase the market is in and when the next begins', async ({
    page,
    visit,
  }, info) => {
    test.skip(!desk(info.project.name), 'reason: a phone shows the phase and not the clock');
    await visit('/s/QUILO');
    await settled(page);
    // The fake market stands at 14:30 and closes at 21:00.
    await expect(page.getByText('Closing auction at 21:00, in 6 h 30 min')).toBeVisible();
  });

  test('says that a symbol is paused and for how long, and that it is halted', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    await exchange.say({
      type: 'phase',
      v: 1,
      market: 'main',
      symbol: 'QUILO',
      phase: 'paused',
      until: '2026-12-02T14:34:12.000000Z',
    });
    await expect(page.getByRole('status').filter({ hasText: 'paused' })).toHaveText(
      'Trading in QUILO is paused after its price reached a band. It reopens with an auction in 4 min 12 s.',
    );
    await expect(page.getByText('Paused', { exact: true })).toBeVisible();
    await expect(page).toHaveScreenshot('trade-paused.png');
    // Another symbol of the market trades on.
    await exchange.say({ type: 'phase', v: 1, market: 'main', symbol: 'QUILO', phase: 'halted' });
    await expect(page.getByRole('status').filter({ hasText: 'halted' })).toContainText(
      'Trading in QUILO is halted.',
    );
    await expect(page).toHaveScreenshot('trade-halted.png');
    // It trades with the rest again, and from then on what is told of the market holds for it.
    await exchange.say({
      type: 'phase',
      v: 1,
      market: 'main',
      symbol: 'QUILO',
      phase: 'continuous',
      until: '2026-12-02T21:00:00.000000Z',
    });
    await expect(page.getByRole('status').filter({ hasText: 'halted' })).toHaveCount(0);
    await exchange.say({
      type: 'phase',
      v: 1,
      market: 'main',
      phase: 'closing_call',
      until: '2026-12-02T14:35:00.000000Z',
    });
    await expect(page.getByRole('status').filter({ hasText: 'Closing auction.' })).toBeVisible();
    await page.goto('/s/MIRRW');
    await settled(page);
    await expect(page.getByRole('status').filter({ hasText: 'halted' })).toHaveCount(0);
  });

  test('counts down to when a closed market takes orders again', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/s/TALLO');
    await settled(page);
    await exchange.say({
      type: 'phase',
      v: 1,
      market: 'micro',
      phase: 'closed',
      until: '2026-12-02T14:42:05.000000Z',
    });
    const closed = page.getByRole('timer');
    await expect(closed).toContainText('The market is closed.');
    await expect(closed).toContainText('12:05');
    await expect(page).toHaveScreenshot('trade-closed.png');
    await page.clock.setFixedTime(new Date('2026-12-02T14:42:04Z'));
    await expect(closed).toContainText('0:01');
  });

  test('says during an auction what it would do now', async ({ page, visit, exchange }) => {
    await visit('/s/QUILO');
    await settled(page);
    await exchange.say({
      type: 'phase',
      v: 1,
      market: 'main',
      phase: 'closing_call',
      until: '2026-12-02T14:35:00.000000Z',
    });
    const auction = page.getByRole('status').filter({ hasText: 'Closing auction.' });
    await expect(auction).toHaveText('Closing auction. No price would match orders yet.');
    await exchange.say({
      type: 'imbalance',
      v: 1,
      symbol: 'QUILO',
      price: '48.60',
      matched: 12300,
      imbalance: 2100,
      side: 'buy',
    });
    await expect(auction).toHaveText(
      'Closing auction. It would cross at 48.60 for 12,300 shares, with 2,100 more to buy than there is to meet them.',
    );
    await exchange.say({
      type: 'imbalance',
      v: 1,
      symbol: 'QUILO',
      price: '48.61',
      matched: 14400,
      imbalance: 0,
    });
    await expect(auction).toHaveText(
      'Closing auction. It would cross at 48.61 for 14,400 shares, with nothing left over.',
    );
    await expect(page.getByText('Closing auction', { exact: true })).toBeVisible();
  });
});

test.describe('the chart', () => {
  test("is drawn in the length of candle that is chosen, a day's from the day's figures", async ({
    page,
    visit,
    exchange,
  }, info) => {
    await visit('/s/QUILO');
    await settled(page);
    if (!desk(info.project.name)) {
      await page
        .getByRole('navigation', { name: 'Parts of the trade screen' })
        .getByRole('button', { name: 'Chart' })
        .click();
    }
    const lengths = page.getByRole('radiogroup', { name: 'Candle length' });
    await expect(lengths.getByRole('radio')).toHaveText(['1s', '1m', '5m', '1h', '1D']);
    for (const [name, interval] of [
      ['1h', '3600'],
      ['1s', '1'],
      ['1D', '86400'],
    ] as const) {
      const asked = page.waitForRequest((request) =>
        request.url().includes(`/api/v1/candles?symbol=QUILO&interval=${interval}`),
      );
      await lengths.getByRole('radio', { name }).click();
      await asked;
      await expect(page.getByText('Loading the chart…')).toHaveCount(0);
    }
    // A day's candle is not a channel: the page follows the day's figures for it.
    const wanted = (await exchange.heard())
      .filter((message) => message.type === 'subscribe')
      .flatMap((message) => message.channels as string[]);
    expect(wanted).toContain('candles:QUILO:1');
    expect(wanted).not.toContain('candles:QUILO:86400');
  });

  test('has the candles that fill it, and those before them when somebody looks further back', async ({
    page,
    visit,
  }, info) => {
    const asked: string[] = [];
    page.on('request', (request) => {
      const url = new URL(request.url());
      if (url.pathname === '/api/v1/candles' && url.searchParams.get('interval') === '60') {
        asked.push(url.searchParams.get('before') ?? 'newest');
      }
    });
    await visit('/s/QUILO');
    await settled(page);
    if (!desk(info.project.name)) {
      await page
        .getByRole('navigation', { name: 'Parts of the trade screen' })
        .getByRole('button', { name: 'Chart' })
        .click();
    }
    await expect(page.getByText('Loading the chart…')).toHaveCount(0);
    const canvas = page.getByRole('img', { name: 'Candles of QUILO' });
    const box = await canvas.boundingBox();
    expect(box).not.toBeNull();
    const { x, y, width, height } = box ?? { x: 0, y: 0, width: 0, height: 0 };
    // Eight pixels a candle, 64 candles a page.
    expect(asked.length).toBeGreaterThanOrEqual(Math.ceil(width / 8 / 64));
    expect(asked[0]).toBe('newest');

    const before = asked.length;
    await expect(async () => {
      await page.mouse.move(x + 20, y + height / 3);
      await page.mouse.down();
      await page.mouse.move(x + width * 0.7, y + height / 3, { steps: 8 });
      await page.mouse.up();
      expect(asked.length).toBeGreaterThan(before);
    }).toPass();
    expect(new Set(asked).size).toBe(asked.length);
  });

  for (const timezoneId of ['America/New_York', 'Asia/Kolkata', 'Pacific/Auckland', 'UTC']) {
    test.describe(`to a reader in ${timezoneId}`, () => {
      test.use({ timezoneId });
      test('is drawn in every length of candle', async ({ page, visit }, info) => {
        await visit('/s/QUILO');
        await settled(page);
        if (!desk(info.project.name)) {
          await page
            .getByRole('navigation', { name: 'Parts of the trade screen' })
            .getByRole('button', { name: 'Chart' })
            .click();
        }
        const chart = page.getByRole('img', { name: 'Candles of QUILO' });
        // How much of the chart's width has something of a candle's or a volume's colour in it: the
        // library draws nothing at all, and says nothing, when the candles are not in order.
        const filled = () =>
          chart.locator('canvas').evaluateAll((all) => {
            const [widest] = [...(all as HTMLCanvasElement[])].sort(
              (a, b) => b.width * b.height - a.width * a.height,
            );
            const { width, height } = widest ?? { width: 0, height: 0 };
            const dots = widest?.getContext('2d')?.getImageData(0, 0, width, height).data;
            let columns = 0;
            for (let x = 0; dots !== undefined && x < width; x += 1) {
              for (let y = 0; y < height; y += 1) {
                const at = (y * width + x) * 4;
                if (Math.abs((dots[at] ?? 0) - (dots[at + 1] ?? 0)) > 40) {
                  columns += 1;
                  break;
                }
              }
            }
            return columns / width;
          });
        for (const name of ['1s', '1m', '5m', '1h', '1D']) {
          await page.getByRole('radio', { name }).click();
          await expect(page.getByText('Loading the chart…')).toHaveCount(0);
          await expect.poll(filled, { message: name }).toBeGreaterThan(0.6);
        }
      });
    });
  }

  test('shows the book over time instead, from the moment the page is there', async ({
    page,
    visit,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    const parts = page.getByRole('navigation', { name: 'Parts of the trade screen' });
    if (await parts.isVisible()) {
      await parts.getByRole('button', { name: 'Chart' }).click();
    }
    await page.getByRole('radio', { name: 'Book over time' }).click();
    const picture = page.getByRole('img', { name: /^The book of QUILO over the last two minutes/ });
    await expect(picture).toBeVisible();
    // Something of it is drawn, in more than one colour.
    await expect
      .poll(() =>
        picture.evaluate((canvas: HTMLCanvasElement) => {
          const { data } = canvas
            .getContext('2d')
            ?.getImageData(0, 0, canvas.width, canvas.height) ?? { data: [] };
          const seen = new Set<string>();
          for (let i = 0; i < data.length; i += 4) {
            if ((data[i + 3] ?? 0) > 60) {
              seen.add((data[i] ?? 0) > (data[i + 1] ?? 0) ? 'ask' : 'bid');
            }
          }
          return [...seen].sort().join(' ');
        }),
      )
      .toBe('ask bid');
    await page.getByRole('radio', { name: 'Price', exact: true }).click();
    await expect(page.getByRole('img', { name: 'Candles of QUILO' })).toBeVisible();
  });

  test('asks for the days again when one begins', async ({ page, visit, exchange }, info) => {
    test.skip(!desk(info.project.name), 'the same code');
    let asked = 0;
    page.on('request', (request) => {
      asked += request.url().includes('interval=86400') ? 1 : 0;
    });
    await visit('/s/QUILO');
    await settled(page);
    await page.getByRole('radio', { name: '1D' }).click();
    await expect.poll(() => asked).toBe(1);
    const day = {
      type: 'stats',
      v: 1,
      symbol: 'QUILO',
      last: '48.70',
      previous_close: '48.20',
      lower_band: '43.38',
      upper_band: '53.02',
    };
    // More of the day that is there is drawn, and not asked for.
    await exchange.say({ ...day, open: '48.20', high: '48.90', low: '47.90', volume: 200000 });
    await page.waitForTimeout(3000);
    expect(asked).toBe(1);
    await exchange.say({ ...day, open: '48.71', high: '48.71', low: '48.70', volume: 300 });
    await expect.poll(() => asked).toBe(2);
  });

  test('moves with the candle that is being made, also on a page that opens before its symbols are there', async ({
    page,
    visit,
    exchange,
  }, info) => {
    // The page is drawn first, and the list of instruments comes after it: a first visit.
    await page.route('**/api/v1/instruments', async (route) => {
      await new Promise((resolve) => setTimeout(resolve, 700));
      await route.continue();
    });
    await visit('/s/QUILO');
    await settled(page);
    if (!desk(info.project.name)) {
      await page
        .getByRole('navigation', { name: 'Parts of the trade screen' })
        .getByRole('button', { name: 'Chart' })
        .click();
    }
    await expect(page.getByText('Loading the chart…')).toHaveCount(0);
    const chart = page.getByRole('img', { name: 'Candles of QUILO' });
    const drawn = () =>
      chart
        .locator('canvas')
        .evaluateAll((all) => all.map((one) => (one as HTMLCanvasElement).toDataURL()).join());
    // The clock of the tests stands still, and so does the chart until something is said.
    await expect.poll(async () => (await drawn()) === (await drawn())).toBe(true);
    let before = await drawn();
    for (const close of ['48.90', '47.10']) {
      await exchange.say({
        type: 'candle',
        v: 1,
        symbol: 'QUILO',
        interval: 60,
        time: '2036-01-01T15:00:00.000000Z',
        open: '48.00',
        high: '49.00',
        low: '47.00',
        close,
        volume: 1200,
      });
      await expect.poll(async () => (await drawn()) === before).toBe(false);
      before = await drawn();
    }
  });
});

test.describe('the ticket', () => {
  test.beforeEach(async ({ page, visit }, info) => {
    await visit('/s/QUILO');
    await settled(page);
    if (!desk(info.project.name)) {
      await page
        .getByRole('navigation', { name: 'Parts of the trade screen' })
        .getByRole('button', { name: 'Trade' })
        .click();
    }
  });

  test("sends a stop limit order with how long it stands and what it does about the account's own", async ({
    page,
    exchange,
  }) => {
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await ticket.getByRole('radio', { name: 'Stop limit' }).click();
    // A buy stop waits above the last price.
    await ticket.getByLabel('Stop price', { exact: true }).fill('48.00');
    await expect(ticket.getByRole('status')).toHaveText(
      'A buy stop waits above the last price. Below it, use a limit order.',
    );
    await ticket.getByLabel('Stop price', { exact: true }).fill('49.00');
    await ticket.getByLabel('Limit price', { exact: true }).fill('49.10');
    await ticket.getByLabel('Stands').selectOption('gtc');
    await ticket.getByText('More').click();
    await ticket.getByLabel('All or none: never filled in part').check();
    await ticket.getByLabel('If it meets your own order').selectOption('cancel_both');
    await ticket.getByRole('button', { name: 'Buy 100 QUILO' }).click();
    await expect
      .poll(async () => (await exchange.heard()).find((message) => message.type === 'order.new'))
      .toMatchObject({
        symbol: 'QUILO',
        side: 'buy',
        order_type: 'stop_limit',
        time_in_force: 'gtc',
        quantity: 100,
        price: '49.10',
        stop_price: '49.00',
        self_trade: 'cancel_both',
        all_or_none: true,
      });
  });

  test('sends an order that is seen a piece at a time, or in the middle, and says what that means', async ({
    page,
    exchange,
  }) => {
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await ticket.getByText('More').click();
    await ticket.getByLabel('Others see').selectOption('iceberg');
    await expect(ticket.getByRole('status')).toHaveText(
      'The piece that is seen has to be smaller than the order.',
    );
    await ticket.getByLabel('Shares', { exact: true }).fill('1000');
    await ticket.getByLabel('Limit price', { exact: true }).fill('48.50');
    await expect(ticket.getByText('the next one goes to the back of the queue')).toBeVisible();
    await ticket.getByRole('button', { name: 'Buy 1,000 QUILO' }).click();
    await expect
      .poll(async () => (await exchange.heard()).find((message) => message.type === 'order.new'))
      .toMatchObject({ quantity: 1000, display: 'iceberg', display_quantity: 100 });
    // An order without a limit cannot be hidden: it does not wait.
    await ticket.getByRole('radio', { name: 'Market' }).click();
    await expect(ticket.getByLabel('Others see')).toHaveValue('all');
  });

  test('says which ways of standing are not to be had now, and why', async ({ page, exchange }) => {
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    const stands = ticket.getByLabel('Stands');
    // The market is open: an order for the opening auction has nothing to join.
    await expect(
      stands.getByRole('option', { name: 'At the open (only before an auction opens trading)' }),
    ).toBeDisabled();
    await expect(stands.getByRole('option', { name: 'Immediate or cancel' })).toBeEnabled();
    // A stop waits; it cannot also be immediate.
    await ticket.getByRole('radio', { name: 'Stop', exact: true }).click();
    await expect(
      stands.getByRole('option', { name: 'Fill or kill (not for a stop order)' }),
    ).toBeDisabled();
    await ticket.getByRole('radio', { name: 'Limit', exact: true }).click();

    // The market goes into its pre-open: now the opening auction can be joined, and an
    // immediate order cannot be.
    await exchange.say({ type: 'phase', v: 1, market: 'main', phase: 'pre_open' });
    await expect(stands.getByRole('option', { name: 'At the open', exact: true })).toBeEnabled();
    await expect(
      stands.getByRole('option', { name: 'Immediate or cancel (only while the market is open)' }),
    ).toBeDisabled();
    // And a symbol that is halted takes no market order.
    await exchange.say({ type: 'phase', v: 1, market: 'main', symbol: 'QUILO', phase: 'halted' });
    await ticket.getByRole('radio', { name: 'Market' }).click();
    await expect(ticket.getByRole('status')).toHaveText(
      'Trading in this symbol is halted. A market order is refused until it resumes.',
    );
    await expect(ticket.getByRole('button', { name: 'Buy 100 QUILO' })).toBeDisabled();
  });

  test('is worked from the keyboard: B and S for the side, Enter to send, Escape to clear', async ({
    page,
    exchange,
  }, info) => {
    test.skip(!desk(info.project.name), 'reason: a phone has no keyboard');
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await page.keyboard.press('s');
    await expect(ticket.getByRole('radio', { name: 'Sell' })).toBeChecked();
    await expect(ticket.getByLabel('Limit price', { exact: true })).toBeFocused();
    await page.keyboard.press('ArrowUp');
    await expect(ticket.getByLabel('Limit price', { exact: true })).toHaveValue('48.62');
    // A letter typed into a field is a letter, not a shortcut.
    await page.keyboard.type('b');
    await expect(ticket.getByRole('radio', { name: 'Sell' })).toBeChecked();
    await page.keyboard.press('Escape');
    await expect(ticket.getByLabel('Limit price', { exact: true })).toHaveValue('48.61');
    await page.keyboard.press('Enter');
    await expect
      .poll(async () => (await exchange.heard()).find((message) => message.type === 'order.new'))
      .toMatchObject({ side: 'sell', price: '48.61', quantity: 100 });
  });
});

test.describe('the blotter', () => {
  // On a phone the blotter is one of the panes, which the phone's own test goes through.
  test.skip(({ viewport }) => (viewport?.width ?? 0) < 900, 'reason: the desk layout');

  const place = async (
    page: import('@playwright/test').Page,
    side: 'Buy' | 'Sell',
    price: string,
  ) => {
    const ticket = page.getByRole('region', { name: 'Order ticket' });
    await ticket.getByRole('radio', { name: side }).click();
    await ticket.getByLabel('Limit price', { exact: true }).fill(price);
    await ticket.getByRole('button', { name: `${side} 100 QUILO` }).click();
  };

  test('changes an order in place and says what the change does to its place in the queue', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    await place(page, 'Buy', '48.50');
    const blotter = page.getByRole('region', { name: 'Your orders and positions' });
    await blotter.getByRole('button', { name: 'Change buy 100 QUILO at 48.50' }).click();
    const change = blotter.getByRole('form', { name: 'Change buy QUILO' });
    await expect(change.getByRole('status')).toHaveText(
      'A lower size at the same price keeps its place in the queue.',
    );
    await expect(change.getByRole('button', { name: 'Change order' })).toBeDisabled();
    await change.getByLabel('Shares', { exact: true }).fill('300');
    await expect(change.getByRole('status')).toHaveText(
      'Goes to the back of the queue at its price.',
    );
    await change.getByLabel('Shares', { exact: true }).fill('100');
    await change.getByLabel('Price', { exact: true }).fill('48.52');
    await expect(change.getByRole('status')).toHaveText(
      'Goes to the back of the queue at its price.',
    );
    await change.getByRole('button', { name: 'Change order' }).click();
    await expect(blotter.getByRole('row', { name: /QUILO Buy Limit 48\.52 100 0/ })).toBeVisible();
    const sent = (await exchange.heard()).find((message) => message.type === 'order.replace');
    expect(sent).toMatchObject({ quantity: 100, price: '48.52' });
    expect(typeof sent?.order_id).toBe('string');

    // A smaller size at the same price keeps its place; and a change can be let be.
    await blotter.getByRole('button', { name: 'Change buy 100 QUILO at 48.52' }).click();
    await blotter.getByLabel('Shares', { exact: true }).fill('50');
    await expect(blotter.getByRole('status')).toHaveText('Keeps its place in the queue.');
    await blotter.getByRole('button', { name: 'Keep as it is' }).click();
    await expect(blotter.getByRole('row', { name: /QUILO Buy Limit 48\.52 100 0/ })).toBeVisible();
  });

  test('says how many shares are in front of an order, what the company does, and who ran for it', async ({
    page,
    visit,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    await place(page, 'Buy', '48.60');
    const blotter = page.getByRole('region', { name: 'Your orders and positions' });
    const row = blotter.getByRole('row', { name: /QUILO Buy Limit 48\.60 100 0/ });
    await expect(row.getByRole('cell').nth(7)).toHaveText(/^(First|[\d,]+)$/);
    await blotter.getByRole('tab', { name: 'About QUILO' }).click();
    await expect(blotter.getByText('Expected next')).toBeVisible();
    await expect(blotter.getByText('$0.25 to who has it before')).toBeVisible();
    await expect(blotter.getByText('is its lead market maker')).toBeVisible();
    await blotter.getByRole('tab', { name: 'Races' }).click();
    await expect(blotter.getByText('took its order away in time').first()).toBeVisible();
  });

  test('cancels a side, a symbol or everything, and keeps the history of all of it', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/s/QUILO');
    await settled(page);
    await place(page, 'Buy', '48.40');
    await place(page, 'Buy', '48.41');
    await place(page, 'Sell', '48.90');
    const blotter = page.getByRole('region', { name: 'Your orders and positions' });
    await expect(blotter.getByRole('tab', { name: /^Open orders\s*3$/ })).toBeVisible();
    await expect(page).toHaveScreenshot('trade-with-three-orders.png');

    await blotter.getByRole('button', { name: 'Cancel QUILO buys' }).click();
    await expect(blotter.getByRole('tab', { name: /^Open orders\s*1$/ })).toBeVisible();
    await expect(blotter.getByRole('row', { name: /QUILO Sell Limit 48\.90/ })).toBeVisible();
    // A side is cancelled order by order; a symbol and everything are one request each.
    const cancels = (await exchange.heard()).filter((message) => message.type === 'order.cancel');
    expect(cancels).toHaveLength(2);

    await place(page, 'Buy', '48.42');
    await expect(blotter.getByRole('row', { name: /QUILO Buy Limit 48\.42/ })).toBeVisible();
    await blotter.getByRole('button', { name: 'Cancel all QUILO' }).click();
    await expect(blotter).toContainText('No open orders.');
    expect(
      (await exchange.heard()).find((message) => message.type === 'order.mass_cancel'),
    ).toMatchObject({
      symbol: 'QUILO',
    });

    await blotter.getByRole('tab', { name: 'History' }).click();
    await expect(blotter.getByRole('row', { name: /Cancelled/ })).toHaveCount(4);
    await expect(blotter.getByRole('row').nth(1)).toContainText('48.42');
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
  test('shows a market in its next phase when it is told of it, and a symbol that is held back', async ({
    page,
    visit,
    exchange,
  }) => {
    await visit('/markets');
    const main = page.getByRole('region', { name: 'main' });
    await expect(main.getByRole('row')).toHaveCount(5);
    await expect(main).toContainText('Open');
    await exchange.say({ type: 'phase', v: 1, market: 'main', symbol: 'QUILO', phase: 'paused' });
    await expect(main.getByRole('row', { name: /QUILO/ })).toContainText('Paused');
    await expect(main).toContainText('Open');
    await exchange.say({
      type: 'phase',
      v: 1,
      market: 'main',
      phase: 'closing_call',
      until: '2026-12-02T14:35:00.000000Z',
    });
    await expect(main).toContainText('Closing auction');
    await expect(main.getByRole('row', { name: /QUILO/ })).toContainText('Paused');
  });

  test('lists every market with its phase and its symbols with where they trade', async ({
    page,
    visit,
  }, info) => {
    await visit('/markets');
    await expect(page).toHaveTitle('DSE - Markets');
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
    // What moved most, over every market; and a line of the last hours beside each symbol.
    const moved = page.getByRole('region', { name: 'Biggest movers' });
    await expect(moved.getByRole('listitem').first()).toContainText('NIMBQ');
    await expect(moved.getByRole('listitem').first()).toContainText('▲ +3.62%');
    await expect(moved.getByRole('listitem').filter({ hasText: 'WYNDL' })).toContainText(
      '▼ −1.38%',
    );
    await expect(page.locator('[data-testid^="line-"] polyline')).toHaveCount(8);
    if (desk(info.project.name)) {
      await expect(main).toContainText('Closing auction at 21:00, in 6 h 30 min');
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
  await page.getByRole('link', { name: 'Go to the big board' }).click();
  await expect(page.locator('[data-symbol="QUILO"]')).toBeVisible();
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
