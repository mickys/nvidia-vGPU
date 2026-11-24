import { readFileSync } from 'node:fs'

function escapeHtml(text) {
  return text.replaceAll('&', '&amp;').replaceAll('<', '&lt;').replaceAll('>', '&gt;')
}

function receiptTable() {
  const ledger = readFileSync(new URL('../notes/plan5-g01-native-receipt-ledger.md', import.meta.url), 'utf8')
  const lines = ledger.split('\n').filter(line => /^\| G01-N\d+ \|/.test(line))
  if (!lines.length) throw new Error('No PLAN5 receipts found in the integrated ledger')
  const rows = lines.map(line => {
    const [id, ...fields] = line.slice(1, -1).split('|').map(value => value.trim())
    if (fields.length !== 5) throw new Error('Unexpected receipt fields in ' + id)
    const cells = fields.map(value => {
      const text = escapeHtml(value)
        .replace(/\[([^\]]+)\]\(([^)]+)\)/g, '$1 ($2)')
        .replace(/`([^`]+)`/g, '<code>$1</code>')
      return '<td>' + text + '</td>'
    })
    return '<tr id="' + id + '"><th scope="row"><a href="#' + id + '">' + id + '</a></th>' + cells.join('') + '</tr>'
  })
  return rows.join('\n')
}

export default {
  publicDir: false,
  base: './',
  plugins: [{
    name: 'plan5-receipt-ledger',
    transformIndexHtml(html) {
      return html.includes('<!-- PLAN5_RECEIPTS -->')
        ? html.replace('<!-- PLAN5_RECEIPTS -->', receiptTable()) : html
    }
  }],
  build: { rollupOptions: { input: { matrix: 'index.html', evidence: 'evidence.html' } } }
}
