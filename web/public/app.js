import { drawCharts } from './charts.js'

const $ = (selector) => document.querySelector(selector)
const main = $('main')
const dialog = $('dialog')
const client = crypto.randomUUID()
const pages = {
  overview: ['Overview', 'layout-dashboard'],
  editor: ['SQL Editor', 'square-terminal'],
  tables: ['Tables', 'table-2'],
  indexes: ['Indexes', 'list-tree'],
  buffer: ['Buffer Pool', 'memory-stick'],
  history: ['Query History', 'history'],
  storage: ['Storage', 'hard-drive'],
}
let state
let draft = ''
let lastResult
let tableName
let tab = 'schema'
let tableResult
let offset = 0
let range = 40
let search = ''
let running = false
let online = false
let refreshId = 0
let toastTimer
const format = (n) => n.toLocaleString('en-US')
const escape = (value) =>
  String(value)
    .replaceAll('&', '&amp;')
    .replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;')
    .replaceAll('"', '&quot;')
    .replaceAll("'", '&#39;')
const icon = (name) => `<i class="ico" aria-hidden="true" style="--icon:url('/icons/${name}.svg')"></i>`
const button = (action, label, glyph, style = 'btn') =>
  `<button type="button" class="${style}" data-action="${action}">${glyph ? icon(glyph) : ''}${label}</button>`
const tool = (action, glyph, title) =>
  `<button class="icon-btn" data-action="${action}" aria-label="${title}" title="${title}">${icon(glyph)}</button>`
const heading = (title, subtitle, controls = '') =>
  `<div class="heading"><div><h1>${escape(title)}</h1><p>${subtitle}</p></div><div class="actions">${controls}</div></div>`
const panelTitle = (name, controls = '') => `<div class="title"><h2>${name}</h2>${controls}</div>`
const empty = (text, controls = '') => `<div class="empty">${text}${controls}</div>`
const details = (pairs) =>
  `<div class="details">${pairs
    .map(([name, value]) => `<div><span class="hint">${name}</span><b>${escape(value)}</b></div>`)
    .join('')}</div>`
const key = (name, color) => `<span class="key"><i style="--color:var(--${color})"></i>${name}</span>`
const route = () => (Object.hasOwn(pages, location.hash.slice(1)) ? location.hash.slice(1) : 'overview')
const indexed = () => state.tables.filter((t) => t.index)
const selected = () => state.tables.find((t) => t.name === tableName)
const connected = () => online && !state?.stopped
const isDark = () => document.documentElement.classList.contains('dark')
const demoBtn = () => (state.demo ? button('demo', 'Run workload', 'play') : '')
const editorBtn = () => button('editor', 'SQL Editor', 'square-terminal', 'btn primary')
const addTable = () => button('create', 'Create table', 'plus', 'btn primary')
const syntax = (sql) =>
  escape(sql).replace(
    /\b(SELECT|WHERE|FROM|UPDATE|CREATE|TABLE|SET|DELETE|INSERT|INTO|VALUES|BEGIN|COMMIT|ROLLBACK)\b/gi,
    '<span class="kw">$1</span>',
  )
const duration = (ms) => (ms == null ? '—' : (ms < 0.01 ? '<0.01' : ms.toFixed(2)) + ' ms')
const status = (entry) =>
  entry.error
    ? `<span class="status error">${icon('circle-x')}Failed</span>`
    : `<span class="status">${icon('circle-check')}Success</span>`
const time = (stamp) => new Date(stamp).toLocaleTimeString('en-GB')
const size = (bytes) =>
  bytes >= 1048576 ? (bytes / 1048576).toFixed(2) + ' MB' : format(bytes / 1024) + ' KB'

function notify(message) {
  clearTimeout(toastTimer)
  $('#toast').textContent = message
  toastTimer = setTimeout(() => {
    $('#toast').textContent = ''
  }, 4000)
}

function modal(title, body) {
  dialog.innerHTML = panelTitle(title, tool('close', 'x', 'Close')) + `<div class="pad stack">${body}</div>`
  dialog.showModal()
}

