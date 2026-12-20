const $ = (id) => document.getElementById(id);

const state = {
  currentPath: null,
  currentRoot: null,
  currentStat: null,
  entries: [],
  sortKey: 'name',
  sortDir: 'asc',
  busy: false,
};

const DIR_ICON = `<svg class="icon-dir" width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z"/></svg>`;
const FILE_ICON = `<svg class="icon-file" width="15" height="15" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M15 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V7Z"/><path d="M14 2v4a2 2 0 0 0 2 2h4"/></svg>`;

function formatSize(bytes) {
  if (bytes == null) return '—';
  if (bytes === 0) return '0 B';
  const units = ['B', 'KiB', 'MiB', 'GiB', 'TiB', 'PiB'];
  const idx = Math.min(Math.floor(Math.log(bytes) / Math.log(1024)), units.length - 1);
  return `${(bytes / 1024 ** idx).toFixed(idx === 0 ? 0 : 1)} ${units[idx]}`;
}

function formatDate(ts) {
  if (!ts) return '—';
  const d = new Date(ts.includes('T') ? ts : ts.replace(' ', 'T') + 'Z');
  return Number.isNaN(d.getTime()) ? ts : d.toLocaleString();
}

function getStorageParams() {
  return {
    catalog_name: $('cfg-catalog').value.trim(),
    endpoint: $('cfg-endpoint').value.trim(),
    region: $('cfg-region').value.trim(),
    access_key_id: $('cfg-access-key').value.trim(),
    secret_access_key: $('cfg-secret-key').value.trim(),
  };
}

function saveConfig() {
  const cfg = getStorageParams();
  sessionStorage.setItem('fs_meta_cfg', JSON.stringify(cfg));
}

function loadConfig() {
  try {
    const raw = sessionStorage.getItem('fs_meta_cfg');
    if (!raw) return;
    const cfg = JSON.parse(raw);
    $('cfg-catalog').value = cfg.catalog_name || '';
    $('cfg-endpoint').value = cfg.endpoint || '';
    $('cfg-region').value = cfg.region || '';
    $('cfg-access-key').value = cfg.access_key_id || '';
    $('cfg-secret-key').value = cfg.secret_access_key || '';
  } catch { /* ignore */ }
}

function buildQuery(extra) {
  const params = new URLSearchParams();
  for (const [k, v] of Object.entries({ ...getStorageParams(), ...extra })) {
    if (v !== undefined && v !== null && v !== '') params.set(k, String(v));
  }
  return params.toString();
}

async function apiJson(url, init) {
  const resp = await fetch(url, init);
  const data = await resp.json().catch(() => ({}));
  if (!resp.ok) throw new Error(data.error || `Request failed (${resp.status})`);
  return data;
}

function isUnderRoot(root, path) {
  if (!root || !path) return false;
  if (root === path) return true;
  if (root === '/') return path.startsWith('/');
  if (root === '.') return !path.startsWith('/') && !path.includes('://');
  return path.startsWith(`${root}/`);
}

function parentOf(path) {
  if (!path || path === '/' || path === '.') return null;
  const objMatch = path.match(/^((?:s3|oci):\/\/[^/]+)(?:\/(.*))?$/);
  if (objMatch) {
    const bucketRoot = objMatch[1];
    const key = (objMatch[2] || '').replace(/^\/+|\/+$/g, '');
    if (!key) return null;
    const idx = key.lastIndexOf('/');
    return idx === -1 ? bucketRoot : `${bucketRoot}/${key.slice(0, idx)}`;
  }
  const idx = path.lastIndexOf('/');
  if (idx === -1) return null;
  return idx === 0 ? '/' : path.slice(0, idx);
}

function breadcrumbParts(path) {
  const parts = [];
  const objMatch = path.match(/^((?:s3|oci):\/\/[^/]+)(?:\/(.*))?$/);
  if (objMatch) {
    const root = objMatch[1];
    parts.push({ label: root, path: root });
    const rest = (objMatch[2] || '').split('/').filter(Boolean);
    let acc = root;
    for (const seg of rest) {
      acc = `${acc}/${seg}`;
      parts.push({ label: seg, path: acc });
    }
    return parts;
  }
  if (path === '/') return [{ label: '/', path: '/' }];
  const isAbs = path.startsWith('/');
  if (isAbs) parts.push({ label: '/', path: '/' });
  const segs = path.split('/').filter(Boolean);
  let acc = '';
  for (const seg of segs) {
    acc = isAbs ? `${acc}/${seg}` : (acc ? `${acc}/${seg}` : seg);
    parts.push({ label: seg, path: acc });
  }
  return parts;
}

