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
  await expect(running).toContainText('markets main, growth');
  await expect(running).toContainText('degraded: journal behind');
  await expect(running).toContainText('2,210 messages a second');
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
  await path.getByRole('button', { name: 'Previous step' }).click();
  await expect(path.locator('[aria-current="step"]')).toContainText('The gateway checks it');
  await page.getByRole('link', { name: "The market's rules" }).click();
  await expect(page).toHaveURL(/\/rules$/);
  await expect(page.getByRole('heading', { name: 'The rules', level: 1 })).toBeVisible();
  await expect(
    page.getByText('at the open and at the close say how long an order stands.'),
  ).toBeVisible();
});
