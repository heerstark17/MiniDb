import { test } from 'node:test'
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { once } from 'node:events'
import { mkdtemp, rm } from 'node:fs/promises'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { createInterface } from 'node:readline'

async function start(database) {
  const child = spawn(process.execPath, ['web/server.mjs', database], {
    env: { ...process.env, PORT: '0', MINIDB_FRAMES: '1' },
    stdio: ['ignore', 'pipe', 'inherit'],
  })
  const lines = createInterface({ input: child.stdout })
  for await (const line of lines) {
    const url = line.match(/http:\/\/127\.0\.0\.1:\d+/)?.[0]
    if (!url) continue
    return {
      url,
      async stop() {
        const done = once(child, 'exit')
        child.kill('SIGTERM')
        await done
      },
      async api(endpoint, sql, client = 'test-tab-1', status = 200) {
        const response = await fetch(url + '/api/' + endpoint, {
          method: sql == null ? 'GET' : 'POST',
          headers: { 'Content-Type': 'application/json', 'X-MiniDB-Client': client, Origin: url },
          body: sql == null ? undefined : JSON.stringify({ sql }),
        })
        assert.equal(response.status, status)
        return response.json()
      },
    }
  }
  throw Error('Express failed to start')
}

test('web queries use the real engine, isolate transactions and persist on restart', async (t) => {
  const dir = await mkdtemp(join(tmpdir(), 'minidb-web-'))
  const path = join(dir, 'new.db')
  let app
  t.after(async () => {
    if (app) await app.stop()
    await rm(dir, { recursive: true, force: true })
  })
  app = await start(path)
  const query = (sql) => app.api('query', sql)
  assert.equal((await app.api('health')).tables, 0)
  assert.equal((await fetch(app.url)).status, 200)
  await app.api('query', '', 'test-tab-1', 400)
  await app.api('query', 'BEGIN', '', 403)
  const create = await query('CREATE TABLE demo (id INT32, name VARCHAR, UNIQUE INDEX demo_pk (id))')
  assert.equal(create.state.tables[0].index.name, 'demo_pk')
  assert.equal(create.state.frames.length, 1)
  assert.ok(create.entry.misses > 0)
  await query("INSERT INTO demo VALUES (5, 'O''Brien\n東京')")
  await query('BEGIN')
  await query("UPDATE demo SET name = 'temporary' WHERE id = 5")
  assert.deepEqual((await query('SELECT name FROM demo WHERE id = 5')).rows, [['temporary']])
  await app.api('query', 'COMMIT', 'test-tab-2', 409)
  assert.equal((await app.api('state', null, 'test-tab-2')).transaction, 'busy')
  await query('ROLLBACK')
  await query('BEGIN')
  await query('CREATE TABLE discarded (id INT32)')
  const bad = await query("INSERT INTO demo VALUES (5, 'duplicate')")
  assert.match(bad.entry.error, /duplicate/i)
  assert.equal(bad.state.transaction, 'idle')
  assert.equal(bad.state.tables.length, 1)
  await query('BEGIN')
  await query("INSERT INTO demo VALUES (6, 'saved')")
  await query('COMMIT')
  const snapshot = await app.api('state')
  assert.deepEqual((await app.api('state')).totals, snapshot.totals)
  assert.ok(snapshot.totals.reads > 0)
  assert.ok(snapshot.totals.hits > 0)
  await app.stop()
  app = null
  app = await start(path)
  const result = await query('SELECT * FROM demo WHERE id >= 5')
  assert.deepEqual(result.rows, [
    [5, "O'Brien\n東京"],
    [6, 'saved'],
  ])
  assert.equal(result.state.totals.queries, 1)
})
