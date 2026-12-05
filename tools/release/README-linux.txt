Optum Audit (for Linux, x86-64)

Find the software you pay for, choose what counts, and get your report.

To start it: double-click optum-audit (or run ./optum-audit in a terminal here). It opens in its own
window; close the window when you're done.

To have it in your app launcher: run ./install.sh here (for you only, no sudo). ./install.sh --remove
takes it out again.

The window needs WebKitGTK, which most desktops have (on others: sudo apt install libwebkit2gtk-4.1-0,
or your system's package for it). Without it, Optum opens in your browser instead: then leave the
terminal open while you use it, and press Ctrl+C there when you're done. ./optum-audit --browser
always uses the browser.

Optum reads your browser history (site names and times only) and the names of your installed apps,
here, on this computer. Your history, statements and reports stay on it.

This is a beta. When you first start it, Optum asks whether to send us anonymous usage data, only to fix
problems and improve it: which steps you used, counts, the names of the known tools you include (like
"HubSpot"), errors with file paths removed, your system and Optum's version. Never your history, your
statements or anything about what you pay, your report, tools you mark personal, or your name, email or
files. Say no and nothing is sent; you can change it at the bottom of the page. Your choices,
statements and reports are kept in ~/.local/share/optum-audit; "Forget everything" in the app empties it.

If nothing opens, copy the address the terminal prints into your browser.
Questions: https://optumssc.com
