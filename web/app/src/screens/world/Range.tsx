// Over how long (§ Website): a day, a week, a month, or for as long as the exchange has kept it.

import { Choice } from '../../ui';
import type { Range } from './line';

const kRanges = [
  { id: 'day', name: 'Today' },
  { id: 'week', name: 'Week' },
  { id: 'month', name: 'Month' },
  { id: 'all', name: 'All time' },
] as const;

export function Ranges({ chosen, onChoose }: { chosen: Range; onChoose: (range: Range) => void }) {
  return <Choice label="Over how long" options={kRanges} chosen={chosen} onChoose={onChoose} />;
}
