# Querying the crash reports

Everything here runs on the local copy `pull.mjs` keeps, never on D1. D1 holds
only the `reports` and `releases` tables; the views are in `views.sql`, which
`pull.mjs` puts in the copy. A query on them reads thousands of rows per report,
and D1 counts every one against its daily quota.

## Getting the copy

You need Node 22.13 or newer (or Deno), and a read-only API token with its
account id: ask the maintainer who runs the Worker's Cloudflare account. In this
directory:

```sh
export CLOUDFLARE_API_TOKEN=<token> CLOUDFLARE_ACCOUNT_ID=<account id>
node pull.mjs crashes.sqlite        # or: deno run -A pull.mjs crashes.sqlite
```

Run it again whenever you want the latest: it reads only the reports the copy
does not have yet. `--full` rebuilds the copy from scratch; `pull.mjs` says
when one is needed. A copy made before refreshing was incremental is rebuilt on
its first refresh.

The copy holds the HANDLEs players chose to send. Keep it to yourself.

## What is in it

- `crashes`: one row per distinct crash, those still happening on the latest
  release on top. `site` is the first function of ours on the stack, `fault` what
  went wrong and where, `example` a report id. Open this first.
- `crash_reports`: one row per report, its stack written out one call per line.
  `is_test` marks reports from `CRASH_TEST` in Ja2.ini.
- `report_*`: building blocks over the tables, one fact each, joined by report
  id: `report_frames`, `report_modules`, `report_calls`, `report_fault`,
  `report_site`, `report_release`, `report_text`.
- `reports` and `releases`: what was received, and the releases tagged by hand.

Any SQLite tool opens it (DB Browser for SQLite, DBeaver, DataGrip). With the
`sqlite3` shell, 3.44 or newer: `report_text` needs `group_concat(... ORDER BY)`.

## Queries

```sql
-- distinct crashes, still-happening-on-latest first
SELECT site, fault, in_latest_release AS latest, reports, named_players AS players,
       releases, last_seen, substr(example, 1, 12) AS example
  FROM crashes;

-- the newest 20 reports, CRASH_TEST ones included
SELECT received, build, release, player, is_test AS test, site, fault, substr(id, 1, 12) AS id
  FROM crash_reports ORDER BY received DESC LIMIT 20;

-- one report's fault and readable stack
SELECT fault, stack FROM crash_reports WHERE id LIKE '<id or prefix>%';

-- one report's frames, each placed in its module
SELECT idx, func, source, name, printf('%08X', rva) AS rva
  FROM report_frames WHERE id LIKE '<id or prefix>%' ORDER BY idx;

-- reports per day, tests left out
SELECT date(received) AS day, count(*) AS reports, count(DISTINCT site) AS sites
  FROM crash_reports WHERE NOT is_test GROUP BY day ORDER BY day DESC LIMIT 14;

-- reports per player HANDLE
SELECT player, count(*) AS reports, max(received) AS last_seen
  FROM crash_reports WHERE player <> '' AND NOT is_test
 GROUP BY player ORDER BY reports DESC;

-- reports per build, with the release it is
SELECT build, release, count(*) AS reports, sum(is_test) AS tests, max(received) AS last_seen
  FROM crash_reports GROUP BY build ORDER BY last_seen DESC;

-- what else was loaded: cnc-ddraw, an overlay, Wine
SELECT name, count(DISTINCT id) AS reports FROM report_modules GROUP BY name ORDER BY reports DESC;

-- reports the grammar did not fully understand: should be none
SELECT id, datetime(received_at, 'unixepoch') AS received, build FROM reports WHERE raw IS NOT NULL;
```

`report_text` gives a row back as the exact bytes the player's machine sent;
its SHA-256 is the report's id. The frame names in it are the only ones there
will be: nothing here has the PDB to name a frame again.

```sh
sqlite3 -noheader -list -newline '' crashes.sqlite \
  "SELECT text FROM report_text WHERE id = '<id>'" > report.txt
```

## As shell functions

For `~/.bashrc` or a file it sources. Set `CRASH_DIR` to this directory in your
checkout; `CRASHES_DB` is then the copy the commands above made. `crash_pull`
needs the two `CLOUDFLARE_` variables set, the rest only read the copy.

```sh
CRASH_DIR=~/source/crash-telemetry
CRASHES_DB=$CRASH_DIR/crashes.sqlite

crash ()          # crash "<sql>": run any query
{
    sqlite3 -box "$CRASHES_DB" "$1"
}

_crash_id ()      # a report id (or prefix) is hex, so it can go in a query
{
    [[ $1 =~ ^[0-9a-f]+$ ]] || { echo "usage: $2 <report id or prefix>" >&2; return 1; }
}

crash_pull ()     # crash_pull [--full]: refresh the copy
{
    node "$CRASH_DIR/pull.mjs" "$@" "$CRASHES_DB"
}

crashes ()        # distinct crashes, still-happening-on-latest first
{
    crash "SELECT site, fault, in_latest_release AS latest, reports, named_players AS players,
                  releases, last_seen, substr(example, 1, 12) AS example FROM crashes"
}

crash_recent ()   # crash_recent [n]: newest n reports (default 20), CRASH_TEST ones included
{
    local n=${1:-20}
    [[ $n =~ ^[0-9]+$ ]] || { echo "usage: crash_recent [n]" >&2; return 1; }
    crash "SELECT received, build, release, player, is_test AS test, site, fault, substr(id, 1, 12) AS id
             FROM crash_reports ORDER BY received DESC LIMIT $n"
}

crash_today ()    # reports received in the last 24 hours, tests left out
{
    crash "SELECT received, build, release, player, site, fault, substr(id, 1, 12) AS id
             FROM crash_reports WHERE NOT is_test AND received >= datetime('now', '-1 day')
            ORDER BY received DESC"
}

crash_stack ()    # crash_stack <id>: one report's fault and readable stack
{
    _crash_id "$1" crash_stack || return
    sqlite3 -noheader -list "$CRASHES_DB" \
        "SELECT received || '  build ' || coalesce(build, '?') || ' ' || release || '  ' || player
                || char(10) || fault || char(10) || 'id ' || id || char(10) || char(10) || stack
           FROM crash_reports WHERE id LIKE '$1%' LIMIT 1"
}

crash_report ()   # crash_report <id>: the report as uploaded, byte for byte
{
    _crash_id "$1" crash_report || return
    sqlite3 -noheader -list -newline '' "$CRASHES_DB" \
        "SELECT text FROM report_text WHERE id LIKE '$1%' LIMIT 1"
}

crash_players ()  # reports per player HANDLE
{
    crash "SELECT player, count(*) AS reports, max(received) AS last_seen
             FROM crash_reports WHERE player <> '' AND NOT is_test
            GROUP BY player ORDER BY reports DESC"
}

crash_builds ()   # reports per build, with the release it is
{
    crash "SELECT build, release, count(*) AS reports, sum(is_test) AS tests, max(received) AS last_seen
             FROM crash_reports GROUP BY build ORDER BY last_seen DESC"
}

crash_daily ()    # crash_daily [days]: reports per day (default 14), tests left out
{
    local n=${1:-14}
    [[ $n =~ ^[0-9]+$ ]] || { echo "usage: crash_daily [days]" >&2; return 1; }
    crash "SELECT date(received) AS day, count(*) AS reports, count(DISTINCT site) AS sites
             FROM crash_reports WHERE NOT is_test AND received >= date('now', '-$n days')
            GROUP BY day ORDER BY day DESC"
}

crash_releases ()
{
    crash "SELECT * FROM releases ORDER BY released_at DESC"
}
```
