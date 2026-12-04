// node pull.mjs [--full] [out.sqlite]   (or: deno run -A pull.mjs ...)
//
// Keeps a local SQLite copy of the reports in D1, with the views from views.sql,
// for reading in whatever SQL tool you like. Start with the crashes view.
//
// Re-run to refresh: only reports not in the copy yet are read from D1. --full
// rebuilds the copy from scratch; a copy pull cannot bring up to date says so.
//
// Needs CLOUDFLARE_API_TOKEN (D1 Read is enough) and CLOUDFLARE_ACCOUNT_ID.
// The copy holds the HANDLEs players chose to send: keep it to yourself.
import { existsSync, readFileSync, renameSync, rmSync } from "node:fs";
import { DatabaseSync } from "node:sqlite";
import process from "node:process";
import { COPY_FORMAT, StaleCopy, update } from "./copy.js";

const DATABASE = "ja2-crashes";

const token = process.env.CLOUDFLARE_API_TOKEN;
const account = process.env.CLOUDFLARE_ACCOUNT_ID;
if (!token || !account) {
  console.error("set CLOUDFLARE_API_TOKEN and CLOUDFLARE_ACCOUNT_ID");
  process.exit(2);
}
const args = process.argv.slice(2);
const full = args.includes("--full");
const out = args.find((a) => a !== "--full") ?? "crashes.sqlite";

const api = async (path, body) => {
  const res = await fetch(`https://api.cloudflare.com/client/v4/accounts/${account}/d1/database${path}`, {
    method: body ? "POST" : "GET",
    headers: { Authorization: `Bearer ${token}`, "Content-Type": "application/json" },
    body: body && JSON.stringify(body),
  });
  const json = await res.json();
  if (!json.success) throw new Error(`${path}: ${JSON.stringify(json.errors)}`);
  return json.result;
};

const found = (await api(`?name=${DATABASE}`)).find((d) => d.name === DATABASE);
if (!found) throw new Error(`no D1 database named ${DATABASE} in this account`);
const query = async (sql, params) => (await api(`/${found.uuid}/query`, { sql, params }))[0].results;

const files = {
  schema: readFileSync(new URL("schema.sql", import.meta.url), "utf8"),
  views: readFileSync(new URL("views.sql", import.meta.url), "utf8"),
};

const format = (path) => {
  const db = new DatabaseSync(path);
  try { return db.prepare("PRAGMA user_version").get().user_version; } finally { db.close(); }
};

let added;
if (!full && existsSync(out) && format(out) === COPY_FORMAT) {
  const db = new DatabaseSync(out);
  try {
    added = await update(db, query, files);
  } catch (e) {
    if (!(e instanceof StaleCopy)) throw e;
    console.error(`${out}: ${e.message}; run again with --full`);
    process.exit(1);
  } finally {
    db.close();
  }
} else {
  // Built next to the target and moved over it only when complete, so a failed
  // rebuild leaves the previous copy intact.
  const tmp = `${out}.partial`;
  rmSync(tmp, { force: true });
  const db = new DatabaseSync(tmp);
  added = await update(db, query, files);
  db.close();
  renameSync(tmp, out);
}

const db = new DatabaseSync(out, { readOnly: true });
const { reports, releases } = db.prepare(
  "SELECT (SELECT count(*) FROM reports) AS reports, (SELECT count(*) FROM releases) AS releases").get();
db.close();
console.log(`${out}: ${added} new reports, ${reports} in all, ${releases} releases`);
