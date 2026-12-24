// Spec 09: How it works and the rules, against the fake exchange.

import { expect, test } from './exchange';

const desk = (name: string) => name.startsWith('desk');

test('how it works shows what is running and walks an order through it', async ({
  page,
  visit,
}, info) => {
  await visit('/how-it-works');
  await expect(page).toHaveTitle('How the Distributed Stock Exchange works');
  const running = page.getByRole('region', { name: 'What is running' });
  await expect(running).toContainText('gateway-1');
  await expect(running).toContainText('3 FIX sessions, 41 web connections');
  await expect(running).toContainText('markets growth, main');
  await expect(running).toContainText('degraded');
  await expect(running).toContainText('2,210 messages a second');
  await expect(running).toContainText('answers an order in 74 µs, 99 in 100 within 2.2 ms');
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
