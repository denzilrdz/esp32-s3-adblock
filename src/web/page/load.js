// Fetches the script of the page. It has its own file and address, so browsers keep it until the
// firmware changes. A blocker that is busy or just starting gets asked again, more and more rarely.
(function load(n) {
  const s = document.createElement("script"),
    // How often this tab has started over. No storage: don't, it could go on for ever.
    round = (v) => {
      try {
        const t = sessionStorage;
        if (v === 0) delete t.ld;
        else if (v) t.ld = v;
        return +t.ld || 0;
      } catch {
        return 2;
      }
    };
  // Only the script that this page was built with. Another device can have had this address before and
  // left its own in the browser's cache; the time asks past that, at an address nobody could prepare.
  s.integrity = "sha256-{{sum}}";
  s.src = "{{app}}" + (n ? "?" + Date.now() : "");
  s.onload = () => round(0);
  s.onerror = () => {
    s.remove();
    if (n < 3) return setTimeout(load, 2000 * 2 ** n, n + 1);
    // Perhaps the address of an older firmware: the page itself has to be fetched again.
    const r = round();
    if (r < 2) {
      round(r + 1);
      return location.reload();
    }
    const b = document.createElement("button");
    b.className = "btn main";
    b.append("Try again");
    b.onclick = () => {
      round(0);
      location.reload();
    };
    document.querySelector(".ld").replaceChildren("The page didn’t arrive completely. ", b);
  };
  document.body.append(s);
})(0);
