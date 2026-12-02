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

function historicalDispositions() {
  const {cards} = JSON.parse(readFileSync(new URL('./historical-dispositions.json', import.meta.url), 'utf8'))
  if (!Array.isArray(cards) || cards.length !== 8) throw new Error('Expected eight historical board dispositions')
  const escape = value => String(value).replaceAll('&', '&amp;').replaceAll('<', '&lt;')
    .replaceAll('>', '&gt;').replaceAll('"', '&quot;').replaceAll("'", '&#39;')
  const item = (card, view) => `<li id="historical-${view}-card-${card.card}"><strong>#${card.card} · ${escape(card.disposition)}</strong>: ${escape(card.summary)}</li>`
  const known = cards.filter(card => card.card === 50)
  const other = cards.filter(card => card.card !== 50)
  return {
    changelog: cards.map(card => item(card, 'changelog')).join('\n'),
    knownLimitations: known.map(card => item(card, 'checklist')).join('\n'),
    otherDispositions: other.map(card => item(card, 'checklist')).join('\n')
  }
}

export default {
  publicDir: false,
  base: './',
  plugins: [{
    name: 'plan5-receipt-ledger',
    transformIndexHtml(html) {
      let output = html.includes('<!-- PLAN5_RECEIPTS -->')
        ? html.replace('<!-- PLAN5_RECEIPTS -->', receiptTable()) : html
      const historical = historicalDispositions()
      const changelogAnchor = '<div class="sectionTitle"><h2>Changelog</h2><a href="./Changelog.md" download>Download changelog ↓</a></div>'
      const checklistAnchor = '<p id="scope"></p>'
      if (!output.includes(changelogAnchor) || !output.includes(checklistAnchor)) return output
      const changelog = `<section aria-labelledby="historical-changelog-title"><h3 id="historical-changelog-title">Historical board dispositions</h3><p>Administrative, ownership and investigation outcomes only. These entries are not driver capabilities, implementation results, or accepted patches.</p><ul id="historical-changelog">${historical.changelog}</ul></section>`
      const checklist = `<section aria-labelledby="historical-dispositions-title"><h3 id="historical-dispositions-title">Historical dispositions (outside the API capability matrix)</h3><p>These board outcomes do not assert implemented driver capabilities or accepted patches.</p><h4>Known limitations</h4><ul id="historical-known-limitations">${historical.knownLimitations}</ul><h4>Other historical dispositions</h4><ul id="historical-dispositions">${historical.otherDispositions}</ul></section>`
      output = output.replace(changelogAnchor, `${changelogAnchor}${changelog}`)
      output = output.replace(checklistAnchor, `${checklistAnchor}${checklist}`)
      return output
    }
  }],
  build: { rollupOptions: { input: { matrix: 'index.html', evidence: 'evidence.html' } } }
}
