# The about page's two inline SVG charts (site/about.html; the site allows no scripts). Paste the output in
# place of the old <svg> when a figure changes:  python3 tools/site/about_charts.py spend|waffle
BLUE, ORANGE, INK, MUTED, LINE = "#0a5bd6", "#d9480f", "#16203a", "#55607a", "#dfe5f0"
PER_HEAD, UNUSED = 9455, 0.36  # Zylo 2026 SaaS Management Index: median spend per employee; licences unused

def money(x):
    return f"${x/1e6:.1f}M" if x >= 1e6 else f"${round(x/1e3):,}k"

def spend_chart():
    sizes = [50, 200, 500, 1000, 2000]
    W, left, right, row, top = 760, 118, 168, 46, 8
    plot = W - left - right
    top_total = sizes[-1] * PER_HEAD
    H = top + row * len(sizes) + 6
    out = [f'<svg class="chart" viewBox="0 0 {W} {H}" role="img" aria-labelledby="spend-title spend-desc">',
           '<title id="spend-title">Software spend a year by company size, and the part on unused licences</title>',
           f'<desc id="spend-desc">At the median of $9,455 a person and 36% of licences unused: '
           + "; ".join(f"{n:,} people: {money(n*PER_HEAD)} spent, {money(n*PER_HEAD*UNUSED)} unused" for n in sizes) + ".</desc>"]
    for i, n in enumerate(sizes):
        y = top + i * row
        total = n * PER_HEAD
        used_w = plot * total * (1 - UNUSED) / top_total
        unused_w = plot * total * UNUSED / top_total
        bh, by = 22, y + 8
        out.append(f'<text x="{left - 12}" y="{by + 16}" text-anchor="end" font-size="15" fill="{INK}">{n:,} people</text>')
        out.append(f'<rect x="{left}" y="{by}" width="{max(used_w - 1, 1):.1f}" height="{bh}" fill="{BLUE}"><title>{n:,} people: {money(total*(1-UNUSED))} on licences in use</title></rect>')
        x0, w, r = left + used_w + 1, max(unused_w - 1, 2), min(4, max(unused_w - 1, 2) / 2)
        out.append(f'<path d="M{x0:.1f},{by} h{w - r:.1f} a{r},{r} 0 0 1 {r},{r} v{bh - 2*r} a{r},{r} 0 0 1 -{r},{r} h-{w - r:.1f} z" fill="{ORANGE}">'
                   f'<title>{n:,} people: {money(total*UNUSED)} a year on unused licences</title></path>')
        out.append(f'<text x="{left + used_w + unused_w + 10:.1f}" y="{by + 16}" font-size="15" fill="{INK}"><tspan font-weight="700">{money(total*UNUSED)}</tspan>'
                   f'<tspan fill="{MUTED}"> of {money(total)}</tspan></text>')
    out.append(f'<line x1="{left}" y1="{top}" x2="{left}" y2="{H - 4}" stroke="{LINE}" stroke-width="1"/>')
    out.append("</svg>")
    return "\n".join(out)

def waffle():
    cell, gap, cols = 24, 4, 10
    W = cols * (cell + gap) - gap
    out = [f'<svg class="waffle" viewBox="0 0 {W} {W}" role="img" aria-labelledby="w-title w-desc">',
           '<title id="w-title">Which features get the clicks</title>',
           '<desc id="w-desc">A hundred squares for a product\'s features: about 6 of them get 80% of all clicks; the other 94 share the remaining 20%.</desc>']
    for k in range(100):
        x, y = (k % cols) * (cell + gap), (k // cols) * (cell + gap)
        used = k < 6
        tip = "one of the 6.4% of features that get 80% of the clicks" if used else "one of the other 93.6% of features, sharing 20% of the clicks"
        out.append(f'<rect x="{x}" y="{y}" width="{cell}" height="{cell}" rx="4" fill="{BLUE if used else ORANGE}"><title>{tip}</title></rect>')
    out.append("</svg>")
    return "\n".join(out)

if __name__ == "__main__":
    import sys
    print(spend_chart() if sys.argv[1] == "spend" else waffle())
