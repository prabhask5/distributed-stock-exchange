// The browser tests of the terminal (spec 14). `scripts/e2e.sh` builds the terminal and runs
// them in the toolchain image, whose browsers are those of this Playwright.

import { defineConfig, devices } from '@playwright/test';

export default defineConfig({
  testDir: '.',
  outputDir: '../../build/e2e/results',
  // One baseline for every machine: the fonts are the terminal's own, and the little that
  // differs between processors in how a browser draws is allowed for below.
  snapshotPathTemplate: 'baselines/{arg}-{projectName}{ext}',
  fullyParallel: true,
  // Each test has a browser and an exchange of its own: two at a time is what a 4-processor
  // runner keeps up with (more, and what is right comes late).
  workers: 2,
  timeout: 60_000,
  forbidOnly: true,
  retries: 0,
  reporter: [['list']],
  expect: {
    timeout: 10_000,
    toHaveScreenshot: { maxDiffPixelRatio: 0.01, animations: 'disabled', caret: 'hide' },
  },
  use: {
    locale: 'en-US',
    timezoneId: 'UTC',
    colorScheme: 'dark',
    trace: 'retain-on-failure',
  },
  projects: [
    {
      name: 'desk',
      use: { ...devices['Desktop Chrome'], viewport: { width: 1440, height: 900 } },
    },
    {
      name: 'phone',
      use: { ...devices['Pixel 7'] },
    },
    // The look is Chromium's (spec 09): the other browsers are held to the behaviour.
    {
      name: 'desk-firefox',
      use: { ...devices['Desktop Firefox'], viewport: { width: 1440, height: 900 } },
      ignoreSnapshots: true,
    },
    {
      name: 'desk-webkit',
      use: { ...devices['Desktop Safari'], viewport: { width: 1440, height: 900 } },
      ignoreSnapshots: true,
    },
    {
      name: 'phone-webkit',
      use: { ...devices['iPhone 14'] },
      ignoreSnapshots: true,
    },
  ],
});