async function request(path, body) {
  const response = await fetch('/api/' + path, {
    method: body ? 'POST' : 'GET',
    headers: { 'X-MiniDB-Client': client, 'Content-Type': 'application/json' },
    body: body ? JSON.stringify(body) : undefined,
  })
  const data = await response.json()
  if (!response.ok) throw Error(data.error || 'Request failed')
  return data
}

function navigation() {
  const counts = { tables: state.tables.length, indexes: indexed().length }
  const item = (id) => `<a href="#${id}" class="nav-item ${route() === id ? 'active' : ''}">
    ${icon(pages[id][1])}${pages[id][0]}${id in counts ? `<span class="nav-count">${counts[id]}</span>` : ''}</a>`
  $('#nav').innerHTML =
    `<div class="nav-heading">Workspace</div>${['overview', 'editor', 'tables', 'indexes'].map(item).join('')}
    <div class="nav-heading">Monitoring</div>${['buffer', 'history', 'storage'].map(item).join('')}`
  $('#tools').innerHTML =
    button('reference', 'SQL Reference', 'book-open', 'nav-item') +
    button('settings', 'Settings', 'settings', 'nav-item')
  $('#connection').innerHTML = `<div class="row"><div class="tile">${icon('server')}</div>
    <div>MiniDB Engine<small>Local · C++20</small></div></div>`
  $('#bar').innerHTML =
    `<div class="row">${tool('menu', 'panel-left', 'Toggle navigation')}<span class="separator"></span>
    <button class="database row" data-action="database">${icon('database')}<span>${escape(state.database)}</span>${icon('chevron-down')}</button></div>
    <div class="row"><span class="connected ${connected() ? '' : 'off'}"><i class="dot"></i>${connected() ? 'Connected' : 'Disconnected'}</span>
    <span class="separator"></span>${tool('refresh', 'refresh-cw', 'Refresh metrics')}
    ${tool('theme', isDark() ? 'sun' : 'moon', 'Toggle color theme')}</div>`
}

function metrics() {
  const { hits, misses, ms, successes } = state.totals
  const rate = hits + misses ? ((100 * hits) / (hits + misses)).toFixed(1) + '%' : '—'
  const stats = [
    ['Buffer hit rate', rate, 'gauge', 'green', 'rate'],
    ['Buffer hits', format(hits), 'zap', 'blue', 'hits'],
    ['Buffer misses', format(misses), 'circle-dashed', 'orange', 'misses'],
    ['Avg. latency', successes ? (ms / successes).toFixed(2) + ' ms' : '—', 'timer', 'purple', 'ms'],
  ]
  return `<div class="grid cards">${stats
    .map(
      ([name, value, glyph, color, id]) =>
        `<section class="panel metric" style="--color:var(--${color})">
      <div class="metric-label"><span class="marker">${icon(glyph)}</span>${name}</div>
      <div class="metric-bottom"><b class="number">${value}</b><canvas aria-hidden="true" class="spark" data-key="${id}" data-color="${color}"></canvas></div>
    </section>`,
    )
    .join('')}</div>`
}

function chartPanel() {
  const choices = [10, 20, 40, 100, 200]
    .map((n) => `<option value="${n}" ${n === range ? 'selected' : ''}>Last ${n} queries</option>`)
    .join('')
  return `<section class="panel pad">
    ${panelTitle('Buffer activity', `<select id="range" aria-label="Query range">${choices}</select>`)}
    <div class="row legend">${key('Hits', 'green') + key('Misses', 'orange')}</div>
    ${
      state.history.some((e) => !e.error)
        ? `<div class="plot"><canvas id="chart" aria-label="Buffer hits and misses by query number"></canvas><div class="tooltip"></div></div>`
        : empty('Run a query to see buffer activity.', editorBtn())
    }
    </section>`
}

