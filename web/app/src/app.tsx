// The terminal: the shell, and in it the screen the address names.

import { route } from './router';
import { Markets } from './screens/markets/Markets';
import { Trade } from './screens/trade/Trade';
import { Lost, Shell } from './shell/Shell';

export function App() {
  const at = route.value;
  return (
    <Shell>
      {at.screen === 'trade' && <Trade />}
      {at.screen === 'markets' && <Markets />}
      {at.screen === 'lost' && <Lost />}
    </Shell>
  );
}
