import './style.css'
import {prerequisites} from './prerequisites.js'
import receiptIndex from '../notes/plan5-matrix-receipts.json'
import catalogUrl from './catalog.json?url'
const response = await fetch(catalogUrl)
if (!response.ok) throw new Error('Feature inventory could not be loaded')
const catalog = await response.json()
const $ = selector => document.querySelector(selector)
const tabs = Object.keys(catalog)
const completion = new Map(tabs.map(api => {
  const rows = catalog[api].rows
  const passed = rows.filter(row => row[2] === 'Native pass').length
  const percentage = (100 * passed / rows.length).toLocaleString('en-US', {maximumFractionDigits: 2})
  return [api, {percentage, passed, total: rows.length}]
}))
let initialApi = ''
try { initialApi = decodeURIComponent(location.hash.slice(1)) } catch { /* Ignore malformed fragments. */ }
let active = tabs.includes(initialApi) ? initialApi : 'Direct3D 11'
let page = 0
let matches = []
const size = 60
// Keep the exact catalog spelling: case-folded slugs collide in several APIs.
export function rowHash(api, name) {
  return '#row=' + encodeURIComponent(api) + '/' + encodeURIComponent(name)
}
function requestedRow() {
  if (!location.hash.startsWith('#row=')) return null
  const separator = location.hash.indexOf('/', 5)
  if (separator < 0) return null
  try { return [decodeURIComponent(location.hash.slice(5, separator)), decodeURIComponent(location.hash.slice(separator + 1))] }
  catch { return null }
}
function node(tag, text) {
  const element = document.createElement(tag)
  element.textContent = text
  return element
}
function showTabs() {
  $('nav').replaceChildren()
  tabs.filter(api => api.toLowerCase().includes($('#apiSearch').value.toLowerCase())).forEach(api => {
    const link = node('a', api)
    const {percentage, passed, total} = completion.get(api)
    const badge = node('span', percentage + '%')
    badge.className = 'completion'
    link.prepend(badge, ' ')
    link.title = passed + ' of ' + total + ' features have a native pass'
    link.href = '#' + encodeURIComponent(api)
    if (api === active) link.setAttribute('aria-current', 'page')
    $('nav').append(link)
  })
}
function render() {
  const {rows, scope} = catalog[active]
  $('#title').textContent = active
  $('#scope').textContent = scope
  $('#total').textContent = rows.length.toLocaleString() + ' features'
  const query = $('#query').value.toLowerCase().trim()
  matches = rows.filter(r => (!$('#status').value || r[2] === $('#status').value) && r.slice(0,5).join(' ').toLowerCase().includes(query))
  const body = $('tbody')
  body.replaceChildren()
  for (const row of matches.slice(page*size, (page+1)*size)) {
    const tr = document.createElement('tr')
    tr.id = 'catalog-row-' + encodeURIComponent(active) + '-' + encodeURIComponent(row[0])
    tr.tabIndex = -1
    if (requestedRow()?.[0] === active && requestedRow()?.[1] === row[0]) tr.classList.add('linked-row')
    row.slice(0,5).forEach((text, index) => {
      const td = node('td', text)
      if (index === 0) {
        const permanent = node('a', text)
        permanent.href = rowHash(active, row[0])
        permanent.title = 'Permanent link to this catalog row'
        td.replaceChildren(permanent)
      }
      if (index === 2) {
        const chip = node('span', text)
        chip.className = 'chip ' + ({'Native pass':'green','Offline pass':'blue','Blocked':'red','Missing':'red'}[text] || '')
        td.replaceChildren(chip)
      }
      tr.append(td)
    })
    const link = node('a', row[5])
    link.href = row[6]
    const td = document.createElement('td')
    td.append(link)
    for (const receipt of receiptIndex.receipts) {
      if (receipt.api !== active || receipt.catalogRow !== row[0]) continue
      const entry = node('a', receipt.id)
      entry.href = './evidence.html#' + receipt.id
      entry.title = receipt.evidenceStrength + ' · ' + receipt.observation
      td.append(document.createElement('br'), entry)
    }
    tr.append(td)
    body.append(tr)
  }
  $('#range').textContent = matches.length ? (page*size+1)+'–'+Math.min(matches.length,(page+1)*size)+' of '+matches.length.toLocaleString() : 'No matching features'
  $('#prev').disabled = !page
  $('#next').disabled = (page+1)*size >= matches.length
}
function apiLink(api) {
  const link = node('a', api)
  link.href = '#' + encodeURIComponent(api)
  return link
}
function showPrerequisites() {
  const list = $('#requirements')
  list.replaceChildren()
  for (const [target, operation, basis, detail, source] of prerequisites[active]) {
    const item = document.createElement('li')
    const heading = node('strong', operation)
    if (target) heading.prepend(apiLink(target), ' · ')
    const reference = node('a', 'Source ↗')
    reference.href = source
    const note = node('p', detail + ' ')
    note.append(reference)
    item.append(heading, node('small', basis), note)
    list.append(item)
  }
  const reverse = $('#consumers')
  reverse.replaceChildren()
  const consumers = tabs.filter(api => prerequisites[api].some(([target]) => target === active))
  if (consumers.length) {
    reverse.append(node('strong', 'Referenced by '))
    consumers.forEach((api, index) => {
      if (index) reverse.append(' · ')
      reverse.append(apiLink(api))
    })
  }
}
function selectApi() {
  $('#query').value = ''
  $('#status').replaceChildren(new Option('All statuses',''), ...[...new Set(catalog[active].rows.map(r=>r[2]))].sort().map(s=>new Option(s,s)))
  page = 0
  showTabs()
  showPrerequisites()
  render()
}
function followLocation() {
  const target = requestedRow()
  if (target && tabs.includes(target[0])) {
    active = target[0]
    const index = catalog[active].rows.findIndex(row => row[0] === target[1])
    if (index >= 0) {
      $('#query').value = ''
      $('#status').replaceChildren(new Option('All statuses',''), ...[...new Set(catalog[active].rows.map(r=>r[2]))].sort().map(s=>new Option(s,s)))
      page = Math.floor(index / size)
      showTabs(); showPrerequisites(); render()
      requestAnimationFrame(() => {
        const row = document.getElementById('catalog-row-' + encodeURIComponent(active) + '-' + encodeURIComponent(target[1]))
        row?.scrollIntoView({block:'center'})
        row?.focus({preventScroll:true})
      })
      return
    }
  }
  let key
  try { key = decodeURIComponent(location.hash.slice(1)) } catch { return }
  if(tabs.includes(key)){active=key;selectApi()}
}
window.addEventListener('hashchange', followLocation)
$('#query').oninput = $('#status').onchange = () => {page=0;render()}
$('#apiSearch').oninput = showTabs
$('#prev').onclick = () => { page--;render() }
$('#next').onclick = () => { page++;render() }
$('#csv').onclick = () => {
  const lines = [['Feature','Description','OSVGPU status','NVIDIA scope','Windows surface','Source','URL'], ...matches]
  const data = lines.map(r=>r.map(v=>'"'+v.replaceAll('"','""')+'"').join(',')).join('\r\n')
  const a = document.createElement('a')
  a.href = URL.createObjectURL(new Blob([data],{type:'text/csv;charset=utf-8'}))
  a.download = active+' features.csv'
  a.click()
  setTimeout(()=>URL.revokeObjectURL(a.href),1000)
}
selectApi()
followLocation()