function renderBreadcrumbs(path) {
  const nav = $('breadcrumbs');
  nav.innerHTML = '';
  const homeBtn = document.createElement('button');
  homeBtn.type = 'button';
  homeBtn.textContent = 'Locations';
  homeBtn.onclick = () => showHome();
  nav.appendChild(homeBtn);

  const parts = breadcrumbParts(path);
  parts.forEach((part, idx) => {
    const sep = document.createElement('span');
    sep.className = 'sep';
    sep.textContent = '/';
    nav.appendChild(sep);

    const btn = document.createElement('button');
    btn.type = 'button';
    btn.textContent = part.label;
    if (idx === parts.length - 1) btn.className = 'current';
    btn.onclick = () => openPath(part.path);
    nav.appendChild(btn);
  });
}

function showModal(entry) {
  const name = entry.name || entry.path;
  $('modal-title').textContent = name;
  $('modal-path').textContent = entry.path;
  $('modal-size').innerHTML = `${formatSize(entry.size_bytes)} <span class="attr-sub">(${(entry.size_bytes ?? 0).toLocaleString()} bytes)</span>`;
  $('modal-files').textContent = entry.file_count != null ? entry.file_count.toLocaleString() : '—';
  $('modal-created').textContent = formatDate(entry.created_at);
  $('modal-modified').textContent = formatDate(entry.modified_at);
  $('modal-oldest').textContent = formatDate(entry.oldest_file_modified_at);
  $('modal-latest').textContent = formatDate(entry.latest_file_modified_at);

  const grid = $('modal-percentiles');
  const empty = $('modal-percentiles-empty');
  grid.innerHTML = '';
  const hasP = entry.size_p50 != null && entry.size_p100 != null;
  empty.hidden = hasP;
  grid.hidden = !hasP;
  if (hasP) {
    for (const [label, val] of [
      ['P50', entry.size_p50],
      ['P75', entry.size_p75],
      ['P90', entry.size_p90],
      ['P99', entry.size_p99],
      ['P100', entry.size_p100],
    ]) {
      const card = document.createElement('div');
      card.className = 'percentile-card';
      card.innerHTML = `
        <span class="percentile-label">${label}</span>
        <strong class="percentile-value">${formatSize(val)}</strong>
        <span class="percentile-bytes">${val.toLocaleString()} B</span>
      `;
      grid.appendChild(card);
    }
  }
  $('attr-modal').hidden = false;
}

function closeModal() {
  $('attr-modal').hidden = true;
}

function sortedEntries() {
  const dir = state.sortDir === 'asc' ? 1 : -1;
  const key = state.sortKey;
  return [...state.entries].sort((a, b) => {
    const va = a[key];
    const vb = b[key];
    if (va == null && vb == null) return 0;
    if (va == null) return 1;
    if (vb == null) return -1;
    if (typeof va === 'number' && typeof vb === 'number') return (va - vb) * dir;
    return String(va).localeCompare(String(vb), undefined, { numeric: true }) * dir;
  });
}

function renderSortIndicators() {
  document.querySelectorAll('th button[data-sort]').forEach((btn) => {
    const span = btn.querySelector('.sort-indicator');
    span.textContent = btn.dataset.sort === state.sortKey ? (state.sortDir === 'asc' ? '▲' : '▼') : '';
  });
}