function poolPanel(full = false) {
  const frames = state.frames
  const used = frames.filter(Boolean).length
  const dirty = frames.filter((f) => f?.dirty).length
  const count = frames.length
  const percentage = (100 * used) / count
  const cols = Math.min(count, full && innerWidth > 850 ? 32 : 16)
  const cells = frames
    .map(
      (
        frame,
        i,
      ) => `<button class="frame ${!frame ? 'free' : frame.dirty ? 'dirty' : 'clean'}" data-action="frame" data-id="${i}"
    title="Frame ${i} · ${frame ? 'Page ' + frame.id + (frame.dirty ? ' · Dirty' : ' · Clean') : 'Free'}"></button>`,
    )
    .join('')
  const group = (name, color, n) =>
    `<div class="row"><span class="key"><i class="${color}"></i>${name}</span><b>${format(n)}</b></div>`
  return `<section class="panel pad pool">
    ${panelTitle(
      'Buffer pool',
      full
        ? `<span class="hint">${state.snapshotId ? 'Snapshot · Query #' + state.snapshotId : 'No queries yet'}</span>`
        : '<a href="#buffer" class="icon-btn" title="Inspect buffer pool">' + icon('arrow-up-right') + '</a>',
    )}
    <div class="row usage"><b class="number">${used}</b><span class="muted">/ ${count} frames</span><b>${percentage.toFixed(1)}%</b></div>
    <div class="frames" style="--cols:${cols};${full ? 'max-height:380px' : ''}">${cells}</div>
    <div class="pool-footer">${group('Clean', 'clean', used - dirty) + group('Dirty', 'dirty', dirty) + group('Free', 'free', count - used)}</div>
    </section>`
}

function pager(length) {
  return `<div class="pager"><span>${length ? offset + 1 : 0}–${Math.min(offset + 20, length)} of ${format(length)}</span>
    <div class="row"><button class="icon-btn" data-action="prev" title="Previous page" ${offset ? '' : 'disabled'}>${icon('chevron-left')}</button>
    <button class="icon-btn" data-action="next" title="Next page" ${offset + 20 < length ? '' : 'disabled'}>${icon('chevron-right')}</button></div></div>`
}

function historyTable(preview = false) {
  const records = state.history.filter((e) => preview || e.sql.toLowerCase().includes(search.toLowerCase()))
  const entries = preview ? records.slice(0, 5) : records.slice(offset, offset + 20)
  if (!entries.length)
    return empty(search && !preview ? 'No matching queries.' : 'Your queries will appear here.')
  const rows = entries
    .map(
      (e) => `<tr data-id="${e.id}" data-action="inspect" tabindex="0">
    <td class="query-cell"><code>${syntax(e.sql)}</code></td><td>${status(e)}</td>
    <td>${escape(duration(e.ms))}</td><td>${e.count == null ? '—' : format(e.count)}</td>
    <td class="muted">${time(e.time)}</td><td class="muted">${icon('chevron-right')}</td></tr>`,
    )
    .join('')
  return `<div class="scroll"><table class="${preview ? 'preview' : ''}"><thead><tr><th>Query</th><th>Status</th><th>Duration</th><th>Rows</th><th>Time</th><th></th></tr></thead>
    <tbody>${rows}</tbody></table></div>${preview ? '' : pager(records.length)}`
}

function overview() {
  return (
    heading('Overview', 'Database performance and activity', demoBtn() + editorBtn()) +
    metrics() +
    `<div class="grid charts">${chartPanel()}${poolPanel()}</div>
    <section class="panel">${panelTitle('Recent queries', '<a class="link" href="#history">View all ' + icon('arrow-right') + '</a>')}
    ${historyTable(true)}</section>`
  )
}

function resultPanel(result) {
  if (!result)
    return `<section class="panel">${panelTitle('Results') + empty('Run a statement to view results.')}</section>`
  const { entry, rows, columns } = result
  if (entry.error) return `<div class="alert error">${escape(entry.error)}</div>`
  const info = `<span class="hint">${format(entry.count)} ${entry.count === 1 ? 'row' : 'rows'} · ${escape(duration(entry.ms))} · ${entry.hits} hits · ${entry.misses} misses</span>`
  if (!rows) return `<section class="panel">${panelTitle('Statement succeeded', info)}</section>`
  const body = rows
    .slice(offset, offset + 20)
    .map((row) => `<tr>${row.map((value) => `<td>${escape(value)}</td>`).join('')}</tr>`)
    .join('')
  return `<section class="panel">${panelTitle('Results', info)}
    ${entry.count > rows.length ? '<div class="alert">Showing the first 10,000 rows. Use WHERE to narrow results.</div>' : ''}
    <div class="scroll"><table><thead><tr>${columns.map((c) => `<th>${escape(c)}</th>`).join('')}</tr></thead>
    <tbody>${body}</tbody></table></div>${rows.length ? pager(rows.length) : empty('No rows matched.')}</section>`
}

