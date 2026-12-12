// These statements run only for the dedicated storefront demo.
export async function seed(send) {
  const names = ['Mira Shah', 'Leo Martin', 'Asha Rao', 'Jon Bell', 'Zoe Lin', 'Sam Patel']
  const cities = ['Mumbai', 'Berlin', 'London', 'Pune', 'Toronto', 'Austin', 'Osaka']
  const statuses = ['Shipped', 'Delivered', 'Processing', 'Pending']
  const products = ['Headphones', 'Notebook', 'Desk lamp', 'Keyboard', 'Travel bag', 'Speaker']
  await send('BEGIN')
  await send(
    'CREATE TABLE customers (id INT32, name VARCHAR, city VARCHAR, email VARCHAR, UNIQUE INDEX customers_pk (id))',
  )
  await send(
    'CREATE TABLE orders (id INT32, customer_id INT32, total FLOAT32, status VARCHAR, ordered_at VARCHAR, UNIQUE INDEX orders_pk (id))',
  )
  await send(
    'CREATE TABLE products (id INT32, name VARCHAR, price FLOAT32, stock INT32, UNIQUE INDEX products_pk (id))',
  )
  await send(
    'CREATE TABLE payments (id INT32, order_id INT32, method VARCHAR, UNIQUE INDEX payments_pk (id))',
  )
  await send('CREATE TABLE suppliers (id INT32, name VARCHAR, city VARCHAR)')
  for (let i = 1; i <= 2048; i++) {
    const id = ((i * 977) % 2048) + 1
    const name = names[id % names.length]
    const city = cities[id % cities.length]
    const email = name.split(' ')[0].toLowerCase() + id + '@example.com'
    await send(`INSERT INTO customers VALUES (${id}, '${name}', '${city}', '${email}')`)
    const date = '2026-03-' + String(1 + (id % 28)).padStart(2, '0')
    await send(
      `INSERT INTO orders VALUES (${id}, ${((id * 17) % 2048) + 1}, ${10 + (id % 380)}.5, '${statuses[id % 4]}', '${date}')`,
    )
    if (i <= 256) {
      await send(
        `INSERT INTO products VALUES (${i}, '${products[i % 6]} ${i}', ${10 + i}.0, ${(i * 37) % 80})`,
      )
      await send(`INSERT INTO payments VALUES (${i}, ${i}, '${i % 2 ? 'Card' : 'Transfer'}')`)
    }
    if (i <= 12) await send(`INSERT INTO suppliers VALUES (${i}, 'Supply Co. ${i}', '${city}')`)
  }
  await send('COMMIT')
}

export function workload() {
  const sizes = [
    28, 42, 39, 55, 47, 32, 36, 61, 77, 63, 51, 58, 44, 40, 55, 64, 60, 72, 96, 85, 66, 71, 55, 42, 45, 74,
    80, 69, 53, 47, 62, 83, 91, 78, 69, 54, 57, 72, 88, 82,
  ]
  const productQueries = new Set([1, 2, 5, 9, 10, 13, 16, 20, 25, 26, 30, 34, 37])
  const paymentQueries = new Set([6, 11, 21, 28, 35])
  return sizes.map((size, i) => {
    if (productQueries.has(i)) return `SELECT name, price FROM products WHERE id <= ${size};`
    if (paymentQueries.has(i)) return `SELECT order_id, method FROM payments WHERE id < ${size};`
    if (i % 2 === 0) return `SELECT id, total, status FROM orders WHERE id <= ${size};`
    return `SELECT * FROM customers WHERE id >= ${2049 - size};`
  })
}
