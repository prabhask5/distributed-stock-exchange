import { defineConfig } from 'vitest/config';

// Every test lives under the repository's tests/ directory (§ Testing), outside
// this workspace: the root is the repository, and the test API comes from
// globals because a test file there cannot resolve an import of vitest.
export default defineConfig({
  root: '..',
  test: {
    include: ['tests/web/**/*.test.{ts,tsx}'],
    globals: true,
  },
});
