// A page that finds one of its files missing loads itself again. That happens while the exchange
// is given a new version: the page came from the new gateway, and a file it names is asked of the
// old one, or the other way around. A moment later there is only the new one. This script has a
// name of its own, not one by its content, so that both have it.
(() => {
  const kept = 'dse-again';
  let waiting = false;
  const again = () => {
    let before = [];
    try {
      before = JSON.parse(sessionStorage.getItem(kept) ?? '[]');
    } catch {
      // No storage: it is tried again all the same, as slowly.
    }
    const now = Date.now();
    const late = before.filter((time) => now - time < 60_000);
    // A file that stays missing is not a new version on its way.
    if (waiting || late.length >= 10) {
      return;
    }
    waiting = true;
    try {
      sessionStorage.setItem(kept, JSON.stringify([...late, now]));
    } catch {
      // As above.
    }
    setTimeout(() => location.reload(), 1000);
  };
  // The page's own files are under /assets/. A proxy may put scripts of its own into the page
  // (Cloudflare its Web Analytics), which the content security policy or an ad blocker refuses:
  // those never load, however often the page does.
  const ours = (address) => address.startsWith(`${location.origin}/assets/`);
  addEventListener(
    'error',
    (event) => {
      const missing = event.target;
      if (
        (missing instanceof HTMLScriptElement && ours(missing.src)) ||
        (missing instanceof HTMLLinkElement && ours(missing.href))
      ) {
        again();
      }
    },
    true,
  );
  // A part that is loaded when it is needed, and what the page finds missing itself.
  addEventListener('vite:preloadError', again);
  addEventListener('dse:missing', again);
})();
