import express from 'express'
import { spawn } from 'node:child_process'
import { createInterface } from 'node:readline'
import { basename, resolve } from 'node:path'
import { fileURLToPath } from 'node:url'
import { existsSync, statSync } from 'node:fs'
import { seed, workload } from './demo.mjs'

const root = fileURLToPath(new URL('../', import.meta.url))
const demo = !process.argv[2]
const database = resolve(process.argv[2] || root + 'build/storefront.db')
const frames = Number(process.env.MINIDB_FRAMES || 64)
const port = Number(process.env.PORT || 3000)
if (!Number.isInteger(frames) || frames < 1 || frames > 4096) throw Error('Use 1 to 4096 frames')
const fresh = !existsSync(database)
const engine = spawn(root + 'build/web/minidb_web', [database, String(frames)], {
  stdio: ['pipe', 'pipe', 'inherit'],
})
const lines = createInterface({ input: engine.stdout, crlfDelay: Infinity })[Symbol.asyncIterator]()
let stopped = false
engine.on('exit', () => {
  stopped = true
})
engine.stdin.on('error', () => {
  stopped = true
})

async function send(sql = '') {
  if (stopped) throw Error('Engine stopped. Restart the server to recover.')
  engine.stdin.write(Buffer.byteLength(sql) + '\n' + sql)
  const { value, done } = await lines.next()
  if (done) throw Error('MiniDB disconnected. Check the server log.')
  const result = JSON.parse(value)
  if (result.fatal) stopped = true
  return result
}

if (demo && fresh) {
  await seed(async (sql) => {
    const result = await send(sql)
    if (result.error) throw Error(result.error)
  })
}

async function catalog() {
  const result = await send()
  if (result.error) throw Error(result.error)
  return result.tables
}

let tables = await catalog()
let owner = null
let expiry
const history = []
const totals = { hits: 0, misses: 0, reads: 0, queries: 0, successes: 0, ms: 0 }
let lastFrames = Array(frames).fill(null)
let snapshotId = null
let pages = statSync(database).size / 4096

// One engine session owns the file. Keep requests and replies paired, even
// when multiple tabs submit work or a browser disconnects mid-request.
let queue = Promise.resolve()
function enqueue(action) {
  const pending = queue.then(action)
  queue = pending.catch(() => {})
  return pending
}

async function execute(sql, client, source = 'editor') {
  if (owner && owner !== client)
    throw Object.assign(Error('Another tab owns an open transaction.'), { status: 409 })
  const previous = owner
  const result = await send(sql)
  const { rows, columns, frames: snapshot, active, ...stats } = result
  owner = active ? client : null
  clearTimeout(expiry)
  if (owner) {
    const timer = setTimeout(() => {
      enqueue(async () => {
        if (timer === expiry && owner === client) await execute('ROLLBACK', client, 'timeout')
      }).catch(console.error)
    }, 300000)
    expiry = timer
  }
  const id = ++totals.queries
  const entry = { id, sql, source, time: Date.now(), ...stats }
  history.unshift(entry)
  if (history.length > 200) history.pop()
  if (snapshot) {
    totals.successes++
    totals.ms += stats.ms
    for (const key of ['hits', 'misses', 'reads']) totals[key] += stats[key]
    lastFrames = snapshot
    snapshotId = id
    pages = stats.pages
  }
  if (!stopped && (/^create\b/i.test(sql) || (previous && !owner))) {
    tables = await catalog()
    if (!owner) pages = statSync(database).size / 4096
  }
  return { entry, rows, columns }
}

async function runDemo() {
  for (const sql of workload()) {
    const { entry } = await execute(sql, 'demo', 'demo')
    if (entry.error) throw Error(entry.error)
  }
}
const hasDemo =
  demo && ['customers', 'products', 'orders'].every((name) => tables.some((t) => t.name === name))
if (hasDemo) await runDemo()

function state(client) {
  return {
    database: basename(database),
    demo: hasDemo,
    tables,
    pages,
    history,
    totals,
    frames: lastFrames,
    snapshotId,
    transaction: !owner ? 'idle' : owner === client ? 'active' : 'busy',
    stopped,
  }
}

const app = express()
app.disable('x-powered-by')
app.use((req, res, next) => {
  const host = req.get('host')
  if (!/^(localhost|127\.0\.0\.1):\d+$/.test(host)) return res.sendStatus(403)
  res.set(
    'Content-Security-Policy',
    "default-src 'self'; style-src 'self' 'unsafe-inline'; frame-ancestors 'none'; object-src 'none'",
  )
  res.set('X-Content-Type-Options', 'nosniff')
  next()
})
app.use('/icons', express.static(root + 'node_modules/lucide-static/icons'))
app.get('/inter.woff2', (_, res) =>
  res.sendFile(root + 'node_modules/@fontsource-variable/inter/files/inter-latin-wght-normal.woff2'),
)
app.use(express.static(root + 'web/public'))
app.get('/api/health', (req, res) => {
  res.set('Cache-Control', 'no-store')
  res.status(stopped ? 503 : 200).json({
    status: stopped ? 'disconnected' : 'connected',
    engine: 'MiniDB',
    database: basename(database),
    frames,
    tables: tables.length,
    metrics: '/api/state',
  })
})
app.use(
  '/api',
  (req, res, next) => {
    res.set('Cache-Control', 'no-store')
    const origin = req.get('origin')
    req.clientId = req.get('X-MiniDB-Client')
    if (req.method === 'GET' && req.get('sec-fetch-mode') === 'navigate' && !req.clientId) {
      req.clientId = 'readonly'
    }
    if ((origin && origin !== 'http://' + req.get('host')) || !/^[\w-]{8,80}$/.test(req.clientId || '')) {
      return res.status(403).json({ error: 'Local dashboard requests only' })
    }
    next()
  },
  express.json({ limit: '400kb' }),
)
app.get('/api/state', (req, res) => res.json(state(req.clientId)))
app.post('/api/query', async (req, res) => {
  const sql = req.body?.sql
  if (typeof sql !== 'string' || !sql.trim() || Buffer.byteLength(sql) > 65536) {
    return res.status(400).json({ error: 'Enter one statement of up to 64 KiB.' })
  }
  await enqueue(async () => {
    const result = await execute(sql.trim(), req.clientId)
    res.json({ ...result, state: state(req.clientId) })
  })
})
app.post('/api/demo', async (req, res) => {
  if (!hasDemo) return res.sendStatus(404)
  await enqueue(async () => {
    if (owner) return res.status(409).json({ error: 'Finish the transaction first.' })
    await runDemo()
    res.json(state(req.clientId))
  })
})
app.use((error, req, res, next) => {
  res.status(error.status || 500).json({ error: error.message })
})

const server = app.listen(port, '127.0.0.1', (error) => {
  if (error) throw error
  console.log('MiniDB Studio http://127.0.0.1:' + server.address().port + '  ' + database)
})
function close() {
  server.close(() => engine.stdin.end())
}
process.once('SIGTERM', close)
process.once('SIGINT', close)
