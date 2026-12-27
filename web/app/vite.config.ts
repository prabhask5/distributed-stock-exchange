import { readdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { join } from 'node:path';
import { brotliCompressSync, constants, gzipSync } from 'node:zlib';
import preact from '@preact/preset-vite';
import { defineConfig, type Plugin } from 'vite';

/** What compresses: text. A font or an image is compressed already. */
const kText = /\.(html|js|css|svg|json|txt)$/;

function files(directory: string): string[] {
  return readdirSync(directory).flatMap((name) => {
    const path = join(directory, name);
    return statSync(path).isDirectory() ? files(path) : [path];
  });
}

/**
 * The gateway serves `<file>.br` and `<file>.gz` beside a file as its compressed variants
 * (§ Web API) and compresses nothing itself: they are made here, once, as small as they get.
 */
function precompressed(): Plugin {
  return {
    name: 'dse-precompressed',
    apply: 'build',
    closeBundle() {
      for (const path of files(join(import.meta.dirname, 'dist')).filter((one) =>
        kText.test(one),
      )) {
        const content = readFileSync(path);
        writeFileSync(
          `${path}.br`,
          brotliCompressSync(content, {
            params: {
              [constants.BROTLI_PARAM_QUALITY]: constants.BROTLI_MAX_QUALITY,
              [constants.BROTLI_PARAM_SIZE_HINT]: content.length,
            },
          }),
        );
        writeFileSync(`${path}.gz`, gzipSync(content, { level: 9 }));
      }
    },
  };
}

export default defineConfig({
  plugins: [preact(), precompressed()],
});
