# SquachWatches in the Wild, for this fork's flasher

The "SQUACHWATCHES IN THE WILD" box on
https://retrodroid32.github.io/SquachWatch-CYD/ counts installs made from the
page. Upstream's counter (`tools/install-counter`, count.squachwatch.com) only
accepts its own site, so this fork has its own: `worker.js` here, a Cloudflare
Worker with a D1 database, on Cloudflare's free plan.

It stores a number per board and nothing else: no address, no browser, no
time, no cookie. Only https://retrodroid32.github.io may count, and only the
boards in `BOARDS` at the top of `worker.js`.

## Setting it up (once, about ten minutes)

1. **A Cloudflare account.** https://dash.cloudflare.com/sign-up, the free plan.
2. **The database.** *Storage & databases* → *D1 SQL database* → *Create*.
   Name it `squachwatch-cyd-counts`. Location: automatic.
3. **The worker.** *Workers & Pages* → *Create* → *Create Worker*. Name it
   `squachwatch-cyd-count`, then *Deploy* (the hello-world code is fine for now).
4. **Connect them.** The worker → *Settings* → *Bindings* → *Add* →
   *D1 database*. Variable name **`DB`** (capitals, exactly), database: the one
   from step 2. Save.
5. **The code.** The worker → *Edit code*. Select all, paste the whole of
   `worker.js` from this folder, *Deploy*.
6. **Check it.** Open the worker's address in a browser,
   `https://squachwatch-cyd-count.<your-subdomain>.workers.dev/`. It should
   show `{"total":0,"boards":{}}`.
7. **Turn the box on.** Send that address to whoever maintains the flasher, or
   put it in `web-flasher/index.html` yourself: find `var API = '';` in the
   "SquachWatches in the Wild" block and set it to the address, with no slash
   at the end. Once that is published, every install from the page counts.

## Adding a board

A new board on the flasher goes in `BOARDS` in `worker.js` (paste and deploy
as in step 5), or its installs are refused. The page names it in `NAMES`, in
the same block of `web-flasher/index.html`.

Free-plan limits: 100,000 Worker requests and 100,000 D1 rows written a day.
An install is one row; a page visit is at most one read a minute.
