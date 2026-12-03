// The terminal's addresses (spec 09), and which screen each is.

export type Route =
  | { screen: 'trade'; symbol?: string }
  | {
      screen:
        'markets' | 'portfolio' | 'leaderboard' | 'developers' | 'how-it-works' | 'rules' | 'lost';
    };

const kScreens = [
  'markets',
  'portfolio',
  'leaderboard',
  'developers',
  'how-it-works',
  'rules',
] as const;

export function parse(pathname: string): Route {
  const parts = pathname.split('/').filter((part) => part !== '');
  if (parts.length === 0) {
    return { screen: 'trade' };
  }
  if (parts[0] === 's' && parts.length === 2 && /^[A-Za-z0-9.]{1,12}$/.test(parts[1] ?? '')) {
    return { screen: 'trade', symbol: (parts[1] ?? '').toUpperCase() };
  }
  const screen = kScreens.find((name) => name === parts[0]);
  if (screen !== undefined && parts.length === 1) {
    return { screen };
  }
  return { screen: 'lost' };
}
