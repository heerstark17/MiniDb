# MiniDB

MiniDB is an educational, single-writer relational database in C++20. It uses 4 KiB pages, slotted-page heaps, an LRU buffer pool, a persistent catalog, and a B+ tree for unique integer keys. The SQL layer uses only the C++ standard library and the storage engine's existing POSIX platform calls.

## MiniDB Studio

The local dashboard uses Node.js 20+, Express 5, and a persistent C++ worker. Install CMake, a C++20 compiler and Node.js with npm, then run these commands from the repository root.

```sh
npm ci
npm start
```

Open [MiniDB Studio](http://127.0.0.1:3000/) in the browser on the same machine. Express serves the frontend and API on one loopback port. The [health endpoint](http://127.0.0.1:3000/api/health) reports engine connectivity. Open [dashboard state](http://127.0.0.1:3000/api/state) in the browser to inspect the catalog, counters, frame snapshot and recent queries as JSON.

By default the server initializes `build/storefront.db` on first launch and records 40 read-only demo queries on startup. **Run workload** repeats these queries. Demo edits persist in that file. To open or create your own database without seeding it, stop the server and supply a path. For example, the following uses 32 frames on port 3100.

```sh
PORT=3100 MINIDB_FRAMES=32 npm start -- ./practice.db
```

- **SQL Editor** accepts one statement per run. Use Ctrl+Enter or Command+Enter. A tab owns its open transaction until commit, rollback, statement error or five minutes of inactivity. Finish an open transaction before reloading. A fresh page gets a new client ID. Use one server per file and close other MiniDB processes accessing that database first.
- **Tables** can create a table, define an optional unique INT32 index, insert a row, or browse schema and data. The web bridge returns the first 10,000 result rows per statement. Use a predicate to narrow large results. The SQL input limit is 64 KiB.
- **Overview** tracks successful statements since server startup. Hit rate is total hits divided by hits plus misses. Latency measures C++ session execution including transaction work, excluding response serialization and HTTP. The chart plots successful statements in query number order. History retains the latest 200 statements including errors, SQL text and literal values in server memory.
- **Buffer Pool** shows the latest successful statement's frames before cleanup. Autocommit starts a new pool each time. Explicit transactions retain frames between statements. A miss can reload a staged page from memory. Disk reads count calls to DiskManager, which can be served by the OS cache. Refreshing the dashboard reads cached measurements.
- **Storage** shows allocated database pages, including staged allocations during a transaction. The dashboard reads activity from its own session. It assumes one trusted local user.

Run `npm test` to build the worker and run the Express integration test against a temporary database.

## Build and run

```sh
cmake -S . -B build/debug -DCMAKE_BUILD_TYPE=Debug
cmake --build build/debug
ctest --test-dir build/debug --output-on-failure
```

Run `build/debug/minidb_cli DATABASE [BUFFER_FRAMES]` for a terminal session or pipe in a script. The CLI accepts one statement per nonblank line, with an optional trailing semicolon. It opens catalog page 0 in databases it creates. Each statement outside an explicit transaction commits automatically. EOF and `.exit` discard any open transaction. In a script, errors include a line number, processing continues, and the process returns a nonzero status if any statement failed.

```sh
demo_dir=$(mktemp -d)
build/debug/minidb_cli "$demo_dir/demo.db" <<'SQL'
CREATE TABLE students (id INT32, name VARCHAR, score FLOAT32, UNIQUE INDEX students_id (id));
CREATE TABLE rooms (name VARCHAR);
INSERT INTO students VALUES (10, 'Mira', 8.5);
INSERT INTO students VALUES (20, 'O''Brien', 9.0);
INSERT INTO rooms VALUES ('Lab');
UPDATE students SET score = 9.5 WHERE id = 10;
DELETE FROM students WHERE id = 20;
.exit
SQL

build/debug/minidb_cli "$demo_dir/demo.db" <<'SQL'
SELECT name, score FROM students WHERE id >= 10;
SELECT * FROM rooms;
SQL
```

The second process prints tab-separated headers and rows.

```text
name    score
Mira    9.5
name
Lab
```

## SQL subset

```text
CREATE TABLE table (column type [, column type ...] [, UNIQUE INDEX name (column)])
INSERT INTO table VALUES (literal [, literal ...])
SELECT (* | column [, column ...]) FROM table [WHERE predicate]
UPDATE table SET column = literal WHERE predicate
DELETE FROM table WHERE predicate
```

- Types are `INT32`, `VARCHAR`, and `FLOAT32`. An integer literal has digits and an optional sign. A floating-point literal includes a decimal point with digits on both sides, an exponent, or both. Literal types must match the column, so use `3.0` for a `FLOAT32` column.
- Keywords are case-insensitive. Unquoted identifiers are case-sensitive ASCII names of up to 255 bytes, start with a letter or underscore, and allow digits after the first character.
- Single quotes delimit strings. Write a quote within a string as `''`. Backslashes are literal. CLI output escapes tabs, line breaks, carriage returns, NUL bytes, and backslashes inside values.
- A predicate compares one column to a literal with `=`, `!=`, `<>`, `<`, `<=`, `>`, or `>=`. `UPDATE` and `DELETE` require a predicate. The grammar has no joins, aggregates, `NULL`, `ORDER BY`, or standalone `CREATE INDEX`. Each table can declare one unique `INT32` index at creation.

## How a query runs

The tokenizer reads words, punctuation, operators, and literals from the statement text. A recursive-descent parser consumes those tokens to make a typed statement tree. The executor opens the named table and resolves column names to schema positions before evaluating predicates. A scan reads rows in heap page-and-slot order, applies the typed predicate, and copies the requested columns into the result.

For `SELECT`, equality on the indexed column does a B+ tree point lookup. An ordered comparison on that column converts to inclusive B+ tree bounds. The executor fetches rows by RID and preserves heap order. Other queries use the heap scan. The executor materializes rows and result sets in memory, and uses the catalog to maintain heap and index entries for writes.

## Transactions and restart

The CLI and C++ `minidb::sql::Session` support one active transaction. Run this example on the demo database after reopening it.

```sql
BEGIN;
UPDATE students SET score = 7.5 WHERE id = 10;
SELECT score FROM students WHERE id = 10;
ROLLBACK;
SELECT score FROM students WHERE id = 10;
BEGIN;
UPDATE students SET score = 8.0 WHERE id = 10;
COMMIT;
```

The two queries return 7.5 and 9.5. Reopening after the commit returns 8.0. A statement error aborts the entire active block, including earlier successful statements. Subsequent commands run in autocommit mode until another `BEGIN`. An error during commit stops the session. Reopen and check the outcome before retrying.

A session stages changed pages in memory, including new allocations, catalog entries, and B+ tree splits. Commit syncs a redo log before applying database changes, then syncs the database and retires the log. Startup replays a published log before opening the catalog. A corrupt published log stops recovery. Memory use scales with the changed pages, and each writing transaction pays for a full checkpoint. Updates require space on the original page.

Use one process and one session at a time, with exclusive access to a local database file and its reserved `.wal` and `.wal.tmp` sidecars. Use the direct database path and keep the files together. Recovery relies on atomic same-directory rename and reliable file and directory sync. The low-level `execute(Catalog&, ...)` API uses its caller's pool and has no automatic transaction boundary. See the [recovery design](docs/stage-9-transactions.md) for the failure model and WAL format.

## Benchmark

```sh
cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release
cmake --build build/release --target sql_benchmark
build/release/sql_benchmark
```

The benchmark stores 4,096 rows with 96-byte payloads, then replays 100 equality queries and 100 selective range queries with fresh 2-frame and 256-frame pools. Each configuration runs the same pre-parsed SQL statements and must return identical columns and rows. Timing covers execution and result materialization. A fetch is a logical buffer request and a page read is a DiskManager read, which the OS may still serve from its cache.

On x86-64 with GCC 15.2.0 in Release mode, the workload returned 400 rows in every configuration. Wall times are medians of three runs.

| Frames | Access path | Wall time | Buffer fetches | Buffer hits | Page reads |
| ---: | --- | ---: | ---: | ---: | ---: |
| 2 | Scan | 80.28 ms | 22,800 | 1 | 22,799 |
| 2 | Index | 1.32 ms | 2,400 | 601 | 1,799 |
| 256 | Scan | 74.41 ms | 22,800 | 22,688 | 112 |
| 256 | Index | 0.70 ms | 2,400 | 2,304 | 96 |

The larger pool cut scan page reads while leaving the scan's logical work unchanged. The index cut logical fetches for these selective queries. Times depend on the machine, the OS cache, and query selectivity.