function editor() {
  const active = state.transaction === 'active'
  const controls = active
    ? button('rollback', 'Rollback', 'undo-2') + button('commit', 'Commit', 'check', 'btn primary')
    : button('begin', 'Begin transaction', 'git-branch')
  return (
    heading('SQL Editor', 'Run one statement at a time against ' + escape(state.database), controls) +
    `<div class="grid split"><div class="stack"><section class="panel">
    ${panelTitle('Query', tool('clear', 'eraser', 'Clear editor'))}
    <textarea id="sql" rows="7" spellcheck="false" aria-label="SQL statement" placeholder="Enter a SQL statement…">${escape(draft)}</textarea>
    <div class="row between editor-actions"><span class="hint">${active ? 'Transaction open' : 'Autocommit'} · Ctrl / ⌘ + Enter</span>
    ${button('execute', 'Run query', 'play', 'btn primary')}</div></section>${resultPanel(lastResult)}</div>
    <section class="panel">${panelTitle('Schema', tool('create', 'plus', 'Create table'))}
    ${
      state.tables
        .map(
          (t) => `<button data-action="sample" data-table="${t.name}" class="schema">
      <h3>${icon('table-2')} &nbsp;${t.name}</h3>
      ${t.columns.map((c) => `<span class="row">${c.name}<span class="hint">${c.type}</span></span>`).join('')}</button>`,
        )
        .join('') || empty('Create your first table.', addTable())
    }</section></div>`
  )
}

function tables() {
  const t = selected()
  if (!t)
    return (
      heading('Tables', 'Browse the catalog and inspect table data.', addTable()) +
      `<section class="panel">${
        state.tables.length
          ? `<div class="scroll"><table><thead><tr><th>Table</th><th>Columns</th><th>Index</th><th>Heap root</th><th></th></tr></thead>
    <tbody>${state.tables
      .map(
        (table) => `<tr data-action="table" data-table="${table.name}" tabindex="0">
    <td>${icon('table-2')} &nbsp; ${table.name}</td><td>${table.columns.length}</td><td>${table.index?.name || '—'}</td>
    <td>Page ${table.root}</td><td>${icon('chevron-right')}</td></tr>`,
      )
      .join('')}</tbody></table></div>`
          : empty('The catalog is empty.')
      }</section>`
    )
  const schema = `<section class="panel"><div class="scroll"><table><thead><tr><th>Column</th><th>Type</th><th>Unique index</th></tr></thead>
    <tbody>${t.columns.map((c) => `<tr><td>${c.name}</td><td><code>${c.type}</code></td><td>${t.index?.column === c.name ? t.index.name : '—'}</td></tr>`).join('')}</tbody></table></div></section>`
  return (
    heading(
      t.name,
      'Heap root · Page ' + t.root,
      button('all-tables', 'All tables', 'arrow-left') +
        button('insert', 'Insert row', 'plus', 'btn primary'),
    ) +
    `<div class="stack"><div class="tabs"><button data-action="schema" class="${tab === 'schema' ? 'chosen' : ''}">Schema</button>
      <button data-action="data" class="${tab === 'data' ? 'chosen' : ''}">Data</button>
      ${tab === 'data' ? tool('data', 'refresh-cw', 'Reload rows') : ''}</div>
      ${tab === 'schema' ? schema : resultPanel(tableResult)}</div>`
  )
}

function indexes() {
  return (
    heading('Indexes', 'Unique INT32 B+ trees declared at table creation.', addTable()) +
    `<section class="panel">${
      indexed().length
        ? `<div class="scroll"><table><thead><tr><th>Index</th><th>Table</th><th>Column</th><th>Metadata page</th><th></th></tr></thead>
    <tbody>${indexed()
      .map(
        (
          t,
        ) => `<tr data-action="index" data-table="${t.name}" tabindex="0"><td>${icon('list-tree')} &nbsp; ${t.index.name}</td>
      <td>${t.name}</td><td>${t.index.column}</td><td>${t.index.page}</td><td class="link">Query index ${icon('arrow-right')}</td></tr>`,
      )
      .join('')}</tbody></table></div>`
        : empty('No indexes. Select a unique INT32 column when creating a table.')
    }</section>`
  )
}

