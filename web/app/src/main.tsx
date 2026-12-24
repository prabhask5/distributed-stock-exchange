import '@fontsource/ibm-plex-sans/latin-500.css';
import '@fontsource/ibm-plex-sans/latin-700.css';
import '@fontsource/ibm-plex-sans/latin-ext-500.css';
import '@fontsource/ibm-plex-sans/latin-ext-700.css';
import '@dse/tokens/tokens.css';
import './global.css';

import { render } from 'preact';
import { App } from './app';
import { start } from './data/store';

const root = document.getElementById('app');
if (root) {
  start();
  render(<App />, root);
}
