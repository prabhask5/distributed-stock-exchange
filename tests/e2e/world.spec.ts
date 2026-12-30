// § Website: the pages that show the exchange as it lives, against the fake exchange: the big board,
// the floor, the wire, the control room, the bells, and the owner's own headlines.

import { expect, settled, test } from './exchange';

const looked = (name: string) => name === 'desk' || name === 'phone';
const phone = (name: string) => name.startsWith('phone');

const kHeadline = {
  id: '42',
  time: '2026-12-02T14:29:59.000000Z',
  kind: 'company',
  title: 'Korvina Pharma cures the common cold',
  detail: 'It works on nine people in ten.',
  about: [{ symbol: 'KORVI', good: true }],
};

test('the site opens on the big board: every company, as large as it is worth', async ({
  page,
  visit,
  exchange,
}, info) => {
  await visit('/');
  await expect(page).toHaveTitle('DSE - Big board');
  const tiles = page.getByRole('main').locator('[data-symbol]');
  await expect(tiles).toHaveCount(8);
  await expect(page.locator('[data-symbol="NIMBQ"]')).toContainText('+3.62%');
  await expect(page.getByText('1,012.50')).toBeVisible();
  const zepha = await page.locator('[data-symbol="ZEPHA"]').boundingBox();
  const tallo = await page.locator('[data-symbol="TALLO"]').boundingBox();
  expect((zepha?.width ?? 0) * (zepha?.height ?? 0)).toBeGreaterThan(
    (tallo?.width ?? 0) * (tallo?.height ?? 0),
  );
  await expect(page.getByText('Mirrowfield Bank finds a hole in its books')).toBeVisible();
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('board.png');
  }
  // What happens is there at once, and seen on every page.
  await exchange.say({ type: 'world.headline', v: 1, headline: kHeadline });
  await expect(page.getByRole('status').getByText(kHeadline.title)).toBeVisible();
  await page.locator('[data-symbol="QUILO"]').click();
  await expect(page).toHaveURL(/\/s\/QUILO$/);
  await settled(page, 'Chart');
});

test('the floor is drawn, and says who was pressed', async ({ page, visit }) => {
  await page.emulateMedia({ reducedMotion: 'reduce' });
  await visit('/floor');
  await expect(page).toHaveTitle('DSE - Floor');
  const hall = page.getByRole('img', { name: /The trading hall/ });
  await expect(hall).toBeVisible();
  const colours = () =>
    hall.evaluate((it) => {
      const canvas = it as HTMLCanvasElement;
      const pixels = canvas.getContext('2d')?.getImageData(0, 0, canvas.width, canvas.height).data;
      const seen = new Set<number>();
      for (let i = 0; i < (pixels?.length ?? 0); i += 4 * 97) {
        seen.add(
          ((pixels?.[i] ?? 0) << 16) | ((pixels?.[i + 1] ?? 0) << 8) | (pixels?.[i + 2] ?? 0),
        );
      }
      return seen.size;
    });
  await expect.poll(colours).toBeGreaterThan(40);
  // Somebody is within a few presses along the desks.
  const box = await hall.boundingBox();
  const close = page.getByRole('button', { name: 'Close', exact: true });
  for (let y = 0.25; y < 0.6 && !(await close.isVisible()); y += 0.02) {
    await hall.click({ position: { x: (box?.width ?? 0) * 0.5, y: (box?.height ?? 0) * y } });
  }
  await expect(close).toBeVisible();
  await close.click();
  await page.getByRole('link', { name: 'all of them' }).click();
  await expect(page).toHaveURL(/\/traders$/);
});

test('the wire has what happened, who moved the price, and how the days went', async ({
  page,
  visit,
}, info) => {
  await visit('/wire');
  await expect(page).toHaveTitle('DSE - Wire');
  const story = page.getByRole('article');
  await expect(story.getByRole('heading', { level: 2 })).toHaveText(
    'Mirrowfield Bank finds a hole in its books',
  );
  const movers = page.getByRole('region', { name: 'Who moved MIRRW' });
  await expect(movers.getByRole('listitem')).toHaveCount(10);
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('wire.png');
  }
  await page.getByRole('radio', { name: 'News' }).click();
  await page.getByRole('button', { name: 'Cloud prices fall again' }).click();
  await expect(story.getByRole('heading', { level: 2 })).toHaveText('Cloud prices fall again');
  await page.getByRole('radio', { name: 'Small traders' }).click();
  await expect(page.getByText('dipqueen_dot').first()).toBeVisible();
  await expect(page.getByText('Farrow Gale sells')).toHaveCount(0);

  await page.getByText('What is to come', { exact: true }).click();
  await expect(page.getByRole('row', { name: /QUILO/ }).first()).toContainText('▲ $0.56');
  await expect(page.getByText('The Reserve’s rate is 3.25%, up from 3.00%')).toBeVisible();
  await expect(page.getByRole('row', { name: /4 shares for every 1/ })).toBeVisible();
  await page.getByText('Last day', { exact: true }).click();
  await expect(page.getByText('13,204,410')).toBeVisible();
  await expect(page.getByText('Worst small traders')).toBeVisible();
  await expect(page.getByText('6 of 7 things that are always so')).toBeVisible();
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('last-day.png');
  }
  await page.getByText('Records', { exact: true }).click();
  await expect(page.getByRole('row', { name: /Busiest second/ })).toContainText('1,204 trades');
});

