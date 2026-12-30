// Fetches the script of the page. It has its own file and address, so browsers keep it until the
// firmware changes. A blocker that is busy or just starting gets asked again.
(function load(n) {
  const s = document.createElement("script");
  s.src = "{{app}}";
  s.onerror = () => {
    s.remove();
    // The address of an older firmware: the page itself has to be fetched again.
    if (n === 5) location.reload();
    else setTimeout(load, 2000, n + 1);
  };
  document.body.append(s);
})(0);
