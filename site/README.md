# optumssc.com

The public site: what Optum does, what's coming, and where to download it. Plain HTML and CSS: no build
step, no scripts, no outside fonts, no cookies or analytics (`_headers` sets a strict Content Security
Policy for Cloudflare Pages).

Deploy with `tools/release/deploy_site.sh`: it publishes this folder to the Cloudflare Pages project
`optumssc`, with the current downloads from `dist/` (built by `tools/release/build.sh`, not kept in git)
under `/downloads/`. The custom domain optumssc.com is attached in the Pages project's settings. Preview locally by opening `index.html`.

The logo files in `assets/` are trimmed web copies of the originals in `docs/images/`.
