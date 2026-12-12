function chart(canvas, series, labels, hover = -1) {
  const ctx = canvas.getContext('2d')
  const styles = getComputedStyle(document.documentElement)
  const color = (name) => styles.getPropertyValue('--' + name).trim()
  const width = canvas.clientWidth
  const height = canvas.clientHeight
  const scale = window.devicePixelRatio || 1
  canvas.width = width * scale
  canvas.height = height * scale
  ctx.scale(scale, scale)
  const left = labels ? 38 : 2
  const right = width - (labels ? 15 : 2)
  const top = labels ? 12 : 3
  const bottom = height - (labels ? 28 : 2)
  const length = series[0].values.length
  const x = (i) => left + ((right - left) * i) / Math.max(1, length - 1)
  const values = series.flatMap((s) => s.values)
  const minimum = labels ? 0 : Math.min(...values)
  const range = Math.max(...values) - minimum || 1
  const stepSize = 10 ** Math.floor(Math.log10(range / 4))
  const step = Math.max(1, Math.ceil(range / 4 / stepSize) * stepSize)
  const max = labels ? step * 4 : range
  const y = (n) => bottom - ((bottom - top) * (n - minimum)) / max
  if (labels) {
    ctx.fillStyle = color('sub')
    ctx.font = '11px Inter, sans-serif'
    ctx.textAlign = 'right'
    for (let i = 0; i <= 4; i++) {
      const level = y(i * step)
      ctx.fillText((step * i).toLocaleString(), left - 10, level + 4)
      ctx.setLineDash(i ? [4, 4] : [])
      ctx.strokeStyle = color('line')
      ctx.beginPath()
      ctx.moveTo(left, level)
      ctx.lineTo(right, level)
      ctx.stroke()
    }
    ctx.setLineDash([])
    ctx.textAlign = 'center'
    const ticks = Math.min(length, Math.max(2, Math.floor(width / 75)))
    for (let i = 0; i < ticks; i++) {
      const point = Math.round((i * (length - 1)) / Math.max(1, ticks - 1))
      ctx.fillText('#' + labels[point], x(point), height - 4)
    }
  }
  for (const s of series) {
    const line = new Path2D()
    const stroke = color(s.color)
    line.moveTo(x(0), y(s.values[0]))
    for (let i = 1; i < length; i++) {
      const prev = y(s.values[i - 1])
      const next = y(s.values[i])
      const a = x(i - 1)
      const b = x(i)
      const inset = (b - a) * 0.4
      line.bezierCurveTo(a + inset, prev, b - inset, next, b, next)
    }
    ctx.lineJoin = 'round'
    ctx.lineWidth = labels ? 2.5 : 1.8
    ctx.strokeStyle = stroke
    ctx.stroke(line)
    line.lineTo(x(length - 1), bottom)
    line.lineTo(left, bottom)
    line.closePath()
    const fill = ctx.createLinearGradient(0, top, 0, bottom)
    fill.addColorStop(0, stroke + '40')
    fill.addColorStop(1, stroke + '03')
    ctx.fillStyle = fill
    ctx.fill(line)
    if (hover >= 0 || length === 1) {
      const point = Math.max(0, hover)
      ctx.fillStyle = stroke
      ctx.beginPath()
      ctx.arc(x(point), y(s.values[point]), 4, 0, Math.PI * 2)
      ctx.fill()
      ctx.strokeStyle = color('panel')
      ctx.stroke()
    }
  }
}

export function drawCharts(history) {
  const records = history.filter((item) => !item.error).reverse()
  if (!records.length) return
  for (const canvas of document.querySelectorAll('.spark')) {
    const key = canvas.dataset.key
    const values = records
      .slice(-18)
      .map((item) => (key === 'rate' ? (100 * item.hits) / Math.max(1, item.hits + item.misses) : item[key]))
    chart(canvas, [{ color: canvas.dataset.color, values }])
  }
  const canvas = document.querySelector('#chart')
  if (!canvas) return
  const entries = records.slice(-Number(document.querySelector('#range').value))
  const series = [
    { color: 'green', values: entries.map((e) => e.hits) },
    { color: 'orange', values: entries.map((e) => e.misses) },
  ]
  const labels = entries.map((e) => e.id)
  const tip = canvas.nextElementSibling
  chart(canvas, series, labels)
  canvas.onpointermove = (event) => {
    const index = Math.round(((event.offsetX - 38) / (canvas.clientWidth - 53)) * (entries.length - 1))
    if (!entries[index]) return canvas.onpointerleave()
    const { id, hits, misses } = entries[index]
    chart(canvas, series, labels, index)
    tip.innerHTML = 'Query #' + id + '<br>Hits &nbsp; ' + hits + '<br>Misses &nbsp; ' + misses
    tip.style.display = 'block'
    tip.style.left = Math.min(event.offsetX + 14, canvas.clientWidth - tip.offsetWidth) + 'px'
    tip.style.top = '0'
  }
  canvas.onpointerleave = () => {
    chart(canvas, series, labels)
    tip.style.display = 'none'
  }
}