function content() {
  switch (route()) {
    case 'overview':
      return overview()
    case 'editor':
      return editor()
    case 'tables':
      return tables()
    case 'indexes':
      return indexes()
    case 'history':
      return (
        heading('Query History', 'The latest 200 statements from this server session.', editorBtn()) +
        `<section class="panel">${panelTitle('Queries', '<input id="search" type="search" aria-label="Search SQL" placeholder="Search SQL…" value="' + escape(search) + '">')}
      <div id="history">${historyTable()}</div></section>`
      )
    case 'buffer':
      return (
        heading(
          'Buffer Pool',
          'Frames at the end of the latest successful statement, before transaction cleanup.',
          demoBtn() + editorBtn(),
        ) +
        metrics() +
        `<div class="stack"><div class="panel pad">${details([
          ['Disk reads', format(state.totals.reads)],
          ['Buffer requests', format(state.totals.hits + state.totals.misses)],
          ['Capacity', size(state.frames.length * 4096)],
          ['Page size', '4 KB'],
        ])}</div>${poolPanel(true)}${chartPanel()}</div>`
      )
    case 'storage':
      return (
        heading('Storage', 'Page allocation and file details for the current database.') +
        `<div class="panel stack pad">${details([
          ['Database', state.database],
          ['Allocated pages', format(state.pages)],
          ['Page size', '4 KB'],
          ['Allocated size', size(state.pages * 4096)],
          ['Disk reads', format(state.totals.reads)],
          ['Queries', format(state.totals.queries)],
          ['Tables', state.tables.length],
          ['Indexes', indexed().length],
          ['Buffer capacity', size(state.frames.length * 4096)],
          ['Transaction', state.transaction],
        ])}
        <p>Page counts include staged allocations in an open transaction. Writes use a redo log and checkpoint on commit.</p></div>`
      )
  }
}

function render() {
  if (!state) return
  navigation()
  document.title = pages[route()][0] + ' · MiniDB'
  let alert = ''
  if (!connected())
    alert = '<div class="alert error">Engine unavailable. Reconnect or restart the server for recovery.</div>'
  else if (state.transaction === 'busy')
    alert = '<div class="alert">Another tab has an open transaction. Wait for it to finish.</div>'
  else if (state.transaction === 'active')
    alert = `<div class="alert row between">Transaction open · rolls back after 5 minutes idle ${route() === 'editor' ? '' : '<a class="link" href="#editor">SQL Editor</a>'}</div>`
  main.innerHTML = alert + content()
  drawCharts(state.history)
}

async function refresh(force = false) {
  if (running) return
  const seq = ++refreshId
  try {
    const next = await request('state')
    if (seq !== refreshId) return
    const changed =
      !online ||
      next.history[0]?.time !== state?.history[0]?.time ||
      next.stopped !== state?.stopped ||
      next.transaction !== state?.transaction
    online = true
    state = next
    if (changed || force) {
      if (changed && tab === 'data') tab = 'schema'
      render()
    }
    if (force) notify('Dashboard refreshed')
  } catch (error) {
    if (seq !== refreshId) return
    if (online) {
      online = false
      render()
    }
    if (!state)
      main.innerHTML = empty('Could not connect to MiniDB.', button('refresh', 'Retry', 'refresh-cw'))
    if (force) notify(error.message)
  }
}

