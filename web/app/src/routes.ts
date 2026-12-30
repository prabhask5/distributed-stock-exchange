// The terminal's addresses (§ Website), and which screen each is.

export type Route =
  | { screen: 'trade'; symbol?: string }
  /** The leaderboard of people, or how they stand against the simulated firms. */
  | { screen: 'leaderboard'; of: 'people' | 'firms' }
  | { screen: 'traders'; firm?: string }
  | {
      screen:
        | 'board'
        | 'markets'
        | 'portfolio'
        | 'floor'
        | 'wire'
        | 'control'
        | 'speed'
        | 'how-it-works'
        | 'rules'
        | 'lost';
    };

const kScreens = [
  'markets',
  'portfolio',
  'floor',
  'wire',
  'control',
  'speed',
  'how-it-works',
  'rules',
] as const;

export function parse(pathname: string): Route {
  const parts = pathname.split('/').filter((part) => part !== '');
  if (parts.length === 0) {
    return { screen: 'board' };
  }
  if (parts[0] === 'trade' && parts.length === 1) {
    return { screen: 'trade' };
  }
  if (parts[0] === 's' && parts.length === 2 && /^[A-Za-z0-9.]{1,12}$/.test(parts[1] ?? '')) {
    return { screen: 'trade', symbol: (parts[1] ?? '').toUpperCase() };
  }
  if (
    parts[0] === 'leaderboard' &&
    (parts.length === 1 || (parts.length === 2 && parts[1] === 'firms'))
  ) {
    return { screen: 'leaderboard', of: parts.length === 1 ? 'people' : 'firms' };
  }
  if (parts[0] === 'traders' && parts.length === 1) {
    return { screen: 'traders' };
  }
  if (parts[0] === 'traders' && parts.length === 2 && /^[a-z0-9-]{1,40}$/.test(parts[1] ?? '')) {
    return { screen: 'traders', firm: parts[1] ?? '' };
  }
  const screen = kScreens.find((name) => name === parts[0]);
  if (screen !== undefined && parts.length === 1) {
    return { screen };
  }
  return { screen: 'lost' };
}
