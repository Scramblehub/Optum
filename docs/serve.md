# `optum serve`: the builder's suite as a web app

One server, two ways to reach it:

| | How | Status |
|---|---|---|
| **Downloadable app** | run `optum serve` on your own machine, open `http://127.0.0.1:8400/` | done |
| **Web app** | the same server behind a Cloudflare Tunnel, with Cloudflare Access in front | later: needs a domain |

It always listens on 127.0.0.1 only. A tunnel connects to it locally, so nothing on the machine is
opened to the network.

## Start it

From the repo, `./suite` does everything: it fetches the libraries, builds, and serves the demo. Or by hand:

```sh
optum serve --model demo/model.json --recordings demo/recordings
# the first run at a terminal asks for an admin's name and password
# serving the builder's suite on http://127.0.0.1:8400/
```

Sign in, and `/suite/` is the builder's suite. Any recordings and model work, for example the test
company's (`--model model.json --recordings testco/recordings`) or the demo company's
([demo/](../demo/)).

| Flag | |
|---|---|
| `--port N` | another port (0: any free one) |
| `--dev-template Core/console/suite.html` | read the page template from disk on every build and watch it: front-end edits show up without rebuilding optum |
| `--secure-cookies` | mark cookies Secure, once it's reached over https (the tunnel) |
| `--session-hours N` | how long a sign-in lasts (default 12) |

## What it serves

| Path | |
|---|---|
| `/login` | Optum's sign-in |
| `/suite/` | the suite's page, with a small bar added by the server: who's signed in, sign out |
| `/suite/<file>` | `openapi.json`, `types.ts`, `data.json`, `mock_server.py` (and `suite.json`) |
| `/mock/<path>` | the mock back end at the real system's paths, e.g. `/mock/wp-json/wc/v3/orders`. It is in memory and shared by everyone signed in. It refuses a status change the recordings never showed (409, with the changes that are allowed), and new records start in the first state |
| `/api/me`, `/api/version` | who's signed in; the suite's version (pages reload when it changes) |
| `/api/admin/rebuild`, `/api/admin/reset-mock` | admins only: rebuild now; put the mock back to the recordings |

**Hot reload.** The recordings, the model and the `--dev-template` file are watched. When one of
them changes and then settles, the suite is rebuilt, the mock is reset to it, and open pages reload.
If a build fails, the last good suite is still served and the page shows the error.

## Users and sign-in

- **Users file:** `optum users add NAME --role admin|viewer`, `optum users remove NAME`, `optum users
  list`. The file is `~/.config/optum/users.json` (or `$XDG_CONFIG_HOME/optum/users.json`); `--users FILE`
  picks another.
  - With no admin yet, `optum serve` at a terminal asks for one. Without a terminal it refuses to start,
    so nobody can be created without a person typing the name and password.
  - Passwords are asked for (or read from stdin), never passed as arguments, and are at least 12
    characters.
  - Only PBKDF2-SHA256 hashes are stored (600,000 iterations, a random salt each), in a file only its
    owner can read.
  - The file is read at each sign-in, so users can be added while the server runs.
- **Roles:** viewers use the suite and the mock; admins can also rebuild and reset the mock.
- **Sessions:**
  - a random 256-bit token in an `HttpOnly`, `SameSite=Strict` cookie, held in memory, so a restart
    signs everyone out;
  - signing out ends the session on the server.
- **Failed sign-ins:** after 5 for a name, it waits 15 minutes. An unknown name takes as long to
  refuse as a wrong password.
- **Cross-site requests:** every change must be sent as JSON (`Content-Type: application/json`),
  which a cross-site form can't send, and the session cookie is `SameSite=Strict`.
- **Headers:** a Content-Security-Policy, `frame-ancestors 'none'`, `nosniff` and `no-referrer`.

## Later: the web app through Cloudflare

Once there's a domain on Cloudflare:

- a named tunnel (`cloudflared tunnel create optum`) routing a hostname to `http://127.0.0.1:8400`;
- a Cloudflare Access application on that hostname, allowing only named emails, so nobody else
  reaches the sign-in page at all;
- `--secure-cookies`;
- the server checking Cloudflare Access's signed header (`Cf-Access-Jwt-Assertion`) itself, so a
  tunnel set up without Access still can't be used.
