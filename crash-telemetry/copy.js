// Brings a local SQLite copy of D1 up to date. pull.mjs is the command; this is
// the part test.mjs can drive with a fake D1.
//
// reports is append-only, so only the rows past the copy's highest rowid are
// fetched, and D1 rowids are kept so that stays true. releases is small and
// copied whole. views.sql is re-run each time.
import { DatabaseSync } from "node:sqlite";

// Kept in the copy's user_version. A copy with any other value is rebuilt from
// scratch; bump it when a copy can no longer be brought up to date in place.
export const COPY_FORMAT = 1;

const PAGE = 500;

export class StaleCopy extends Error {}

const columns = (db, table) =>
  db.prepare(`SELECT name, type, "notnull", dflt_value, pk FROM pragma_table_info(?)`).all(table);

// Columns added to schema.sql are added to the copy. A column D1 gains has to be
// nullable or have a default, so ADD COLUMN can always take it. Anything else is
// a copy only --full can fix.
const addColumns = (db, want) => {
  const tables = want.prepare("SELECT name FROM sqlite_schema WHERE type = 'table'").all();
  for (const { name: table } of tables) {
    const have = new Map(columns(db, table).map((c) => [c.name, c]));
    for (const c of columns(want, table)) {
      const h = have.get(c.name);
      have.delete(c.name);
      if (!h) {
        if (c.pk) throw new StaleCopy(`${table}.${c.name} is a new key column`);
        db.exec(`ALTER TABLE ${table} ADD COLUMN "${c.name}" ${c.type}` +
          (c.notnull ? " NOT NULL" : "") + (c.dflt_value === null ? "" : ` DEFAULT ${c.dflt_value}`));
      } else if (h.type !== c.type || h.notnull !== c.notnull || h.dflt_value !== c.dflt_value || h.pk !== c.pk) {
        throw new StaleCopy(`${table}.${c.name} changed`);
      }
    }
    if (have.size) throw new StaleCopy(`${table}.${[...have.keys()].join(", ")} no longer in schema.sql`);
  }
};

const insertAll = (db, table, rows) => {
  if (rows.length === 0) return;
  const cols = Object.keys(rows[0]);
  const have = new Set(columns(db, table).map((c) => c.name));
  const extra = cols.filter((c) => c !== "rowid" && !have.has(c));
  if (extra.length) throw new Error(`D1 has ${table}.${extra.join(", ")}: update the checkout's schema.sql`);
  const insert = db.prepare(`INSERT INTO ${table} (${cols.map((c) => `"${c}"`).join(",")}) ` +
    `VALUES (${cols.map(() => "?").join(",")})`);
  for (const row of rows) insert.run(...cols.map((c) => row[c]));
};

// query(sql, params) runs one statement in D1 and resolves to its rows; schema
// and views are the text of schema.sql and views.sql. Resolves to the number of
// reports added.
export async function update(db, query, { schema, views }) {
  const want = new DatabaseSync(":memory:");
  want.exec(schema);
  db.exec("BEGIN");
  try {
    db.exec(schema);
    addColumns(db, want);

    let added = 0;
    let last = db.prepare("SELECT coalesce(max(rowid), 0) AS n FROM reports").get().n;
    for (;;) {
      const rows = await query(
        `SELECT rowid AS rowid, * FROM reports WHERE rowid > ? ORDER BY rowid LIMIT ${PAGE}`, [last]);
      insertAll(db, "reports", rows);
      added += rows.length;
      if (rows.length < PAGE) break;
      last = rows.at(-1).rowid;
    }

    db.exec("DELETE FROM releases");
    insertAll(db, "releases", await query("SELECT * FROM releases", []));

    db.exec(views);
    db.exec(`PRAGMA user_version = ${COPY_FORMAT}`);
    db.exec("COMMIT");
    return added;
  } catch (e) {
    db.exec("ROLLBACK");
    throw e;
  }
}
