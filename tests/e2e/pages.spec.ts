// § Website: How it works and the rules, against the fake exchange.

import { expect, test } from './exchange';

const desk = (name: string) => name.startsWith('desk');

test('how it works shows what is running and walks an order through it', async ({
  page,
  visit,
}, info) => {
  await visit('/how-it-works');
  await expect(page).toHaveTitle('DSE - How it works');
  const running = page.getByRole('region', { name: 'What is running' });
  await expect(running).toContainText('gateway-1');
  await expect(running).toContainText('3 FIX sessions, 41 web connections');
  await expect(running).toContainText('markets growth, main');
  await expect(running).toContainText('degraded');
  await expect(running).toContainText('2,210 messages a second');
  await expect(running).toContainText('answers in 74 µs, 99 in 100 in 2.2 ms');
  // Joined by the ways an order takes: this page to its gateway, two gateways to two engines,
  // both to the data service. The first step's is lit.
  await expect(running.locator('path')).toHaveCount(7);
  const lit = running.locator('path[data-lit]');
  await expect(lit).toHaveAttribute('data-way', 'page>gateway/gateway-1');
  if (desk(info.project.name)) {
    await expect(page).toHaveScreenshot('how-it-works.png');
  }
  const path = page.getByRole('region', { name: 'The path of an order' });
  await expect(path.locator('[aria-current="step"]')).toContainText('The ticket sends the order');
  await path.getByRole('button', { name: 'Next step' }).click();
  await path.getByRole('button', { name: 'Next step' }).click();
  await expect(path.locator('[aria-current="step"]')).toContainText(
    'Over DDS to the engine that owns the symbol',
  );
  await expect(lit).toHaveAttribute('data-way', 'gateway/gateway-1>engine/engine-a');
  await path.getByRole('button', { name: 'Previous step' }).click();
  await expect(path.locator('[aria-current="step"]')).toContainText('The gateway checks it');
  await expect(lit).toHaveCount(0);
  // By itself it goes on from there, step after step.
  await path.getByRole('button', { name: 'Follow an order' }).click();
  await expect(path.locator('[aria-current="step"]')).toContainText('sequences and journals it');
  await path.getByRole('button', { name: 'Stop' }).click();
  await page.getByRole('link', { name: "The market's rules" }).click();
  await expect(page).toHaveURL(/\/rules$/);
  await expect(page.getByRole('heading', { name: 'The rules', level: 1 })).toBeVisible();
  await expect(
    page.getByText('at the open and at the close say how long an order stands.'),
  ).toBeVisible();
});

test('of several data services it says which one leads and which are live copies', async ({
  page,
  visit,
}) => {
  await page.route('**/api/v1/topology', (route) =>
    route.fulfill({
      json: {
        v: 1,
        nodes: [
          {
            kind: 'engine',
            name: 'engine-1',
            health: 'ready',
            messages_per_second: 5,
          },
          {
            kind: 'gateway',
            name: 'gateway-1',
            health: 'ready',
            messages_per_second: 5,
            self: true,
          },
          {
            kind: 'data-service',
            name: 'data-1',
            health: 'ready',
            messages_per_second: 5,
            leads: false,
          },
          {
            kind: 'data-service',
            name: 'data-2',
            health: 'ready',
            messages_per_second: 5,
            leads: true,
          },
        ],
      },
    }),
  );
  await visit('/how-it-works');
  const running = page.getByRole('region', { name: 'What is running' });
  await expect(running.locator('[data-box="data-service/data-1"]')).toContainText(
    'ready, a live copy',
  );
  const leader = running.locator('[data-box="data-service/data-2"]');
  await expect(leader).toContainText('ready, leads');
  // An order's way ends at the one that records it.
  const path = page.getByRole('region', { name: 'The path of an order' });
  for (let step = 0; step < 6 && (await leader.getAttribute('data-lit')) !== 'true'; ++step) {
    await path.getByRole('button', { name: 'Next step' }).click();
  }
  await expect(leader).toHaveAttribute('data-lit', 'true');
});

test('the page has its icons: for a tab, for a phone, and what the manifest names', async ({
  page,
  visit,
  exchange,
}) => {
  await visit('/how-it-works');
  const links = await page
    .locator('link[rel="icon"], link[rel="apple-touch-icon"], link[rel="manifest"]')
    .evaluateAll((all) => all.map((one) => one.getAttribute('href') ?? ''));
  expect(links).toHaveLength(4);
  const manifest = (await (await fetch(`${exchange.url}/site.webmanifest`)).json()) as {
    icons: { src: string }[];
  };
  // A file that is not there would be answered with the page itself.
  for (const path of [...links, ...manifest.icons.map((icon) => icon.src)]) {
    const answer = await fetch(`${exchange.url}${path}`);
    expect(answer.headers.get('content-type'), path).toMatch(/^image\/|manifest/);
  }
});

test('behind a load balancer the page’s own gateway is the one its connection is to, whichever answers', async ({
  page,
  visit,
}) => {
  let asked = 0;
  await page.route('**/api/v1/topology', (route) => {
    asked += 1;
    const answers = `gateway-${(asked % 3) + 1}`;
    return route.fulfill({
      json: {
        v: 1,
        nodes: ['gateway-1', 'gateway-2', 'gateway-3'].map((name) => ({
          kind: 'gateway',
          name,
          health: 'ready',
          messages_per_second: asked,
          ...(name === answers ? { self: true } : {}),
        })),
      },
    });
  });
  await visit('/how-it-works');
  const running = page.getByRole('region', { name: 'What is running' });
  for (let round = 1; round <= 3; ++round) {
    await expect.poll(() => asked).toBeGreaterThanOrEqual(round);
    await expect(running).toContainText(`${round} messages a second`);
    await expect(running.locator('[data-self="true"]')).toHaveCount(1);
    await expect(running.locator('[data-self="true"]')).toContainText('gateway-1');
  }
});