function renderEntries() {
  renderSortIndicators();
  const tbody = $('entries-tbody');
  tbody.innerHTML = '';

  const parent = parentOf(state.currentPath);
  if (parent !== null) {
    const tr = document.createElement('tr');
    tr.className = 'entry-row';
    tr.onclick = () => openPath(parent);
    tr.innerHTML = `
      <td><span class="entry-name">${DIR_ICON}..</span></td>
      <td>Directory</td>
      <td>—</td>
      <td>—</td>
      <td>—</td>
      <td>—</td>
      <td></td>
    `;
    tbody.appendChild(tr);
  }

  const rows = sortedEntries();
  $('entries-empty').hidden = rows.length > 0;

  for (const entry of rows) {
    const isDir = entry.kind === 'directory';
    const tr = document.createElement('tr');
    tr.className = 'entry-row';
    if (isDir) tr.onclick = () => openPath(entry.path);

    const nameTd = document.createElement('td');
    const nameSpan = document.createElement('span');
    nameSpan.className = 'entry-name';
    nameSpan.innerHTML = isDir ? DIR_ICON : FILE_ICON;
    nameSpan.appendChild(document.createTextNode(entry.name));
    nameTd.appendChild(nameSpan);

    const typeTd = document.createElement('td');
    typeTd.textContent = isDir ? 'Directory' : 'File';

    const sizeTd = document.createElement('td');
    sizeTd.textContent = formatSize(entry.size_bytes);

    const createdTd = document.createElement('td');
    createdTd.textContent = formatDate(entry.created_at);

    const modifiedTd = document.createElement('td');
    modifiedTd.textContent = formatDate(entry.modified_at);

    const attrTd = document.createElement('td');
    if (isDir && entry.is_cached) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'attr-trigger';
      const cnt = entry.file_count ?? 0;
      btn.textContent = `${cnt.toLocaleString()} ${cnt === 1 ? 'file' : 'files'}`;
      btn.onclick = (e) => {
        e.stopPropagation();
        showModal(entry);
      };
      attrTd.appendChild(btn);
    } else {
      attrTd.textContent = isDir ? 'Not cached' : '—';
    }

    const actionTd = document.createElement('td');
    if (isDir) {
      const btn = document.createElement('button');
      btn.type = 'button';
      btn.className = 'row-action-btn';
      btn.textContent = 'Refresh Subtree';
      btn.disabled = state.busy;
      btn.onclick = (e) => {
        e.stopPropagation();
        const root = isUnderRoot(state.currentRoot, entry.path) ? state.currentRoot : state.currentPath;
        populateCache(root, entry.path);
      };
      actionTd.appendChild(btn);
    }

    tr.append(nameTd, typeTd, sizeTd, createdTd, modifiedTd, attrTd, actionTd);
    tbody.appendChild(tr);
  }
}

function renderCurrentHeader() {
  const path = state.currentPath;
  $('topbar-uri-text').textContent = path;
  $('jump-input').value = path;
  const parts = breadcrumbParts(path);
  $('dir-title').textContent = parts[parts.length - 1]?.label || path;
  $('dir-subtitle').textContent = path;
  $('dir-eyebrow').textContent = /^(s3|oci):\/\//.test(path) ? 'Object Storage Prefix' : 'Directory';

  const attrBtn = $('btn-current-attrs');
  if (state.currentStat && state.currentStat.is_cached) {
    const s = state.currentStat;
    attrBtn.textContent = `${formatSize(s.size_bytes)} · ${(s.file_count ?? 0).toLocaleString()} files`;
    attrBtn.hidden = false;
  } else {
    attrBtn.hidden = true;
  }
}

async function openPath(path, setAsRoot = false) {
  const clean = path.trim();
  if (!clean) return;
  state.currentPath = clean;
  if (setAsRoot || !state.currentRoot || !isUnderRoot(state.currentRoot, clean)) {
    state.currentRoot = clean;
  }

  const url = new URL(window.location.href);
  url.searchParams.set('path', clean);
  window.history.replaceState(null, '', url);

  $('home-view').hidden = true;
  $('browser-view').hidden = false;
  $('browser-error').hidden = true;
  $('entries-loading').hidden = false;
  $('entries-empty').hidden = true;
  $('entries-tbody').innerHTML = '';

  renderBreadcrumbs(clean);
  renderCurrentHeader();

  try {
    const [entries, statRows] = await Promise.all([
      apiJson(`/api/entries?${buildQuery({ path: clean })}`),
      apiJson(`/api/stat?${buildQuery({ path: clean })}`).catch(() => []),
    ]);
    state.entries = entries;
    state.currentStat = statRows[0] || null;
    if (state.currentStat && state.currentStat.path) {
      state.currentPath = state.currentStat.path;
      renderBreadcrumbs(state.currentPath);
    }
    renderCurrentHeader();
    renderEntries();
  } catch (err) {
    $('browser-error-text').textContent = err.message;
    $('browser-error').hidden = false;
  } finally {
    $('entries-loading').hidden = true;
  }
}

