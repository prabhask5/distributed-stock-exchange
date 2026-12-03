// The terminal: the shell, and in it the screen the address names.

import { route } from './router';
import { Developers } from './screens/developers/Developers';
import { HowItWorks } from './screens/developers/HowItWorks';
import { Rules } from './screens/developers/Rules';
import { Leaderboard } from './screens/leaderboard/Leaderboard';
import { Markets } from './screens/markets/Markets';
import { Portfolio } from './screens/portfolio/Portfolio';
import { Trade } from './screens/trade/Trade';
import { Lost, Shell } from './shell/Shell';

export function App() {
  const at = route.value;
  return (
    <Shell>
      {at.screen === 'trade' && <Trade />}
      {at.screen === 'markets' && <Markets />}
      {at.screen === 'portfolio' && <Portfolio />}
      {at.screen === 'leaderboard' && <Leaderboard />}
      {at.screen === 'developers' && <Developers />}
      {at.screen === 'how-it-works' && <HowItWorks />}
      {at.screen === 'rules' && <Rules />}
      {at.screen === 'lost' && <Lost />}
    </Shell>
  );
}
