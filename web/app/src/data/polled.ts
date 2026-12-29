// What a page asks for again every ten seconds, which is how often the exchange works it out.

import { useEffect, useState } from 'preact/hooks';

const kEveryMs = 10_000;

/** What `load` last answered, and whether it has yet to and could not. Asked anew when `key` changes,
 * and every `everyMs`. */
export function usePolled<T>(
  load: () => Promise<T>,
  key: unknown = undefined,
  everyMs = kEveryMs,
): { value: T | undefined; failed: boolean } {
  const [value, setValue] = useState<T>();
  const [failed, setFailed] = useState(false);
  useEffect(() => {
    let gone = false;
    setFailed(false);
    const ask = () =>
      load()
        .then((answer) => !gone && setValue(() => answer))
        .catch(() => !gone && setFailed(true));
    void ask();
    const every = setInterval(() => void ask(), everyMs);
    return () => {
      gone = true;
      clearInterval(every);
    };
    // `load` is the same question for the same key.
  }, [key]);
  return { value, failed };
}