async function populateCache(rootPath, targetDir = null) {
  if (state.busy) return;
  state.busy = true;
  $('btn-populate').disabled = true;
  $('btn-populate').textContent = targetDir ? 'Refreshing...' : 'Scanning...';
  $('browser-error').hidden = true;
  $('browser-notice').textContent = targetDir
    ? `Scanning subtree ${targetDir} and recomputing parent stats...`
    : `Scanning ${rootPath} and populating DuckDB cache...`;
  $('browser-notice').hidden = false;
  renderEntries();

  try {
    const body = { ...getStorageParams(), root_path: rootPath };
    if (targetDir) body.target_dir = targetDir;
    const rows = await apiJson('/api/populate', {
      method: 'POST',
      headers: { 'Content-Type': 'application/json' },
      body: JSON.stringify(body),
    });
    const summary = rows[0];
    if (summary) {
      $('browser-notice').textContent =
        `Completed (${summary.mode}): ${summary.dirs_scanned.toLocaleString()} dirs, ` +
        `${summary.files_scanned.toLocaleString()} files, ${formatSize(summary.total_bytes)} ` +
        `in ${summary.duration_ms.toLocaleString()} ms.`;
    }
    await openPath(state.currentPath || rootPath);
  } catch (err) {
    $('browser-notice').hidden = true;
    $('browser-error-text').textContent = err.message;
    $('browser-error').hidden = false;
  } finally {
    state.busy = false;
    $('btn-populate').disabled = false;
    $('btn-populate').textContent = 'Populate Cache';
    renderEntries();
  }
}

async function loadRoots() {
  $('home-error').hidden = true;
  const tbody = $('roots-tbody');
  tbody.innerHTML = '';
  try {
    const roots = await apiJson(`/api/roots?${buildQuery({})}`);
    $('roots-empty').hidden = roots.length > 0;
    for (const r of roots) {
      const tr = document.createElement('tr');
      tr.className = 'entry-row';
      tr.onclick = () => openPath(r.path, true);

      const pathTd = document.createElement('td');
      const span = document.createElement('span');
      span.className = 'entry-name';
      span.innerHTML = DIR_ICON;
      span.appendChild(document.createTextNode(r.path));
      pathTd.appendChild(span);

      const sizeTd = document.createElement('td');
      sizeTd.textContent = formatSize(r.size_bytes);

      const countTd = document.createElement('td');
      countTd.textContent = r.file_count != null ? r.file_count.toLocaleString() : '—';

      tr.append(pathTd, sizeTd, countTd);
      tbody.appendChild(tr);
    }
  } catch (err) {
    $('home-error-text').textContent = err.message;
    $('home-error').hidden = false;
  }
}

function showHome() {
  state.currentPath = null;
  state.currentRoot = null;
  state.currentStat = null;
  const url = new URL(window.location.href);
  url.searchParams.delete('path');
  window.history.replaceState(null, '', url);
  $('topbar-uri-text').textContent = 'Locations';
  $('browser-view').hidden = true;
  $('home-view').hidden = false;
  loadRoots();
}

// Wire events
loadConfig();
['cfg-catalog', 'cfg-endpoint', 'cfg-region', 'cfg-access-key', 'cfg-secret-key'].forEach((id) => {
  $(id).addEventListener('change', saveConfig);
});

$('btn-home').onclick = showHome;
$('btn-settings').onclick = () => {
  $('config-drawer').hidden = !$('config-drawer').hidden;
};
$('btn-refresh-roots').onclick = loadRoots;

$('open-form').onsubmit = (e) => {
  e.preventDefault();
  const path = $('open-path-input').value.trim();
  if (path) openPath(path, true);
};

$('btn-open-and-scan').onclick = async () => {
  const path = $('open-path-input').value.trim();
  if (!path) return;
  await openPath(path, true);
  await populateCache(path);
};

$('jump-form').onsubmit = (e) => {
  e.preventDefault();
  const path = $('jump-input').value.trim();
  if (path) openPath(path, true);
};

$('btn-refresh').onclick = () => {
  if (state.currentPath) openPath(state.currentPath);
};
$('btn-retry').onclick = () => {
  if (state.currentPath) openPath(state.currentPath);
};
$('btn-populate').onclick = () => {
  if (state.currentPath) populateCache(state.currentPath);
};
$('btn-current-attrs').onclick = () => {
  if (state.currentStat) showModal(state.currentStat);
};

document.querySelectorAll('th button[data-sort]').forEach((btn) => {
  btn.onclick = () => {
    const key = btn.dataset.sort;
    if (state.sortKey === key) {
      state.sortDir = state.sortDir === 'asc' ? 'desc' : 'asc';
    } else {
      state.sortKey = key;
      state.sortDir = key === 'size_bytes' ? 'desc' : 'asc';
    }
    renderEntries();
  };
});

$('modal-close').onclick = closeModal;
$('attr-modal').onclick = (e) => {
  if (e.target === $('attr-modal')) closeModal();
};
window.addEventListener('keydown', (e) => {
  if (e.key === 'Escape' && !$('attr-modal').hidden) closeModal();
});

const initialPath = new URLSearchParams(window.location.search).get('path');
if (initialPath) {
  openPath(initialPath, true);
} else {
  loadRoots();
}
