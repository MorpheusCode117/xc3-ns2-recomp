import { api, esc, icon, refreshIcons, toast, errText } from '../util.js';
import { t } from '../i18n.js';

export async function render(el, ctx) {
  const [initial, st] = await Promise.all([api('list_mods'), api('game_status')]);
  let snap = initial;
  let status = st;
  let state = null;
  let savedState = null;
  let exefsNotice = false;

  const byName = (name) => snap.mods.find((m) => m.name === name);

  function fromSnap(s) {
    return {
      order: s.mods.map((m) => m.name),
      enabled: Object.fromEntries(s.mods.map((m) => [m.name, m.enabled])),
    };
  }

  function mergeOrder(prevOrder, baseOrder) {
    const names = new Set(baseOrder);
    const merged = prevOrder.filter((n) => names.has(n));
    for (const name of baseOrder) {
      if (merged.includes(name)) continue;
      const idx = baseOrder.indexOf(name);
      const next = baseOrder.slice(idx + 1).find((n) => merged.includes(n));
      if (next) merged.splice(merged.indexOf(next), 0, name);
      else merged.push(name);
    }
    return merged;
  }

  function adopt(next, keepEdits) {
    const prev = state;
    snap = next;
    const base = fromSnap(next);
    if (!keepEdits || !prev) {
      state = { order: [...base.order], enabled: { ...base.enabled } };
    } else {
      const enabled = {};
      for (const m of next.mods) enabled[m.name] = m.name in prev.enabled ? prev.enabled[m.name] : m.enabled;
      state = { order: mergeOrder(prev.order, base.order), enabled };
    }
    savedState = base;
  }

  const editable = (name) => {
    const m = byName(name);
    return !!m && !m.has_comma && m.name.trim() === m.name;
  };

  const exefsNames = (s) => s.mods.filter((m) => m.has_exefs).map((m) => m.name).sort();
  const sameNames = (a, b) => a.length === b.length && a.every((n, i) => n === b[i]);

  function neighborIndex(index, delta) {
    for (let j = index + delta; j >= 0 && j < state.order.length; j += delta) {
      if (editable(state.order[j])) return j;
    }
    return -1;
  }

  function payload() {
    const order = state.order.filter(editable);
    return { order, disabled: order.filter((n) => state.enabled[n] === false) };
  }

  function changeCount() {
    const cur = payload().order;
    const sav = savedState.order.filter(editable);
    let n = cur.join('\0') !== sav.join('\0') ? 1 : 0;
    for (const m of snap.mods) {
      if (!editable(m.name)) continue;
      if (!!state.enabled[m.name] !== !!savedState.enabled[m.name]) n += 1;
    }
    return n;
  }

  function exefsChanged() {
    const names = new Set(snap.mods.filter((m) => m.has_exefs && editable(m.name)).map((m) => m.name));
    if (!names.size) return false;
    for (const name of names) {
      if (!!state.enabled[name] !== !!savedState.enabled[name]) return true;
    }
    const order = (list) => list.filter((n) => names.has(n)).join('\0');
    return order(state.order) !== order(savedState.order);
  }

  const barText = (n) => (n ? (n > 1 ? t('common.unsavedMany', { count: n }) : t('common.unsavedOne')) : t('common.noChanges'));

  function modCard(m, i) {
    const on = !!state.enabled[m.name];
    const locked = !editable(m.name);
    const warn = m.pending_rebuild || m.has_comma || (!m.has_romfs && !m.has_exefs);
    const cardCls = !on ? 'disabled' : warn ? 'warn' : '';
    const lightCls = !on ? 'off' : warn ? 'yellow' : 'green';
    const upDis = locked || neighborIndex(i, -1) < 0;
    const downDis = locked || neighborIndex(i, 1) < 0;
    const badges = [];
    if (m.has_romfs) badges.push(`<span class="mod-chip cat">${esc(t('mods.romfs'))}</span>`);
    if (m.has_exefs) badges.push(`<span class="mod-chip cat">${esc(t('mods.exefs'))}</span>`);
    if (m.pending_rebuild) badges.push(`<span class="mod-chip warn">${esc(t('mods.pendingRebuild'))}</span>`);
    if (!m.has_romfs && !m.has_exefs) badges.push(`<span class="mod-chip warn">${esc(t('mods.noFiles'))}</span>`);
    if (m.has_comma) badges.push(`<span class="mod-chip danger">${esc(t('mods.comma'))}</span>`);
    return `
      <div class="mod-card ${cardCls}">
        <div class="mod-head">
          <span class="mod-light ${lightCls}"></span>
          <div class="mod-title-wrap">
            <span class="mod-name">${esc(m.name)}</span>
            <span class="mod-meta">${esc(t('mods.meta', { romfs: m.romfs_files, exefs: m.exefs_files }))}</span>
            <span class="mod-rank">#${i + 1}</span>
          </div>
          <div class="mod-actions">
            <button class="btn icon-sm" data-up="${i}" title="${esc(t('mods.moveUp'))}" aria-label="${esc(t('mods.moveUp'))}" ${upDis ? 'disabled' : ''}>${icon('chevron-up')}</button>
            <button class="btn icon-sm" data-down="${i}" title="${esc(t('mods.moveDown'))}" aria-label="${esc(t('mods.moveDown'))}" ${downDis ? 'disabled' : ''}>${icon('chevron-down')}</button>
            <button class="btn icon-sm" data-open="${esc(m.name)}" title="${esc(t('mods.open'))}" aria-label="${esc(t('mods.open'))}">${icon('folder-open')}</button>
            <label class="switch" title="${esc(m.has_comma ? t('mods.commaTip') : t('mods.toggle'))}">
              <input type="checkbox" data-toggle="${esc(m.name)}" ${on ? 'checked' : ''} ${locked ? 'disabled' : ''} aria-label="${esc(t('mods.toggle'))}">
            </label>
          </div>
        </div>
        ${badges.length ? `<div class="mod-badges">${badges.join('')}</div>` : ''}
      </div>`;
  }

  function addButtons(disabled) {
    return `<button class="btn sm primary" data-add ${disabled ? 'disabled' : ''}>${icon('plus')}${esc(t('mods.add'))}</button>
      <button class="btn sm" data-open-dir>${icon('folder-open')}${esc(t('mods.openFolder'))}</button>`;
  }

  function draw() {
    const running = status.state === 'running';
    const enabled = snap.mods.filter((m) => state.enabled[m.name]).length;
    const dirty = changeCount();
    const pending = snap.mods.some((m) => m.pending_rebuild);
    const rebuild = pending || exefsChanged() || exefsNotice;
    el.innerHTML = `
      <div class="page">
        <div class="mods-header">
          <div>
            <h1>${esc(t('mods.title'))}</h1>
            <p class="mods-subtitle">${esc(t('mods.subtitle'))}</p>
          </div>
          <div class="mods-pills">
            <span class="mod-chip cat">${esc(t('mods.enabledCount', { enabled, total: snap.mods.length }))}</span>
          </div>
        </div>
        <div class="mods-toolbar">
          <div class="mods-toolbar-group">${addButtons(running)}</div>
          <div class="mods-toolbar-group">
            <button class="btn sm quiet" id="mods-refresh">${icon('refresh-cw')}${esc(t('mods.refresh'))}</button>
          </div>
        </div>
        ${running ? `<div class="banner info">${icon('info')}<div>${esc(t('mods.running'))}</div></div>` : ''}
        ${rebuild ? `<div class="banner warn">${icon('triangle-alert')}<div>${esc(t('mods.rebuildBanner'))}</div><button class="btn sm" data-go-setup>${icon('hammer')}${esc(t('mods.rebuildAction'))}</button></div>` : ''}
        ${!snap.mods.length
          ? `<div class="banner info">${icon('info')}<div>${esc(t('mods.emptyBefore'))}<code>${esc(snap.mods_dir)}</code>${esc(t('mods.emptyAfter'))}
              <div class="row wrap" style="margin-top: var(--space-3)">${addButtons(running)}</div>
              <p class="faint" style="margin-top: var(--space-2)">${esc(t('mods.emptyHint'))}</p>
            </div></div>`
          : `<div class="mod-list">${state.order.map((name, i) => {
              const m = byName(name);
              return m ? modCard(m, i) : '';
            }).join('')}</div>`}
        <div class="savebar">
          <span class="dim">${esc(barText(dirty))}</span>
          <div class="row">
            <button class="btn quiet" id="mods-revert" ${dirty ? '' : 'disabled'}>${icon('undo-2')}${esc(t('common.revert'))}</button>
            <button class="btn primary" id="mods-save" ${dirty ? '' : 'disabled'}>${icon('save')}${esc(t('common.save'))}</button>
          </div>
        </div>
      </div>`;
    refreshIcons();
    bind();
  }

  function move(index, delta) {
    if (!Number.isInteger(index) || !editable(state.order[index])) return;
    const j = neighborIndex(index, delta);
    if (j < 0) return;
    [state.order[index], state.order[j]] = [state.order[j], state.order[index]];
    draw();
  }

  async function addFolder() {
    if (status.state === 'running') return;
    let source;
    try {
      source = await api('pick_folder', { title: t('mods.pickTitle'), start: null });
    } catch (e) {
      toast(errText(e), 'error');
      return;
    }
    if (!source) return;
    try {
      const prevExefs = exefsNames(snap);
      adopt(await api('install_mod_folder', { source }), true);
      if (!sameNames(prevExefs, exefsNames(snap))) exefsNotice = true;
      toast(t('mods.added'), 'ok');
      draw();
    } catch (e) {
      toast(errText(e), 'error');
    }
  }

  async function refresh() {
    try {
      const next = await api('list_mods');
      const keep = changeCount() > 0;
      const prevExefs = exefsNames(snap);
      adopt(next, keep);
      if (!sameNames(prevExefs, exefsNames(snap))) exefsNotice = true;
      draw();
    } catch (e) {
      toast(errText(e), 'error');
    }
  }

  async function save() {
    if (!changeCount()) return;
    const touched = exefsChanged();
    try {
      adopt(await api('save_mods_state', payload()), false);
      if (touched) exefsNotice = true;
      toast(t('mods.saved'), 'ok');
      draw();
    } catch (e) {
      toast(errText(e), 'error');
    }
  }

  function bind() {
    el.querySelectorAll('[data-add]').forEach((b) => b.addEventListener('click', addFolder));
    el.querySelectorAll('[data-open-dir]').forEach((b) =>
      b.addEventListener('click', () => api('open_mods_dir').catch((e) => toast(errText(e), 'error'))),
    );
    el.querySelector('#mods-refresh')?.addEventListener('click', refresh);
    el.querySelectorAll('[data-go-setup]').forEach((b) => b.addEventListener('click', () => ctx.go('setup')));
    el.querySelectorAll('[data-up]').forEach((b) => b.addEventListener('click', () => move(parseInt(b.dataset.up, 10), -1)));
    el.querySelectorAll('[data-down]').forEach((b) => b.addEventListener('click', () => move(parseInt(b.dataset.down, 10), 1)));
    el.querySelectorAll('[data-open]').forEach((b) =>
      b.addEventListener('click', () => api('open_mod_folder', { name: b.dataset.open }).catch((e) => toast(errText(e), 'error'))),
    );
    el.querySelectorAll('[data-toggle]').forEach((c) =>
      c.addEventListener('change', () => {
        state.enabled[c.dataset.toggle] = c.checked;
        draw();
      }),
    );
    el.querySelector('#mods-revert')?.addEventListener('click', () => {
      state = { order: [...savedState.order], enabled: { ...savedState.enabled } };
      draw();
    });
    el.querySelector('#mods-save')?.addEventListener('click', save);
  }

  ctx.onStatus((s) => {
    status = s;
    draw();
  });
  adopt(initial, false);
  draw();
}