async function submit(sql, target = 'editor') {
  if (running) return
  running = true
  main.setAttribute('aria-busy', 'true')
  refreshId++
  const page = route()
  try {
    if (target === 'demo') {
      state = await request('demo', {})
      notify('Completed 40 demo queries')
    } else {
      const { state: next, ...result } = await request('query', { sql })
      state = next
      const error = result.entry.error
      offset = 0
      if (target === 'editor') {
        lastResult = result
      } else if (error) {
        tab = 'schema'
        if (dialog.open) {
          $('#form-error').textContent = error
        } else notify(error)
      } else if (page === route()) {
        if (target === 'data') {
          tab = 'data'
          tableResult = result
        } else if (target === 'create') {
          dialog.close()
          tab = 'schema'
          tableName = $('#table-name').value
          location.hash = 'tables'
          notify('Created ' + tableName)
        } else if (target === 'insert') {
          dialog.close()
          tab = 'schema'
          notify('Row inserted')
        }
      }
    }
    online = true
    render()
  } catch (error) {
    if ($('#form-error') && dialog.open) $('#form-error').textContent = error.message
    else notify(error.message)
  } finally {
    running = false
    main.removeAttribute('aria-busy')
  }
}

function inspect(id) {
  const entry = state.history.find((e) => e.id === Number(id))
  if (!entry) return
  modal(
    'Query #' + entry.id,
    `<code class="snippet">${syntax(entry.sql)}</code>
    ${entry.error ? '<p class="error">' + escape(entry.error) + '</p>' : ''}
    ${details([
      ['Status', entry.error ? 'Failed' : 'Success'],
      ['Time', time(entry.time)],
      ['Duration', duration(entry.ms)],
      ['Rows', entry.count ?? '—'],
      ['Hits', entry.hits ?? '—'],
      ['Misses', entry.misses ?? '—'],
      ['Disk reads', entry.reads ?? '—'],
      ['Source', entry.source],
    ])}
    <div class="actions">${button('reuse', 'Open in editor', 'square-terminal', 'btn primary')}</div>`,
  )
  $('[data-action="reuse"]').onclick = () => openEditor(entry.sql)
}

function openEditor(sql) {
  dialog.close()
  draft = sql
  lastResult = null
  location.hash = 'editor'
  render()
  $('#sql').focus()
}

function addColumn(name = '', type = 'INT32', unique = false) {
  $('#columns').insertAdjacentHTML(
    'beforeend',
    `<div class="column-fields">
    <input aria-label="Column name" required pattern="[a-zA-Z_][a-zA-Z_0-9]*" maxlength="255" value="${name}" placeholder="Column name">
    <select aria-label="Column type">${['INT32', 'VARCHAR', 'FLOAT32'].map((t) => `<option ${type === t ? 'selected' : ''}>${t}</option>`).join('')}</select>
    <input type="checkbox" aria-label="Unique index" ${unique ? 'checked' : ''} ${type === 'INT32' ? '' : 'disabled'}>
    ${tool('remove-column', 'x', 'Remove column')}</div>`,
  )
}

function createForm() {
  modal(
    'Create table',
    `<form id="create-form" class="stack">
    <label>Table name<input required id="table-name" maxlength="255" pattern="[a-zA-Z_][a-zA-Z_0-9]*" placeholder="e.g. students"></label>
    <div id="columns" class="stack"><div class="column-fields hint"><span>Column</span><span>Type</span><span>Unique</span></div></div>
    <div class="actions">${button('add-column', 'Add column', 'plus', 'link')}</div>
    <label id="index-field">Index name<input id="index-name" placeholder="Defaults to table_column_idx" maxlength="255" pattern="[a-zA-Z_][a-zA-Z_0-9]*"></label>
    <p id="form-error" class="error"></p><button class="btn primary">Create table</button></form>`,
  )
  addColumn('id', 'INT32', true)
  addColumn('name', 'VARCHAR')
  const checkIndex = () => {
    $('#index-field').style.display = $('#columns :checked[type=checkbox]') ? '' : 'none'
    $('#index-name').disabled = !$('#columns :checked[type=checkbox]')
  }
  $('#columns').onchange = (e) => {
    const row = e.target.closest('.column-fields')
    const box = row.querySelector('[type=checkbox]')
    box.disabled = row.querySelector('select').value !== 'INT32'
    if (box.disabled) box.checked = false
    if (box.checked) {
      document.querySelectorAll('#columns [type=checkbox]').forEach((other) => {
        other.checked = box === other
      })
    }
    checkIndex()
  }
  $('#columns').onclick = (e) => {
    const remove = e.target.closest('[data-action=remove-column]')
    if (remove && $('#columns').children.length > 2) remove.closest('.column-fields').remove()
    checkIndex()
  }
  $('#create-form').onsubmit = (e) => {
    e.preventDefault()
    const table = $('#table-name').value
    const fields = []
    let index
    for (const row of $('#columns').querySelectorAll('.column-fields:not(.hint)')) {
      const name = row.querySelector('input').value
      fields.push(name + ' ' + row.querySelector('select').value)
      if (row.querySelector('[type=checkbox]').checked) {
        const keyName = $('#index-name').value || table + '_' + name + '_idx'
        index = 'UNIQUE INDEX ' + keyName + ' (' + name + ')'
      }
    }
    if (index) fields.push(index)
    submit('CREATE TABLE ' + table + ' (' + fields.join(', ') + ');', 'create')
  }
}

