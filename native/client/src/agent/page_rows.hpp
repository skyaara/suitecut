// SPDX-License-Identifier: MIT
#pragma once
// The rows of a page's tables and lists, read in the page: read({as:"table"|"list"}).
//
// A table is a <table> or an ARIA table, grid or tree grid. A list is the group of like
// siblings that holds the most text, whatever its markup, or the one a target is in. Only what
// is shown is read, in the order it is shown, with the state of the fields in it (a password's
// is left out). With scroll the list is moved through from its first row to its last, so that
// the rows of a virtual list, of which the page holds only the ones in view, are all read; it is
// put back afterwards. Windows are joined by the index the page gives its rows (aria-rowindex
// and the like) or by the rows both have. Rows that may be missing are never passed over in
// silence: the answer's `complete` is false.
namespace suitecut::detail {
inline constexpr const char* kPageRows = R"JS(async function(element) {
  const o = OPTIONS, end = performance.now() + o.budget;
  const TABLE = 'table,[role=table],[role=grid],[role=treegrid]';
  const FIELD = 'select,input,textarea,img';
  const left = () => end - performance.now();
  const pause = ms => new Promise(done => setTimeout(done, Math.max(0, Math.min(ms, left()))));
  const frame = () => Promise.race([new Promise(done => requestAnimationFrame(() => done())), pause(50)]);
  const shown = e => e.checkVisibility ? e.checkVisibility({visibilityProperty: true}) : e.getClientRects().length > 0;
  const flat = s => s.replace(/\s+/g, ' ').trim();
  const up = e => e.assignedSlot || e.parentElement || (e.parentNode && e.parentNode.host) || null;
  const near = (e, selector) => { for (; e; e = up(e)) if (e.matches(selector)) return e; return null; };
  const kids = e => e.tagName === 'SLOT' && e.assignedNodes().length ? e.assignedNodes() : (e.shadowRoot || e).childNodes;
  // Elements that match, through open shadow roots, in document order.
  const all = (root, selector) => {
    const out = [];
    const visit = node => {
      for (const e of node.querySelectorAll('*')) {
        if (e.matches(selector)) out.push(e);
        if (e.shadowRoot) visit(e.shadowRoot);
      }
    };
    if (root.shadowRoot) visit(root.shadowRoot);
    visit(root);
    return out;
  };
  const field = e => {
    if (e.tagName === 'IMG') return e.alt || '';
    if (/(^|\s)(cc-|current-password|new-password|one-time-code)/.test(e.autocomplete || '')) return '';
    if (e.tagName === 'SELECT') return [...e.selectedOptions].map(x => x.label).join(', ');
    if (e.tagName === 'TEXTAREA') return e.value;
    if (e.type === 'checkbox' || e.type === 'radio') return e.checked ? '[x]' : '[ ]';
    return e.type === 'password' || e.type === 'hidden' ? '' : e.value;
  };
  // The text a person sees, one line for each part that stands on its own (a block, a control),
  // with what its fields hold.
  const lines = e => {
    let text = '';
    const walk = node => {
      if (node.nodeType === 3) { text += node.data.replace(/\s+/g, ' '); return; }
      if (node.nodeType !== 1 || /^(SCRIPT|STYLE|TEMPLATE|NOSCRIPT)$/.test(node.tagName)) return;
      if (node.tagName === 'BR') { text += '\n'; return; }
      const style = getComputedStyle(node), apart = !/^(inline|contents)$/.test(style.display);
      if (style.display === 'none' || (style.visibility !== 'visible' && !node.firstElementChild)) return;
      if (apart) text += '\n';
      if (node.matches(FIELD)) text += ' ' + field(node) + ' ';
      else for (const child of kids(node)) walk(child);
      if (apart) text += '\n';
    };
    if (e.matches(FIELD)) text = field(e);
    else for (const child of kids(e)) walk(child);
    const out = text.split(/[\n\t]/).map(flat).filter(Boolean);
    if (out.length) return out;
    // An icon says what it is only in its label.
    const label = e.getAttribute('aria-label') || e.querySelector('[aria-label]')?.getAttribute('aria-label') || e.querySelector('svg title')?.textContent;
    return label ? [flat(label)] : [];
  };
  const link = e => {
    const links = e.matches('a[href]') ? [e] : [...e.querySelectorAll('a[href]')].filter(shown);
    return links.length ? links.reduce((a, b) => (b.innerText || '').length > (a.innerText || '').length ? b : a).href : null;
  };
  const named = e => {
    const ids = (e.getAttribute('aria-labelledby') || '').split(/\s+/).filter(Boolean);
    const by = ids.map(id => e.getRootNode().getElementById?.(id)?.textContent || '').join(' ');
    return flat(by || e.getAttribute('aria-label') || e.caption?.textContent || '');
  };
  const integer = (e, ...names) => {
    for (const name of names) { const v = e.getAttribute(name); if (v !== null && /^\d+$/.test(v)) return +v; }
    return null;
  };
  // --- tables ---
  const HEAD = 'th,[role=columnheader]';
  const cellsOf = row => row.cells && !row.querySelector('[role=gridcell],[role=cell],[role=columnheader]') ? [...row.cells]
    : all(row, 'td,th,[role=cell],[role=gridcell],[role=columnheader],[role=rowheader]').filter(c => near(up(c), 'tr,[role=row]') === row);
  const tableRows = table => {
    const own = all(table, 'tr,[role=row]').filter(r => near(up(r), TABLE) === table && shown(r));
    const heads = [], body = [], spans = [];
    const joined = new Map();
    for (const row of own) {
      const cells = cellsOf(row);
      if (!cells.length) continue;
      const head = cells.every(c => c.matches(HEAD) && c.getAttribute('scope') !== 'row') && (!body.length || joined.has('h' + integer(row, 'aria-rowindex')));
      const values = [], indexed = [];
      let column = 0;
      const spanned = () => { while (spans[column] && spans[column].rows > 0) { values[column] = spans[column].text; spans[column].rows--; column++; } };
      for (const cell of cells) {
        spanned();
        if (!shown(cell)) continue;
        const text = lines(cell).join(' '), wide = cell.colSpan || +cell.getAttribute('aria-colspan') || 1, tall = cell.rowSpan || 1;
        for (let i = 0; i < wide; i++, column++) {
          values[column] = i && !head ? '' : text;
          if (tall > 1) spans[column] = {rows: tall - 1, text: values[column]};
        }
        const at = integer(cell, 'aria-colindex');
        if (at !== null) indexed.push([at, text]);
      }
      spanned();
      // A grid that holds only some columns, or keeps some in a part of their own, numbers them.
      const numbered = indexed.length === cells.length;
      const index = integer(row, 'aria-rowindex', 'row-index', 'data-rowindex', 'data-row-index', 'data-index');
      const entry = {cells: Array.from(values, v => v ?? ''), numbered: numbered ? indexed : null, index, element: row, head};
      const same = index !== null && joined.get((head ? 'h' : 'b') + index);
      if (same && same.numbered && numbered) { same.numbered.push(...indexed); continue; }
      if (index !== null) joined.set((head ? 'h' : 'b') + index, entry);
      (head ? heads : body).push(entry);
    }
    for (const entry of [...heads, ...body])
      if (entry.numbered) entry.cells = entry.numbered.sort((a, b) => a[0] - b[0]).map(x => x[1]);
    return {heads, body};
  };
  const columnsOf = heads => {
    const width = Math.max(0, ...heads.map(h => h.cells.length));
    return Array.from({length: width}, (_, i) => [...new Set(heads.map(h => h.cells[i]).filter(Boolean))].join(' / '));
  };
  // --- lists ---
  const ITEM = '[role=listitem],[role=option],[role=article],[role=treeitem],[role=menuitem],li,article';
  const kind = e => e.tagName + '|' + (e.getAttribute('role') || '') + '|' + [...e.classList].sort()[0];
  const like = (a, b) => a.matches(ITEM) && b.matches(ITEM) ? a.tagName === b.tagName : kind(a) === kind(b);
  const groupOf = (holder, sample) => [...kids(holder)].filter(e => e.nodeType === 1 && like(e, sample) && shown(e));
  const SKIP = /^(SCRIPT|STYLE|TEMPLATE|HEAD|SELECT|TR|TBODY|THEAD|TABLE|SVG|svg|OPTION|BR)$/;
  const listIn = root => {
    let best = null;
    const holders = [root, ...all(root, '*')];
    for (const holder of holders) {
      if (SKIP.test(holder.tagName) || holder.namespaceURI !== 'http://www.w3.org/1999/xhtml') continue;
      const children = [...kids(holder)].filter(e => e.nodeType === 1 && !SKIP.test(e.tagName));
      if (children.length < 2 || !shown(holder)) continue;
      const groups = new Map();
      for (const child of children) {
        const name = child.matches(ITEM) ? child.tagName : kind(child);
        if (!groups.has(name)) groups.set(name, []);
        groups.get(name).push(child);
      }
      for (const group of groups.values()) {
        const sizes = group.filter(shown).map(e => flat(e.innerText || '').length).filter(Boolean).sort((a, b) => a - b);
        const real = group[0].matches(ITEM);
        if (sizes.length < (real ? 2 : 3)) continue;
        // Many of a kind with something to say each; a few long sections of a page are not a list.
        const score = sizes.length * Math.min(sizes[sizes.length >> 1], 200) * (real ? 2 : 1);
        if (!best || score > best.score) best = {score, holder, sample: group[0]};
      }
    }
    return best;
  };
  const listAround = e => {
    for (; e && up(e); e = up(e)) if (e.matches(ITEM) || groupOf(up(e), e).length > 2) return {holder: up(e), sample: e};
    return null;
  };
  // --- the rows in the page now ---
  const source = (() => {
    if (o.as === 'table') {
      const inside = o.targeted && near(element, TABLE);
      const tables = inside ? [inside] : all(element, TABLE).filter(t => shown(t) && !/^(none|presentation)$/.test(t.getAttribute('role') || ''));
      return tables.map(table => ({element: table, now: () => tableRows(table)}));
    }
    const inner = !o.targeted || element.matches('[role=list],[role=listbox],[role=feed],ul,ol') || !element.matches(ITEM + ',button,a,input,select') ? listIn(element) : null;
    const list = inner || (o.targeted && listAround(element));
    if (!list) return [];
    return [{element: near(list.holder, '[role=list],[role=listbox],[role=feed],ul,ol') || list.holder, now: () => ({heads: [], body:
      // A holder that was built again is found by what it holds: ask it afresh each time.
      groupOf(list.holder, list.sample).map(e => ({cells: lines(e), index: integer(e, 'aria-posinset', 'data-index', 'data-item-index'), element: e})).filter(e => e.cells.length)})}];
  })();
  const scrollerOf = e => {
    const scrolls = x => x.scrollHeight > x.clientHeight + 1 && /auto|scroll|overlay/.test(getComputedStyle(x).overflowY);
    const inner = all(e, '*').filter(x => scrolls(x) && x.querySelector('tr,[role=row],' + ITEM))[0];
    if (inner) return inner;
    for (; e; e = up(e)) if (scrolls(e)) return e;
    return document.scrollingElement;
  };
  const sign = entry => entry.cells.join('\u0001');
  const wanted = (entry, needle) => entry.cells.some(cell => cell.toLowerCase().includes(needle)) || entry.cells.join(' ').toLowerCase().includes(needle);
  const readAll = async (from) => {
    const scroller = scrollerOf(from.element), before = scroller.scrollTop;
    const root = scroller === document.scrollingElement;
    const top = () => root ? 0 : scroller.getBoundingClientRect().top + scroller.clientTop;
    const place = e => { const r = e.getBoundingClientRect(), at = r.top - top() + scroller.scrollTop; return {top: at, bottom: at + r.height}; };
    const go = async to => {
      scroller.scrollTo({top: to, behavior: 'instant'});
      await frame();
    };
    const rows = [], byIndex = new Map();
    let heads = [], complete = true, found = null;
    const now = () => {
      const read = from.now();
      for (const e of read.body) Object.assign(e, place(e.element));
      if (read.heads.length) heads = read.heads;
      return read.body;
    };
    // Rows not drawn yet are waited for: the view must be covered and its rows must say something.
    const drawn = async () => {
      const limit = performance.now() + 1500;
      for (;;) {
        const view = now(), last = view[view.length - 1];
        const bottom = Math.min(scroller.scrollTop + scroller.clientHeight, scroller.scrollHeight);
        const covered = last && (last.bottom >= bottom - 2 || scroller.scrollTop + scroller.clientHeight >= scroller.scrollHeight - 2);
        if ((covered && !from.element.matches('[aria-busy=true]') && view.every(r => r.cells.some(Boolean))) || performance.now() > limit || left() <= 0) return view;
        // Below the last row there may simply be more of the page.
        if (last && root && last.bottom < bottom - 2 && performance.now() > limit - 1200) return view;
        await frame();
      }
    };
    const add = view => {
      if (view.length && view.every(r => r.index !== null)) {
        for (const r of view) if (!byIndex.has(r.index)) { byIndex.set(r.index, r); rows.push(r); }
        return;
      }
      if (!view.length) return;
      let overlap = 0;
      if (rows.length) {
        const tail = rows[rows.length - 1];
        const agrees = n => { for (let i = 0; i < n; i++) if (sign(rows[rows.length - n + i]) !== sign(view[i])) return false; return true; };
        const most = Math.min(rows.length, view.length);
        // By place first, which tells equal rows apart; then by what they say.
        const placed = view.filter(r => r.top < tail.bottom - 1).length;
        if (placed <= most && agrees(placed) && (placed || view[0].top <= tail.bottom + 2)) overlap = placed;
        else {
          for (overlap = most; overlap && !agrees(overlap); overlap--);
          if (!overlap) complete = false;
        }
      }
      rows.push(...view.slice(overlap));
    };
    await go(0);
    for (;;) {
      const view = await drawn();
      if (o.find) { found = view.find(r => wanted(r, o.find)); if (found) break; }
      add(view);
      if (left() <= 0) { complete = false; break; }
      const most = scroller.scrollHeight - scroller.clientHeight;
      if (scroller.scrollTop >= most - 1) {
        // The end, unless reaching it brings more.
        const count = view.length, until = performance.now() + 500;
        let more = false;
        while (!more && performance.now() < until && left() > 0) {
          await pause(25);
          more = scroller.scrollHeight - scroller.clientHeight > most + 1 || from.now().body.length > count;
        }
        if (!more) break;
        if (scroller.scrollHeight - scroller.clientHeight <= scroller.scrollTop + 1) continue;
      }
      // On to the last rows drawn: a few of them stay, for the next view to be joined by.
      const at = scroller.scrollTop, joint = view[Math.max(0, view.length - 3)];
      await go(Math.max(at + 40, joint ? Math.floor(joint.top) : at + scroller.clientHeight * 0.8));
      if (scroller.scrollTop <= at) break;
    }
    if (found) { found.element.scrollIntoView({block: 'center', behavior: 'instant'}); await frame(); }
    else scroller.scrollTo({top: before, behavior: 'instant'});
    if (byIndex.size) {
      rows.sort((a, b) => a.index - b.index);
      if (byIndex.size === rows.length && rows[rows.length - 1].index - rows[0].index + 1 > rows.length) complete = false;
    }
    return {heads, rows: found ? [found] : rows, complete, found: !!found};
  };
  const out = [];
  for (const from of source) {
    let read;
    if (o.scroll) read = await readAll(from);
    else {
      const now = from.now();
      read = {heads: now.heads, rows: now.body, complete: true, found: false};
      if (o.find) { const hit = now.body.find(r => wanted(r, o.find)); read.found = !!hit; read.rows = hit ? [hit] : []; if (hit) hit.element.scrollIntoView({block: 'nearest', behavior: 'instant'}); }
    }
    if (o.find && !read.found) read.rows = [];
    const total = integer(from.element, 'aria-rowcount') ?? (read.rows[0] && integer(read.rows[0].element, 'aria-setsize'));
    const seen = read.rows.length;
    if (total > 0 && total > seen + read.heads.length) read.complete = false;
    if (!o.scroll && !o.find) {
      // Say so when the page holds more rows than are drawn.
      const s = scrollerOf(from.element), last = read.rows[seen - 1];
      if (last && s !== document.scrollingElement && s.contains(last.element)) {
        const below = s.scrollHeight - (last.element.getBoundingClientRect().bottom - s.getBoundingClientRect().top + s.scrollTop);
        const above = read.rows[0].element.getBoundingClientRect().top - s.getBoundingClientRect().top + s.scrollTop;
        const height = Math.max(1, last.element.getBoundingClientRect().height);
        if (below > height * 3 || above > height * 3 + 60) read.complete = false;
      }
    }
    let rows = o.match ? read.rows.filter(r => wanted(r, o.match)) : read.rows;
    let columns = columnsOf(read.heads);
    const pick = o.columns && columns.length ? o.columns.map(name => {
      const at = columns.findIndex(c => c.toLowerCase() === name.toLowerCase());
      if (at < 0) throw new Error('No column ' + JSON.stringify(name) + '; the columns are ' + JSON.stringify(columns));
      return at;
    }) : null;
    const answer = {rows: rows.map(r => pick ? pick.map(i => r.cells[i] ?? '') : r.cells), rowCount: seen, complete: read.complete};
    if (pick) columns = pick.map(i => columns[i]);
    if (columns.length) answer.columns = columns;
    const name = named(from.element);
    if (name) answer.name = name;
    if (total > 0) answer.total = total;
    if (o.find) answer.found = read.found;
    if (o.urls) answer.urls = rows.map(r => link(r.element));
    if (seen || columns.length || o.find) out.push(answer);
    if (o.find && read.found) break;
  }
  return {url: location.href, title: document.title, as: o.as, groups: out};
})JS";
}  // namespace suitecut::detail
