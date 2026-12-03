// Spec 09: the Developers page, How it works and the rules, against the fake exchange.

import { expect, test } from './exchange';

const desk = (name: string) => name.startsWith('desk');

test.describe('the Developers page', () => {
  test('says where to connect, as the exchange says it', async ({ page, visit }) => {
    await visit('/developers');
    await expect(page).toHaveTitle('Developers on the Distributed Stock Exchange');
    const where = page.getByRole('region', { name: 'Where to connect' });
    await expect(where).toContainText('fix.exchange.example.com:443 over TLS, TargetCompID DSE');
    await expect(where).toContainText(/ws:\/\/127\.0\.0\.1:\d+\/api\/v1\/ws/);
    // The samples carry the same.
    const samples = page.getByRole('region', { name: 'Code to start from' });
    await expect(samples).toContainText('SocketConnectHost=fix.exchange.example.com');
    await expect(samples).toContainText('SocketUseSSL=Y');
    await samples.getByRole('tab', { name: 'Python, simplefix' }).click();
    await expect(samples).toContainText('server_hostname="fix.exchange.example.com"');
    await samples.getByRole('tab', { name: 'JavaScript' }).click();
    await expect(samples).toContainText('new WebSocket(');
    // And every message of the WebSocket has an example.
    const reference = page.getByRole('region', { name: 'WebSocket messages' });
    for (const type of [
      'subscribe',
      'order.new',
      'order.replace',
      'book.snapshot',
      'exec',
      'kick',
    ]) {
      await expect(
        reference
          .getByRole('term')
          .filter({ hasText: new RegExp(`^${type.replace('.', '\\.')}$`) })
          .first(),
      ).toBeVisible();
    }
  });

  test('makes a FIX credential, shows its secret once, and revokes it', async ({
    page,
    visit,
  }, info) => {
    await visit('/developers');
    const credentials = page.getByRole('region', { name: 'Credentials' });
    await expect(credentials).toContainText('No FIX credentials yet.');
    await credentials.getByLabel('Label', { exact: true }).fill('my bot');
    await credentials.getByRole('button', { name: 'Make a FIX credential' }).click();
    await expect(credentials.getByTestId('secret')).toHaveText(
      'FAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAKEFAK',
    );
    await expect(
      credentials.getByRole('row', { name: /DSE-FAKE000041 my bot 2026-12-02 Never/ }),
    ).toBeVisible();
    if (desk(info.project.name)) {
      await expect(page).toHaveScreenshot('developers.png', { fullPage: false });
    }
    await credentials.getByRole('button', { name: 'I have copied it' }).click();
    await expect(credentials.getByTestId('secret')).toHaveCount(0);
    // Gone from this page, it is gone: coming back does not show it.
    await page.reload();
    await expect(page.getByTestId('secret')).toHaveCount(0);
    await page.getByRole('button', { name: 'Revoke DSE-FAKE000041' }).click();
    await expect(page.getByRole('region', { name: 'Credentials' })).toContainText(
      'No FIX credentials yet.',
    );
  });

  test('makes a token that only reads', async ({ page, visit }) => {
    await visit('/developers');
    const credentials = page.getByRole('region', { name: 'Credentials' });
    await credentials.getByRole('tab', { name: 'API tokens' }).click();
    await credentials.getByRole('radio', { name: 'Read only' }).click();
    await credentials.getByRole('button', { name: 'Make a token' }).click();
    await expect(credentials.getByTestId('secret')).toHaveText('dse_FAKE41FAKEFAKEFAKEFAKE');
    await expect(credentials.getByRole('row', { name: /dse_FAKE41… – Read only/ })).toBeVisible();
  });
});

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