function insertForm() {
  const table = selected()
  modal(
    'Insert into ' + table.name,
    `<form id="insert-form" class="stack">${table.columns
      .map(
        (c) =>
          `<label class="wrap">${c.name} · ${c.type}<input ${c.type === 'VARCHAR' ? '' : 'type="number" required step="' + (c.type === 'INT32' ? '1' : 'any') + '"'}></label>`,
      )
      .join('')}
    <p id="form-error" class="error"></p><button class="btn primary">Insert row</button></form>`,
  )
  $('#insert-form').onsubmit = (e) => {
    e.preventDefault()
    const values = [...$('#insert-form').querySelectorAll('input')].map(({ value }, i) => {
      const type = table.columns[i].type
      if (type === 'VARCHAR') return "'" + value.replaceAll("'", "''") + "'"
      const number = String(Number(value))
      return type === 'FLOAT32' && !/[.e]/i.test(number) ? number + '.0' : number
    })
    submit('INSERT INTO ' + table.name + ' VALUES (' + values.join(', ') + ');', 'insert')
  }
}

function settings() {
  modal(
    'Settings',
    `<label>Live refresh<select id="interval">${[0, 2, 5, 10, 30]
      .map(
        (n) =>
          `<option value="${n}" ${interval === n ? 'selected' : ''}>${n ? 'Every ' + n + ' seconds' : 'Manual'}</option>`,
      )
      .join('')}</select></label>
    <label>Appearance<select id="appearance"><option>Light</option><option ${isDark() ? 'selected' : ''}>Dark</option></select></label>
    <p>Buffer capacity is ${state.frames.length} frames. Set MINIDB_FRAMES when starting the server to change it.</p>
    ${button('save', 'Save settings', null, 'btn primary')}`,
  )
}

function reference() {
  modal(
    'SQL Reference',
    `<p>Run one statement at a time. Use INT32, FLOAT32 and VARCHAR. Double a single quote inside a string.</p>
    <code class="snippet">CREATE TABLE books (id INT32, title VARCHAR, UNIQUE INDEX book_id (id));

INSERT INTO books VALUES (1, 'Dune');

SELECT title FROM books WHERE id = 1;

UPDATE books SET title = 'Emma' WHERE id = 1;

DELETE FROM books WHERE id = 1;</code>
    <p>WHERE accepts one comparison using =, !=, &lt;&gt;, &lt;, &gt;, &lt;= or &gt;=. UPDATE and DELETE require WHERE.</p>
    <p>Use BEGIN, COMMIT and ROLLBACK for transactions. Statement errors abort the block. Inactive transactions roll back after five minutes.</p>`,
  )
}

function theme(dark) {
  document.documentElement.classList.toggle('dark', dark)
  localStorage.setItem('minidb-dark', String(dark))
  if (state) render()
}

