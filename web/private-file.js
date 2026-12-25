import { protectedClipboard } from './clipboard-data.js';
import { bytePump, checkTransfer } from './private-bytes.js';

const LIMIT = 64 * 1024 * 1024;
const unavailable = 'File sharing unavailable';
const unknown = 'Save status unknown. Check the destination before retrying';
const interrupted = 'Transfer interrupted';
const validName = name => typeof name === 'string' && name && name !== '.' && name !== '..' &&
  !/[\/\\:\x00-\x1f\x7f-\x9f]/.test(name) && new TextEncoder().encode(name).length <= 180;

function element(tag, text, className) {
  const el = document.createElement(tag);
  if (text) el.textContent = text;
  if (className) el.className = className;
  return el;
}

function button(text, click) {
  const b = element('button', text);
  b.type = 'button';
  b.onclick = click;
  return b;
}

export function privateFile(api) {
  const find = id => api.root.querySelector('#' + id);
  const panel = find('transferQueue');
  const list = find('transferQueueList');
  const toggle = find('transferQueueToggle');
  const allowed = api.supported && api.granted && api.files;
  const waiting = [], history = [], urls = new Map();
  let epoch = 0, active, receipt, listing, closed = false, buffered = 0;
  const live = () => allowed && !closed && epoch && api.epoch() === epoch;
  const controls = element('div', '', 'tqRow');
  const actions = element('div', '', 'tqTop');
  const status = element('span', '', 'tqMeta');
  status.role = 'status';
  const offers = element('div');
  controls.append(actions, status);
  list.append(controls, offers);
  find('transferQueueTitle').textContent = 'Files · Downloads/TailRemote';

  function expand() {
    panel.hidden = false;
    panel.classList.remove('collapsed');
    toggle.setAttribute('aria-expanded', 'true');
  }
  toggle.onclick = () => {
    const collapsed = panel.classList.toggle('collapsed');
    toggle.setAttribute('aria-expanded', String(!collapsed));
    toggle.setAttribute('aria-label', collapsed ? 'Expand' : 'Collapse');
  };
  const open = button('Files', () => {
    if (!panel.hidden && !panel.classList.contains('collapsed')) { panel.hidden = true; return; }
    expand();
    if (!allowed) status.textContent = api.supported ? 'File sharing not permitted' : unavailable;
    else refresh();
  });
  api.toolbar.append(open);
  open.disabled = allowed;

  function clearListing() {
    clearTimeout(listing?.retry);
    clearTimeout(listing?.timeout);
    listing = undefined;
    offers.replaceChildren();
  }
  function refresh() {
    if (!live() || listing) return;
    // Keep begin IDs ordered if the byte pump is still waiting for credit.
    if (active || receipt) { status.textContent = 'Transfer busy'; return; }
    clearListing();
    status.textContent = 'Checking offers…';
    const id = api.nextID('file');
    listing = {id, timeout:setTimeout(() => {
      clearListing();
      status.textContent = 'Could not read file';
      run();
    }, 10000)};
    function send() {
      if (live() && !api.send('file', epoch, id, 'offers', {})) listing.retry = setTimeout(send, 16);
    }
    send();
  }
  function showOffers({op,body}) {
    clearListing();
    status.textContent = 'Could not read file';
    const items = body.value?.offers;
    if (op !== 'done') return;
    if (body.ok === false && typeof body.error === 'string') { status.textContent = body.error; return; }
    if (body.ok !== true || !Array.isArray(items) || items.length > 8 ||
        !items.every(item => validName(item?.name) && (typeof item.error === 'string' ||
          (/^[0-9a-f]{32}$/.test(item.token) && Number.isSafeInteger(item.size) && item.size >= 0)))) return;
    status.textContent = items.length ? 'Host offers' : 'No files offered';
    for (const item of items) {
      const row = element('div', '', 'tqRow');
      row.append(element('bdi', item.name, 'tqTitle'));
      if (item.error || item.size > LIMIT) row.append(element('span', item.error || 'File too large', 'tqMeta'));
      else {
        const get = button('Download', () => {
          if (enqueue(item)) row.remove();
        });
        row.append(element('span', item.size + ' bytes', 'tqMeta'), get);
      }
      offers.append(row);
    }
  }

  function release(job) {
    if (job.bytes) buffered -= job.size;
    job.bytes = job.file = job.pump = null;
  }
  function finish(job, text, success = false) {
    if (job === active) active = undefined;
    if (job === receipt) receipt = undefined;
    release(job);
    job.meta.textContent = text;
    job.row.classList.add(success ? 'status-done' : 'status-error');
    job.cancel.remove();
    if (success) job.fill.style.transform = 'scaleX(1)';
    history.push(job.row);
    if (history.length > 12) history.shift().remove();
    run();
  }
  function revoke(url) {
    URL.revokeObjectURL(url);
    clearTimeout(urls.get(url));
    urls.delete(url);
  }
  const saves = new Set();
  function ready(job) {
    active = receipt = undefined;
    job.committing = false;
    job.cancel.disabled = false;
    job.pump = null;
    saves.add(job);
    job.meta.textContent = 'Ready to save';
    const save = button('Save', () => {
      if (!live() || !saves.has(job)) return;
      try {
        const a = element('a');
        a.download = job.name;
        a.href = URL.createObjectURL(new Blob([job.bytes], {type:'application/octet-stream'}));
        urls.set(a.href, setTimeout(() => revoke(a.href), 30000));
        a.click();
        saves.delete(job);
        save.remove();
        finish(job, 'Download started', true);
      } catch { job.meta.textContent = 'Could not save file'; }
    });
    job.save = save;
    job.row.append(save);
    run();
  }
  const paused = new Set();
  function cancel(job) {
    if (paused.delete(job)) { finish(job, 'Canceled'); return; }
    if (job === active) {
      if (!job.committing) job.pump.cancel();
      return;
    }
    if (saves.delete(job)) job.save.remove();
    else {
      const index = waiting.indexOf(job);
      if (index < 0) return;
      waiting.splice(index, 1);
    }
    finish(job, 'Canceled');
  }
  function enqueue({name,size,token,file}) {
    if (!live()) return false;
    if (!validName(name)) { status.textContent = 'Invalid filename'; return false; }
    if (size > LIMIT) { status.textContent = 'File too large'; return false; }
    if (waiting.length + saves.size >= 16) { status.textContent = 'Transfer queue full'; return false; }
    const row = element('div', '', 'tqRow');
    const top = element('div', '', 'tqTop');
    const track = element('div', '', 'tqTrack');
    const fill = element('div', '', 'tqFill');
    const meta = element('span', 'Queued', 'tqMeta');
    const job = {name,size,token,file,row,fill,meta};
    job.cancel = button('Cancel', () => cancel(job));
    job.cancel.className = 'tqCancel';
    top.append(element('span', file ? 'Upload' : 'Download', 'tqBadge'), element('bdi', name, 'tqTitle'), job.cancel);
    track.append(fill);
    row.append(top, track, meta);
    list.insertBefore(row, offers.nextSibling);
    waiting.push(job);
    run();
    return true;
  }

  function saved(job, value) {
    finish(job, typeof value.name === 'string' ? 'Saved as ' + value.name : unknown, typeof value.name === 'string');
  }
  function reconcile(job) {
    active = undefined;
    receipt = job;
    job.file = null;
    job.meta.textContent = job.token ? 'Checking download…' : 'Checking save…';
    if (live()) job.pump = checkTransfer({api, lane:'file', epoch, id:job.id,
      complete: value => job.token ? ready(job) : saved(job, value),
      fail: error => finish(job, ['timeout','invalid'].includes(error.code) ? (job.token ? interrupted : unknown) : error.message),
    });
  }
  const transport = {...api, send(lane, generation, id, op, body) {
    // The shared pump normally cancels on timeout. Once the terminal
    // request was sent, only ask for its receipt.
    if (op === 'cancel' && active?.id === id && active.committing) return true;
    if (!api.send(lane, generation, id, op, body)) return false;
    if ((op === 'end' || op === 'finish') && active?.id === id) {
      active.committing = true;
      active.cancel.disabled = true;
      active.meta.textContent = op === 'end' ? 'Saving…' : 'Checking download…';
    }
    return true;
  }};
  function run() {
    if (!live() || active || receipt || listing || !waiting.length) return;
    const job = active = waiting.shift();
    const {file,name,size,token} = job;
    if (!file) {
      if (size > LIMIT - buffered) { waiting.unshift(job); active = undefined; job.meta.textContent = 'Save previous download first'; return; }
      try { job.bytes = new Uint8Array(size); buffered += size; }
      catch { finish(job, 'Could not save file'); return; }
    }
    job.id = api.nextID('file');
    job.meta.textContent = 'Starting…';
    job.pump = bytePump({api:transport, lane:'file', epoch, id:job.id, size,
      read: file ? async (offset, length) => {
        const bytes = new Uint8Array(await file.slice(offset, offset + length).arrayBuffer());
        if (bytes.length !== length) throw Error('Could not read file');
        return bytes;
      } : undefined,
      write: (offset, bytes) => job.bytes.set(bytes, offset),
      consume() {},
      progress(next) {
        job.meta.textContent = next + ' / ' + size + ' bytes';
        job.fill.style.transform = 'scaleX(' + next / size + ')';
      },
      complete: value => file ? saved(job, value) : ready(job),
      fail(error) {
        if (job.committing && ['timeout','invalid'].includes(error.code)) reconcile(job);
        else finish(job, error.code === 'timeout' ? interrupted :
          typeof error.code === 'string' ? error.message : 'Could not read file');
      },
    });
    job.pump.start(file ? 'put' : 'get', file ? {name,size} : {token});
  }

  const picker = element('input');
  picker.type = 'file';
  picker.multiple = picker.hidden = true;
  let pickerEpoch;
  const choose = button('Upload', () => {
    if (!live()) return;
    pickerEpoch = epoch;
    picker.click();
  });
  const refreshButton = button('Refresh', refresh);
  function upload(files) {
    if (!live()) return;
    expand();
    for (const file of files) {
      if (!enqueue({name:file.name, size:file.size, file})) break;
    }
  }
  picker.onchange = () => {
    if (pickerEpoch === epoch) upload(picker.files);
    picker.value = '';
  };
  if (allowed) actions.append(choose, refreshButton, picker);
  // Accept actual user-pasted File objects here, never URI lists or host
  // clipboard paths. The destination stays the ordinary upload directory.
  const paste = element('textarea');
  paste.placeholder = 'Paste files or images here';
  paste.hidden = true;
  if (allowed && api.clipboard) {
    actions.append(button('Paste files', () => {
      if (!live()) return;
      paste.hidden = false;
      paste.focus();
    }));
    controls.append(paste);
    paste.onblur = () => { paste.hidden = true; paste.value = ''; };
    paste.onpaste = event => {
      event.preventDefault();
      event.stopPropagation();
      const data = event.clipboardData;
      if (!live() || paste.hidden) return;
      if (!data) status.textContent = 'Could not read clipboard';
      else if (protectedClipboard(data.types)) {
        status.textContent = 'Protected clipboard content cannot be shared';
      } else if (data.files.length) upload(data.files);
      else status.textContent = 'No files to paste';
      paste.blur();
    };
  }
  function drop(event) {
    event.preventDefault();
    if (event.type === 'drop' && live()) {
      if (Array.from(event.dataTransfer.items).some(item => item.webkitGetAsEntry?.()?.isDirectory)) {
        expand();
        status.textContent = 'Choose individual files';
      } else upload(event.dataTransfer.files);
    }
  }
  api.stage.addEventListener('dragover', drop);
  api.stage.addEventListener('drop', drop);
  function interrupt(job, reason) {
    if (reason !== 'route') { finish(job, interrupted); return; }
    release(job);
    job.cancel.disabled = false;
    job.meta.textContent = interrupted;
    paused.add(job);
  }
  function reset(reason) {
    epoch = 0;
    open.disabled = allowed;
    clearListing();
    if (allowed) status.textContent = 'Waiting for desktop';
    pickerEpoch = 0;
    receipt?.pump?.reset();
    if (receipt?.token) finish(receipt, interrupted);
    paste.blur();
    if (reason !== 'route') {
      for (const job of paused) finish(job, interrupted);
      paused.clear();
    }
    if (active) {
      const job = active;
      active = undefined;
      job.pump.reset();
      if (job.committing && !job.token) reconcile(job);
      else interrupt(job, reason);
    }
    for (const job of waiting.splice(0)) interrupt(job, reason);
    for (const job of saves) {
      job.save.remove();
      finish(job, interrupted);
    }
    saves.clear();
    for (const url of urls.keys()) revoke(url);
    picker.value = '';
  }
  return {
    presented(next) {
      if (closed || !allowed) return;
      for (const job of paused) finish(job, interrupted);
      paused.clear();
      epoch = next;
      if (pickerEpoch === undefined) pickerEpoch = next;
      open.disabled = false;
      status.textContent = '';
      if (receipt) reconcile(receipt);
      else if (!panel.hidden) refresh();
    },
    receive(msg) {
      if (!live() || msg.lane !== 'file' || msg.epoch !== epoch) return;
      if (msg.id === listing?.id) { showOffers(msg); run(); return; }
      return (receipt || active)?.pump?.receive(msg);
    },
    reset,
    close() {
      closed = true;
      reset();
      if (receipt) finish(receipt, unknown);
      api.stage.removeEventListener('dragover', drop);
      api.stage.removeEventListener('drop', drop);
      toggle.onclick = null;
      open.remove();
      list.replaceChildren();
      panel.hidden = true;
    },
  };
}
