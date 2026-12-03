import '@fontsource-variable/archivo/standard.css';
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