function handleAction(el) {
  const { action, id, table } = el.dataset
  switch (action) {
    case 'menu':
      document.body.classList.toggle(innerWidth <= 900 ? 'expanded' : 'collapsed')
      drawCharts(state.history)
      break
    case 'editor':
      location.hash = 'editor'
      break
    case 'refresh':
      refresh(true)
      break
    case 'theme':
      theme(!isDark())
      break
    case 'reference':
      reference()
      break
    case 'settings':
      settings()
      break
    case 'save':
      interval = Number($('#interval').value)
      localStorage.setItem('minidb-refresh', String(interval))
      startPolling()
      theme($('#appearance').value === 'Dark')
      dialog.close()
      break
    case 'database':
      modal(
        'Database',
        details([
          ['File', state.database],
          ['Mode', state.demo ? 'Demo workload' : 'Local file'],
          ['Session queries', format(state.totals.queries)],
          ['Buffer frames', state.frames.length],
        ]) +
          '<p>Totals cover successful statements since server startup. Charts plot per-query counts. Frames show the last successful statement before transaction cleanup.</p>' +
          (state.demo ? '<p>Run workload executes 40 read-only queries on the demo database.</p>' : ''),
      )
      break
    case 'close':
      dialog.close()
      break
    case 'frame': {
      const f = state.frames[id]
      modal(
        'Frame ' + id,
        details([
          ['Page', f?.id ?? '—'],
          ['State', !f ? 'Free' : f.dirty ? 'Dirty' : 'Clean'],
          ['Size', '4 KB'],
          ['Snapshot', state.snapshotId ? 'Query #' + state.snapshotId : '—'],
        ]),
      )
      break
    }
    case 'demo':
      submit('', 'demo')
      break
    case 'inspect':
      inspect(id)
      break
    case 'execute':
      submit(draft)
      break
    case 'begin':
    case 'commit':
    case 'rollback':
      submit(action.toUpperCase())
      break
    case 'clear':
      draft = ''
      lastResult = null
      render()
      $('#sql').focus()
      break
    case 'create':
      createForm()
      break
    case 'add-column':
      addColumn()
      break
    case 'insert':
      insertForm()
      break
    case 'all-tables':
      tableName = null
      render()
      break
    case 'schema':
      tab = 'schema'
      render()
      break
    case 'table':
      tableName = table
      tab = 'schema'
      render()
      break
    case 'data':
      submit('SELECT * FROM ' + selected().name + ';', 'data')
      break
    case 'sample':
      openEditor('SELECT * FROM ' + table + ';')
      break
    case 'index': {
      const index = state.tables.find((t) => t.name === table).index
      openEditor('SELECT * FROM ' + table + ' WHERE ' + index.column + ' = 1;')
      break
    }
    case 'next':
    case 'prev':
      offset += action === 'next' ? 20 : -20
      render()
      break
  }
}

document.addEventListener('click', (e) => {
  if (e.target.closest('#tools button')) document.body.classList.remove('expanded')
  if (e.target.closest('nav a, .brand')) {
    document.body.classList.remove('expanded')
    if (e.target.closest('a').hash === '#tables') {
      tableName = null
      render()
    }
  }
  const action = e.target.closest('[data-action]')
  if (action) handleAction(action)
})
document.addEventListener('input', (e) => {
  if (e.target.id === 'sql') draft = e.target.value
  if (e.target.id === 'search') {
    search = e.target.value
    offset = 0
    $('#history').innerHTML = historyTable()
  }
})
document.addEventListener('change', (e) => {
  if (e.target.id === 'range') {
    range = Number(e.target.value)
    drawCharts(state.history)
  }
})
document.addEventListener('keydown', (e) => {
  if (e.key === 'Escape') document.body.classList.remove('expanded')
  if (e.key !== 'Enter') return
  if (e.target.matches('tr[data-action]')) handleAction(e.target)
  if (e.target.id === 'sql' && (e.ctrlKey || e.metaKey)) {
    e.preventDefault()
    submit(draft)
  }
})
window.addEventListener('hashchange', () => {
  offset = 0
  search = ''
  document.body.classList.remove('expanded')
  render()
  window.scrollTo(0, 0)
})
window.addEventListener('resize', () => {
  if (state) drawCharts(state.history)
})
let interval = Number(localStorage.getItem('minidb-refresh') ?? 2)
let poll
function startPolling() {
  clearInterval(poll)
  if (interval > 0)
    poll = setInterval(() => {
      if (!document.hidden) refresh()
    }, interval * 1000)
}
theme(localStorage.getItem('minidb-dark') === 'true')
await refresh()
if (state && !draft) draft = state.tables.length ? 'SELECT * FROM ' + state.tables[0].name + ';' : ''
if (route() === 'editor' && state) render()
document.fonts.ready.then(() => {
  if (state) drawCharts(state.history)
})
startPolling()
