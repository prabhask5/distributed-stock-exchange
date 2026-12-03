// The terminal's addresses (spec 09), and which screen each is.

export type Route =
  { screen: 'trade'; symbol?: string } | { screen: 'markets' } | { screen: 'lost' };

export function parse(pathname: string): Route {
  const parts = pathname.split('/').filter((part) => part !== '');
  if (parts.length === 0) {
    return { screen: 'trade' };
  }
  if (parts[0] === 's' && parts.length === 2 && /^[A-Za-z0-9.]{1,12}$/.test(parts[1] ?? '')) {
    return { screen: 'trade', symbol: (parts[1] ?? '').toUpperCase() };
  }
  if (parts[0] === 'markets' && parts.length === 1) {
    return { screen: 'markets' };
  }
  return { screen: 'lost' };
}
