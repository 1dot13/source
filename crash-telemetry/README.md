# Crash telemetry sink

Receives the crash reports `sgp::processCrashTelemetry` uploads and stores each as a
row in D1. `schema.sql` is the data model, `parse.js` the report grammar, and the
Worker the little that is left. `views.sql` reads the rows, in a local copy only.

Reports arrive with their frames named. `sgp/crash_telemetry.cpp` resolves them
against the PDB shipped beside the exe before uploading, and holds back a fault it
cannot name — so a frame here carries where the code was and each function it was
inlined into, not a bare address. Nothing in this directory needs a PDB, and
nothing here can recover a name the client did not send.

## Deploy

```sh
npm i -g wrangler                                            # once
wrangler login                                               # once
wrangler d1 create ja2-crashes                               # once
wrangler d1 execute ja2-crashes --remote --file=schema.sql
wrangler deploy
```

`wrangler.toml` names the database and holds no id, so nothing in it is tied to
one Cloudflare account: wrangler finds `ja2-crashes` in whichever account it is
logged into. That needs a wrangler that resolves D1 bindings by name — 4.124 does.

Then put the printed `https://ja2-crash-reports.<subdomain>.workers.dev` into
`gamedir/Ja2.ini`:

```ini
[Ja2 Settings]
CRASH_TELEMETRY_URL = https://ja2-crash-reports.<subdomain>.workers.dev
```

Empty or missing key = telemetry off, reports just accumulate locally.

Re-running the schema is safe — every statement in it is `IF NOT EXISTS`. Never run
`views.sql` against D1: a query on its views reads thousands of rows per report,
and D1 counts every one against the daily quota.

## Reading it

Get a local copy and open it in any SQLite tool (DB Browser for SQLite,
DBeaver, DataGrip, `sqlite3`). Re-run to refresh it: only reports the copy lacks
are read from D1, and `--full` rebuilds it from scratch. It takes Node 22.13 or
newer (or Deno) and a read-only token: ask the maintainer who runs the Worker's
Cloudflare account.

```sh
export CLOUDFLARE_API_TOKEN=<token> CLOUDFLARE_ACCOUNT_ID=<account id>
node pull.mjs crashes.sqlite        # or: deno run -A pull.mjs crashes.sqlite
```

What is in it, and queries to start from, as SQL and as shell functions:
[QUERIES.md](QUERIES.md).

Shipping a release tags every report from its commit, past ones included, once
its row is added by hand in the D1 console:

```sql
INSERT INTO releases VALUES ('v6', '3394695a387a14c78e92b158cfdcf50e4068c96b', '2026-11-11');
```

### Read access

Developers who only read need an account-owned API token with the **D1 Read**
permission and nothing else; `pull.mjs` and wrangler act with exactly the
token's permissions:

```sh
export CLOUDFLARE_API_TOKEN=<token> CLOUDFLARE_ACCOUNT_ID=<account id>
node pull.mjs crashes.sqlite
```

The token reads every D1 database in the account, and the reports carry the
HANDLEs players chose to send, so it goes only to people who need it. Check a
new token once: `pull.mjs` works, a `CREATE TABLE` through wrangler is refused.

## Test without the game

```sh
node test.mjs      # grammar, views, status-code contract. No network, no wrangler.
```

`test.mjs` runs `schema.sql` in node's SQLite and hands the Worker a binding backed
by it. Its fixtures are real uploads, captured from the client under Wine, not
reports written to match the grammar.

Against a local instance:

```sh
wrangler d1 execute ja2-crashes --local --file=schema.sql   # once
wrangler dev                                                # http://localhost:8787
curl -X POST --data-binary @fixtures/fault.txt localhost:8787
wrangler d1 execute ja2-crashes --local --command "SELECT id, code, build FROM reports"
```

Expect `204` for a report and `400` for junk (`curl -X POST -d hello localhost:8787`).
`--local` and `--remote` are different databases.

## Status codes are a contract

The client (`reportIsSettled()` in `sgp/crash_telemetry.cpp`) deletes its copy of a
report on 2xx and on 400/413/415, and keeps it on everything else. So:

| Status | Meaning | Client does |
| --- | --- | --- |
| 2xx | stored | deletes its copy |
| 400 | not a crash report, or too big | deletes its copy |
| 429 | throttled | keeps it, retries next launch |
| 5xx | our fault (D1 unreachable, binding missing) | keeps it, retries next launch |

**Never answer a settling 4xx for a failure on our side** — that silently destroys
the report. 429 is the one 4xx that is safe here, precisely because the client does
not settle it.

The same report sent twice is one row: the primary key is the hash of its text, and
a request that times out after we committed is one the client sends again.

## Rate limiting

A per-IP cap, via the `UPLOAD_LIMITER` binding in `wrangler.toml`, checked before
the body is read. The ceiling (50/minute) has to clear `kMaxUploadsPerRun` (20) in
the client, or a player draining a backlog throttles themselves.

This has to be a binding with a `.limit()` call in `worker.js`, not a dashboard
rule: WAF rate limiting rules need a zone, and a `workers.dev` subdomain is not
one. The counter is per-colo and best-effort, so treat the number as a rough
ceiling.

Adding the binding from the Cloudflare dashboard instead would leave `wrangler.toml`
out of sync, and the next `wrangler deploy` would drop it. Edit the file.

## Not done

No authentication. The endpoint is public and its URL ships in every player's
`Ja2.ini`, so assume it will eventually be found; the size and `*** CRASH` checks
only keep out drive-by scanners. Every field in a row is therefore attacker-chosen:
bound, never interpolated, and never read back as anything but text. Blast radius
of abuse is rows we delete.

The per-IP limiter does nothing against a distributed flood — that would spend the
D1 write budget and the 100k/day request budget, not money.

Nothing pushes. A crash never seen before does not announce itself; you go and look.
