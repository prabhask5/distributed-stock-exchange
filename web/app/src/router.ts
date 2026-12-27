// Where the terminal is (§ Website): the address bar as a signal. The screens are few and
// their addresses flat, so this is all the routing there is.

import { computed, signal } from '@preact/signals';
import { parse } from './routes';

const path = signal(location.pathname);

export const route = computed(() => parse(path.value));

export function go(to: string, how: 'push' | 'replace' = 'push'): void {
  if (to === path.value) {
    return;
  }
  if (how === 'push') {
    history.pushState(null, '', to);
  } else {
    history.replaceState(null, '', to);
  }
  path.value = to;
}

addEventListener('popstate', () => {
  path.value = location.pathname;
});

/** A link's click: handled here unless the person asked for a new tab or window. */
export function follow(event: MouseEvent, to: string): void {
  if (event.button !== 0 || event.metaKey || event.ctrlKey || event.shiftKey || event.altKey) {
    return;
  }
  event.preventDefault();
  go(to);
}