test('the speed page has the last hour, how far away everybody is, and a race in slow motion', async ({
  page,
  visit,
}, info) => {
  await visit('/speed');
  await expect(page).toHaveTitle('DSE - Speed');
  await expect(page.getByRole('img', { name: /Messages a second: .* now/ })).toBeVisible();
  await expect(page.getByRole('img', { name: /Time to answer an order: .* now/ })).toBeVisible();
  await expect(
    page.getByRole('listitem').filter({ hasText: 'Small traders, about' }),
  ).toContainText('ms');
  const race = page.getByRole('article', { name: 'A race for QUILO' });
  await expect(race.getByRole('listitem')).toHaveCount(5);
  await expect(race.getByRole('listitem').first()).toContainText('Nanowick');
  await expect(race.getByRole('listitem').first()).toContainText('bought 300');
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('speed.png');
  }
  await page.getByRole('button', { name: /ZEPHA 4 ran/ }).click();
  await expect(page.getByRole('article', { name: 'A race for ZEPHA' })).toBeVisible();
});

test('the control room shows how it runs now, and how it went for as long as days are kept', async ({
  page,
  visit,
}, info) => {
  await visit('/control');
  await expect(page).toHaveTitle('DSE - Control room');
  await expect(page.getByText('2,228')).toBeVisible();
  await expect(page.getByRole('table')).toContainText('Tech');
  await expect(page.getByText('120 small traders')).toBeVisible();
  const line = page.getByRole('img', { name: /Trades a day/ });
  await expect(line).toBeVisible();
  if (looked(info.project.name)) {
    await expect(page).toHaveScreenshot('control.png');
  }
  await page.getByRole('radio', { name: 'Index' }).click();
  await expect(page.getByRole('img', { name: /Index/ })).toBeVisible();
  await expect(page.getByText('Market maker')).toBeVisible();
});

test('the bells ring for everyone, and are heard by who asks', async ({
  page,
  visit,
  exchange,
}, info) => {
  await visit('/portfolio');
  await expect(page.getByText(/^Closing auction 6:30:00/)).toBeVisible();
  const phase = (name: string) => ({ type: 'phase', v: 1, market: 'main', phase: name });
  await exchange.say(phase('closing_call'));
  await exchange.say(phase('closed'));
  await expect(page.getByRole('status').getByText('The market is closed.')).toBeVisible();
  if (phone(info.project.name)) {
    await page.getByRole('button', { name: 'More', exact: true }).click();
    await page.getByRole('button', { name: 'Bells are silent' }).click();
    await expect(page.getByRole('button', { name: 'Bells can be heard' })).toBeVisible();
  } else {
    const bell = page.getByRole('button', { name: 'Ring the opening and closing bells' });
    await bell.click();
    await expect(bell).toHaveAttribute('aria-pressed', 'true');
  }
});

test('whoever’s exchange it is may let something happen, and nobody else is shown how', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/');
  await expect(page.getByRole('button', { name: /swift-otter/ })).toBeVisible();
  await expect(page.getByRole('button', { name: 'Drop news' })).toHaveCount(0);
  await exchange.set({ owner: true });
  await page.reload();
  await page.getByRole('button', { name: 'Drop news' }).click();
  const dialog = page.getByRole('dialog', { name: 'Let something happen' });
  await dialog.getByLabel('Company, for news about one').selectOption('KORVI');
  await dialog.getByRole('button', { name: 'KORVI wins its largest order ever' }).click();
  await expect(dialog).toHaveCount(0);
  expect((await exchange.heard()).find((one) => one.type === 'headline')).toMatchObject({
    story: 'big-order',
    symbol: 'KORVI',
  });
});

test('shares that are not there can be sold short, when it is said so', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/s/QUILO');
  await settled(page, 'Trade');
  const ticket = page.getByRole('region', { name: 'Order ticket' });
  await ticket.getByRole('radio', { name: 'Sell' }).click();
  await ticket.getByLabel('Shares', { exact: true }).fill('800');
  await ticket.getByRole('checkbox', { name: /Sell short/ }).check();
  await expect(ticket.getByText('there is no limit to it')).toBeVisible();
  await ticket.getByRole('button', { name: 'Sell short 800 QUILO' }).click();
  await expect
    .poll(async () => (await exchange.heard()).find((one) => one.type === 'order.new'))
    .toMatchObject({ side: 'sell', quantity: 800, borrow: true });
});
