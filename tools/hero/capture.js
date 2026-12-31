// Pictures of the demo for scene.html: a function for Playwright, `await capture(browser, url, dir)`.
// Writes desk-flat.png, desk-nobars.png and ph-family.png, and returns the 24 pairs for `vals` in the scene.
module.exports = async (browser, url, dir) => {
  let vals;
  for (const [name, width, height, query] of [
    ["desk", 1280, 1064, ""],
    ["phone", 390, 844, "?see=family#devices"],
  ]) {
    const ctx = await browser.newContext({
      viewport: { width, height },
      deviceScaleFactor: 3,
      reducedMotion: "reduce",
    });
    await ctx.addInitScript(() => {
      localStorage.setItem("theme", "dark");
      localStorage.setItem("pal", "p1");
    });
    const page = await ctx.newPage();
    await page.goto(url + query);
    await page.waitForTimeout(3000);
    const field = await page.$("input[type=password]");
    if (field && (await field.isVisible())) {
      await field.fill("any password"); // the demo takes any
      await page.keyboard.press("Enter");
      await page.waitForTimeout(3000);
    }
    await page.evaluate(() => {
      document.querySelector(".demo").remove();
      document.documentElement.style.background = document.body.style.background = "#000";
      // the menu would cut through the words of this card
      for (const c of document.querySelectorAll(".card"))
        if (/^Everyone else/.test(c.innerText)) for (const x of c.children) x.style.visibility = "hidden";
    });
    await page.waitForTimeout(300);
    if (name === "phone") await page.screenshot({ path: dir + "/ph-family.png" });
    else {
      await page.screenshot({ path: dir + "/desk-flat.png" });
      vals = await page.evaluate(() => {
        const bars = [...document.querySelectorAll(".card")[1].querySelectorAll("i")].filter((i) =>
          i.querySelector("u"),
        );
        return bars.map((i) => {
          i.classList.remove("at");
          return [...i.querySelectorAll("u")].map((u) => {
            u.style.visibility = "hidden";
            return +(u.style.transform.match(/, ([\d.]+)%/) || [0, 0])[1];
          });
        });
      });
      await page.screenshot({ path: dir + "/desk-nobars.png" });
    }
    await ctx.close();
  }
  return vals;
};
