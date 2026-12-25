import { privateAux } from './private-aux.js';
import { api, privateTransport } from './api.js';
import { setAudioOffer } from './codec.js';
import { resolveOfferMaxSize, sameOfferMaxSize, viewerMatchTarget } from './display-mode.js';
import { installDisplaySwitcher } from './display-switcher.js';
import { initLanguage, onLanguageChange, t } from './i18n.js';
import { createZoom, createDesktopView } from './zoom.js';
import { installInput } from './input.js';
import { installTransfer } from './transfer.js';
import { installMobileUI } from './mobile-ui.js';
import { privateStreamPanel } from './panel-stream.js';
import { installPanels, showDisplayChooser } from './panels.js';
import { $, initOverlay } from './overlay.js';
import { codecName, initSession, privateVideo } from './session.js';

function measureViewerHz() {
  return new Promise((resolve) => {
    let done = false;
    const finish = (hz) => {
      if (done) return;
      done = true;
      resolve(hz);
    };
    const fallback = setTimeout(() => finish(60), 400);
    const deltas = [];
    let last = 0;
    const step = (now) => {
      if (done) return;
      if (last) deltas.push(now - last);
      last = now;
      if (deltas.length < 14) {
        requestAnimationFrame(step);
        return;
      }
      clearTimeout(fallback);
      deltas.sort((a, b) => a - b);
      const median = deltas[Math.floor(deltas.length / 2)];
      const hz = median > 0 ? 1000 / median : 60;
      finish(hz >= 110 ? 120 : hz >= 82 ? 90 : 60);
    };
    requestAnimationFrame(step);
  });
}

const DEFAULTS = {
  codec: 'auto',
  dataSaver: false,
  audio: true,
  touch: 'mouse',
  view: 'fit',
  hud: false,
  hdr: false,
};

function viewerInput(options) {
  return installInput({ touchCursor: $('touchCursor'), softKeyboard: $('softKeyboard'), ...options });
}

function viewerSwitcher(options) {
  return installDisplaySwitcher({
    container: $('displaySwitcher'), items: $('displaySwitcherItems'),
    moreButton: $('displayMoreButton'), ...options,
  });
}

const privateTemplate = $('tailcatViewer');
if (!privateTemplate) startViewer();

export function openPrivateViewer(send, fail, disconnect, grant, upgrade, trySend, active = () => true, inputReady) {
  const transport = privateTransport(send, fail, () => {
    title.textContent = 'Display result unknown. Checking host…';
    if (!panel.open) panel.show();
    synchronize(route.textContent);
  });
  const style = document.createElement('link');
  style.rel = 'stylesheet';
  style.href = './web/style.css';
  style.onerror = () => fail('load');
  document.head.append(style);
  const root = privateTemplate.content.querySelector('#viewer').cloneNode(true);
  root.classList.remove('booting');
  root.classList.add('chooser', 'private');
  document.body.classList.add('view-mode');
  document.body.append(root);
  const panel = $('panel');
  const title = document.createElement('h2');
  title.textContent = 'Displays';
  const permissions = document.createElement('p');
  permissions.className = 'sub';
  function showGrants(caps) {
    const rights = [grant.control ? 'Control permitted' : 'Keyboard and pointer off',
      grant.pinned ? 'One display permitted' : 'All displays permitted'];
    if (caps?.v === 1) {
      rights.push(caps.audio ? 'Sound permitted' : 'Sound not permitted',
        caps.clipboard ? 'Clipboard permitted' : 'Clipboard not permitted',
        caps.files ? 'File sharing permitted' : 'File sharing not permitted');
    } else rights.push('Sound, clipboard and file sharing unavailable. Update the host.');
    permissions.textContent = rights.join(' · ');
  }
  panel.prepend(title, permissions);
  const end = document.createElement('button');
  end.textContent = 'Disconnect';
  end.onclick = disconnect;
  panel.append(end);
  $('panelContent').textContent = 'Reading displays…';
  panel.show();
  const stage = $('stage');
  const video = $('screen');
  const touchViewer = matchMedia('(pointer: coarse)').matches || navigator.maxTouchPoints > 0;
  document.body.classList.toggle('touch-mode', touchViewer);
  let zoom;
  const prefs = { touch: 'mouse', dataSaver: false, hud: false };
  let input, host, mobile;
  const toolbar = $('toolbar');
  const aux = privateAux({
    root, toolbar, stage, active, control: grant.control,
  }, trySend, fail);
  const media = privateVideo(video, send, fail, grant.control, () => input?.releaseAll(false), aux, active);
  function initializeInput() {
    if (input) return;
    zoom = touchViewer ? createZoom(stage, video) : createDesktopView(stage, video, $('desktopExtent'), () => 1);
    input = viewerInput({
      ...aux.inputHooks(), inputReady,
      stage, zoom, touchViewer,
      getHost: () => host, mode: () => prefs.touch, getSwapCtrlCmd: () => false,
      // Linux repeats held keys. Ignore repeats before tracking a down, even after a route reset.
      acceptKey: (code, repeat) => !repeat && window.supportsPrivateKey(code),
      send: media.input, cancelPending: media.cancelPending,
    });
    mobile = installMobileUI({
      touchViewer: touchViewer && grant.control, zoom, input, getHost: () => host, getPrefs: () => prefs,
      save() {}, closePanel: () => panel.close(), restoreStageFocus: () => stage.focus(),
    });
  }
  $('mouseButton').hidden = !grant.control || !touchViewer;
  for (const id of ['sound', 'pinBarButton', 'revealBar', 'connection']) $(id).hidden = true;
  const route = document.createElement('span');
  route.className = 'privateRoute';
  route.textContent = 'Relay';
  toolbar.prepend(route);
  let timer, switching = false, selected, nonce = 0, syncing, syncTimer, refreshID = 0;
  video.addEventListener('playing', upgrade, { once: true });
  let current, readout, disposeModes, mutating = false;
  const hud = $('statsHud');
  const switcher = viewerSwitcher({
    toolbar, getHost: () => host, getDisplay: () => selected,
    onSelectDisplay: selectDisplay, onOpenPanel: openDisplays, onClosePanel: closePanel,
    restoreStageFocus: () => stage.focus(), getMoreLabel: () => 'Displays',
  });
  function closePanel() {
    disposeModes?.();
    clearTimeout(timer);
    refreshID++;
    panel.close();
    stage.focus();
  }
  function openDisplays() {
    if (panel.open && panel.dataset.kind === 'display') return closePanel();
    title.textContent = 'Displays';
    refresh();
  }
  function switchFailed(cause) {
    const message = 'Could not switch display';
    chooser(!cause || cause.startsWith(message) ? cause || message : message + '. ' + cause);
  }
  function chooser(message) {
    media.clear();
    current = selected = null;
    root.classList.add('chooser');
    title.textContent = 'Displays';
    panel.append(end);
    clearTimeout(timer);
    refresh(message);
  }
  $('displayButton').setAttribute('aria-label', 'Displays');
  $('qualityButton').setAttribute('aria-label', 'Stream');
  $('displayButton').onclick = openDisplays;
  $('full').hidden = !document.fullscreenEnabled;
  $('full').onclick = () => document.fullscreenElement ? document.exitFullscreen() : root.requestFullscreen();
  stage.addEventListener('pointerdown', () => { if (panel.open) closePanel(); });
  $('qualityButton').onclick = () => {
    if (!input) return;
    if (panel.open && panel.dataset.kind === 'stream') return closePanel();
    clearTimeout(timer);
    refreshID++;
    disposeModes?.();
    title.textContent = 'Stream';
    panel.dataset.kind = 'stream';
    panel.setAttribute('aria-label', 'Stream');
    readout = privateStreamPanel($('panelContent'), prefs, zoom, async dataSaver => {
      if (syncing || switching || !current) throw Error('Selection changed');
      const stats = await transport.call('stream', { ...current, dataSaver });
      prefs.dataSaver = stats.fps === 30;
    }, hud);
    if (!panel.open) panel.show();
  };
  let lastFrames = 0, lastTime = performance.now();
  const statsTimer = setInterval(() => {
    const frames = video.getVideoPlaybackQuality().totalVideoFrames;
    const now = performance.now();
    const fps = Math.max(0, Math.round((frames - lastFrames) * 1000 / (now - lastTime)));
    lastFrames = frames;
    lastTime = now;
    const text = 'H.264 · ' + video.videoWidth + ' × ' + video.videoHeight + ' · ' + fps + ' fps';
    $('statsHudText').textContent = text;
    if (readout?.isConnected) readout.textContent = text;
  }, 1000);
  async function mutate(op, body) {
    if (switching || syncing || mutating) return;
    mutating = true;
    clearTimeout(timer);
    refreshID++;
    const affected = selected && selected.id === body.displayID;
    if (affected) {
      media.clear();
      selected = current = null;
    }
    for (const button of $('panelContent').querySelectorAll('button')) button.disabled = true;
    let next;
    try {
      next = await transport.call(op, body);
      if (!root.isConnected) return;
      if (op === 'remove') {
        if (affected) chooser();
        else refresh();
        return;
      }
      host.displays = [...host.displays.filter(d => d.id !== next.id), next];
    } catch (error) {
      if (root.isConnected) {
        if (affected) chooser(error.message);
        else refresh(error.message);
      }
      return;
    } finally { mutating = false; }
    await selectDisplay(next);
  }
  async function selectDisplay(display) {
    if (switching || syncing || mutating) return;
    if (!window.VideoDecoder || !window.EncodedVideoChunk || !HTMLCanvasElement.prototype.captureStream ||
        !video.requestVideoFrameCallback) return fail('decode_failed');
    switching = true;
    refreshID++;
    clearTimeout(timer);
    media.clear();
    try {
      const selection = await transport.call('select', {displayID: display.id});
      if (!root.isConnected) return;
      selected = display;
      current = {sessionID: selection.sessionID, epoch: selection.epoch};
      prefs.dataSaver = false;
      switcher.refresh();
      $('displayButton').title = display.name;
      disposeModes?.();
      media.start(selection);
      panel.close();
      root.classList.remove('chooser');
      toolbar.append(end);
      mobile.refreshTouchMode();
      $('stage').focus();
    } catch (error) {
      if (root.isConnected) switchFailed(error.message);
    } finally { switching = false; }
  }
  async function refresh(message) {
    const generation = ++refreshID;
    clearTimeout(timer);
    try {
      const status = await transport.call('status');
      if (!root.isConnected || generation !== refreshID) return;
      aux.configure(status.aux);
      if (!root.isConnected) return;
      showGrants(status.aux);
      initializeInput();
      host = status;
      switcher.refresh();
      title.textContent = 'Displays';
      disposeModes?.();
      disposeModes = showDisplayChooser(panel, host.displays, message, selectDisplay, selected?.id, host, mutate);
    } catch (error) {
      if (!root.isConnected || generation !== refreshID) return;
      disposeModes?.();
      const failure = message && !message.includes(error.message)
        ? message + '. ' + error.message : message || error.message;
      showDisplayChooser(panel, [], failure);
    }
    if (root.isConnected && !switching) timer = setTimeout(() => refresh(message), 3000);
  }
  // Install the close handler before a synchronous send failure can revoke us.
  queueMicrotask(() => {
    if (root.isConnected) refresh().catch(() => fail('read_failed'));
  });
  function synchronize(label) {
    media.clear('route');
    transport.pause();
    syncing = true;
    route.textContent = label;
    clearTimeout(syncTimer);
    syncTimer = setTimeout(() => fail('read_failed'), 12000);
    if (label !== 'Reconnecting…') send(JSON.stringify({ t: 'sync', nonce: ++nonce }));
  }
  return {
    route: synchronize,
    receive(msg) {
      if (msg.t === 'aux') return aux.receive(msg);
      if (msg.t === 'display_lost') {
        if (!switching) switchFailed(msg.error);
        return;
      }
      if (msg.t !== 'sync') return transport.receive(msg);
      if (!syncing || msg.nonce !== nonce) return;
      syncing = false;
      clearTimeout(syncTimer);
      transport.resume(msg);
      if (!switching && selected) {
        if (selected.id !== msg.displayID) return switchFailed();
        current.epoch = msg.epoch;
        media.start(msg);
      }
    },
    video: media.video,
    close() {
      clearTimeout(timer);
      clearTimeout(syncTimer);
      clearInterval(statsTimer);
      disposeModes?.();
      transport.close();
      aux.close();
      media.clear();
      video.removeEventListener('playing', upgrade);
      document.body.classList.remove('view-mode', 'touch-mode');
      root.remove();
      style.onerror = null;
      style.remove();
    },
  };
}

function startViewer() {
  initLanguage();
  document.body.classList.add('view-mode');
  const video = $('screen');
  const touchViewer =
    matchMedia('(pointer: coarse)').matches ||
    (navigator.maxTouchPoints > 0 && matchMedia('(max-width: 1024px)').matches && !matchMedia('(pointer: fine)').matches);
  const phoneViewer = touchViewer && Math.min(screen.width, screen.height) < 600;
  document.body.classList.toggle('touch-mode', touchViewer);
  $('viewer').hidden = false;
  $('viewer').classList.remove('booting');
  const stage = $('stage');
  const toolbar = $('toolbar');
  const panel = $('panel');
  let host, display, prefs, input, panels, transfer, displaySwitcher, session, overlay;
  let hideTimer;
  let viewerHz = 60;
  let selectionGeneration = 0;

  const getHost = () => host;
  const getDisplay = () => display;
  const syncCursorBaked = () => {
    stage.classList.toggle('cursor-baked', !touchViewer && Boolean(display?.cursorBaked));
  };
  const setDisplay = (next) => {
    display = next;
    syncCursorBaked();
    displaySwitcher?.refresh();
  };
  const getPrefs = () => prefs;
  let swapCtrlCmd = false;
  try {
    swapCtrlCmd = localStorage.getItem('tailremote.swapCtrlCmd') === '1';
  } catch {}
  const getSwapCtrlCmd = () => swapCtrlCmd;
  const setSwapCtrlCmd = (enabled) => {
    swapCtrlCmd = Boolean(enabled);
    try {
      localStorage.setItem('tailremote.swapCtrlCmd', swapCtrlCmd ? '1' : '0');
    } catch {}
    input?.releaseAll?.();
  };
  const getCurrent = () => session?.current;
  const beginSelection = () => ++selectionGeneration;
  const getSelectionGeneration = () => selectionGeneration;
  const isSelectionCurrent = (generation) => generation === selectionGeneration;

  function availableFps() {
    const rawHost = Number(display?.refreshRate) || 60;
    const hostHz = rawHost >= 110 ? 120 : rawHost >= 82 ? 90 : 60;
    const cap = Math.min(hostHz, viewerHz);
    return [30, 60, 90, 120].filter((f) => f <= cap);
  }
  function streamMode(p = prefs) {
    const dataSaver = Boolean(p?.dataSaver);
    const tiers = availableFps();
    return {
      fps: dataSaver ? 30 : tiers[tiers.length - 1] || 60,
      maxBitrateMbps: dataSaver ? 3 : null,
    };
  }

  const viewerHzReady = measureViewerHz().then((hz) => {
    viewerHz = hz;
    if (display && prefs && !prefs.dataSaver) {
      const nextFps = streamMode(prefs).fps;
      if (nextFps > prefs.fps) {
        prefs.fps = nextFps;
        refreshBadges();
        const cur = getCurrent();
        if (cur?.id && cur.pc?.connectionState === 'connected') {
          api('/api/sessions/' + encodeURIComponent(cur.id) + '/stream', 'POST', {
            fps: nextFps,
            updateBitrate: true,
            maxBitrateMbps: null,
          }).catch(() => {});
        }
      }
    }
    return hz;
  });

  const prefKey = () => 'tailremote.display.' + display.id;
  function save() {
    if (!display || !prefs) return;
    try {
      localStorage.setItem(prefKey(), JSON.stringify(prefs));
    } catch {}
  }
  const setLabel = (id, text) => {
    const el = $(id);
    const label = el.querySelector('.btnLabel');
    if (label) label.textContent = text;
    else el.textContent = text;
  };

  function refreshBadges() {
    if (!display || !prefs) return;
    const isWin = host?.platform === 'windows';
    const target = viewerMatchTarget(host?.platform);
    const curW = isWin ? (display.pixelWidth || display.width) : display.width;
    const curH = isWin ? (display.pixelHeight || display.height) : display.height;
    const mismatch = !phoneViewer && (curW !== target.width || curH !== target.height);
    $('displayMismatchDot').hidden = !mismatch;
    setLabel('qualityButton', prefs.dataSaver ? t('panel.dataSaver') : t('panel.auto'));
    $('qualityButton').title = t('toolbar.streamTitle');
  }

  function restoreStageFocus(expectedEl) {
    if (panel.open || !$('connection').hidden) return;
    const active = document.activeElement;
    if (
      !active ||
      active === document.body ||
      active === document.documentElement ||
      (expectedEl && (active === expectedEl || expectedEl.contains?.(active)))
    ) {
      stage.focus({ preventScroll: true });
    }
  }

  function refreshSound() {
    if (!prefs) return;
    const active = prefs.audio && !video.muted;
    setLabel('sound', t('toolbar.sound'));
    $('sound').setAttribute('aria-pressed', String(active));
    $('sound').title = active ? t('toolbar.mute') : t('toolbar.unmute');
  }

  $('sound').onclick = async () => {
    const activeSession = getCurrent();
    if (!prefs || !activeSession?.id) return;
    const enable = !(prefs.audio && !video.muted);
    prefs.audio = enable;
    save();
    video.muted = !enable;
    refreshSound();
    if (!enable) {
      restoreStageFocus($('sound'));
      return;
    }
    const sound = $('sound');
    sound.title = t('toolbar.sound');
    const playing = video.play().then(() => null, (error) => error);
    try {
      if (!activeSession.audio) {
        sound.disabled = true;
        activeSession.pc.addTransceiver('audio', { direction: 'recvonly' });
        await setAudioOffer(activeSession.pc);
        const answer = await api('/api/sessions/' + encodeURIComponent(activeSession.id) + '/audio', 'POST', {
          sdp: activeSession.pc.localDescription.sdp,
        });
        if (getCurrent() !== activeSession) return;
        await activeSession.pc.setRemoteDescription({ type: 'answer', sdp: answer.sdp });
        activeSession.audio = true;
      }
      const playbackError = await playing;
      if (playbackError) throw playbackError;
    } catch (error) {
      if (getCurrent() !== activeSession) return;
      video.muted = true;
      prefs.audio = false;
      save();
      refreshSound();
      sound.title = t('toolbar.unmute');
    } finally {
      if (getCurrent() === activeSession) sound.disabled = false;
      restoreStageFocus(sound);
    }
  };

  // Hide the toolbar fullscreen toggle in macOS standalone --app= windows; keep it on Windows.
  const isMacClient = /Mac/i.test(navigator.platform || navigator.userAgent) && !/iPhone|iPad|iPod/i.test(navigator.userAgent);
  const isMacStandalone = () =>
    isMacClient &&
    window.matchMedia('(display-mode: standalone), (display-mode: minimal-ui), (display-mode: window-controls-overlay)').matches;
  const isOsFullscreen = () =>
    !document.fullscreenElement &&
    (window.matchMedia('(display-mode: fullscreen)').matches ||
      (window.innerWidth >= screen.width - 2 && window.innerHeight >= screen.availHeight - 2));
  const syncFullscreenButton = () => {
    const active = Boolean(document.fullscreenElement);
    const hideFull = !document.fullscreenEnabled || isMacStandalone() || (!active && isOsFullscreen());
    setLabel('full', active ? t('toolbar.exitFullscreen') : t('toolbar.fullscreen'));
    $('full').dataset.fullscreen = String(active);
    $('full').hidden = hideFull;
    const prev = $('full').previousElementSibling;
    if (prev?.classList.contains('divider')) prev.hidden = hideFull;
  };
  document.addEventListener('fullscreenchange', () => {
    const active = Boolean(document.fullscreenElement);
    syncFullscreenButton();
    refreshBadges();
    if (active) navigator.keyboard?.lock?.()?.catch?.(() => {});
    else {
      navigator.keyboard?.unlock?.();
      input?.releaseAll?.();
    }
  });
  const onViewportChange = () => {
    syncFullscreenButton();
    refreshBadges();
  };
  window.addEventListener('resize', onViewportChange);
  screen?.orientation?.addEventListener?.('change', onViewportChange);
  syncFullscreenButton();
  $('full').onclick = async () => {
    if (document.fullscreenElement) await document.exitFullscreen();
    else if (!isMacStandalone() && !isOsFullscreen()) await $('viewer').requestFullscreen();
    stage.focus({ preventScroll: true });
  };

  let hasPlayedFirstFrame = false;
  let initialHideUntil = 0;
  let toolbarPinned = localStorage.getItem('tailremote.pinBar') === '1';
  function refreshPin() {
    const btn = $('pinBarButton');
    btn.setAttribute('aria-pressed', String(toolbarPinned));
    btn.title = toolbarPinned ? t('toolbar.unpinTitle') : t('toolbar.pinTitle');
    if (toolbarPinned) {
      clearTimeout(hideTimer);
      toolbar.classList.remove('collapsed');
      $('revealBar').classList.remove('visible');
    } else {
      scheduleHide();
    }
  }
  $('pinBarButton').onclick = () => {
    toolbarPinned = !toolbarPinned;
    localStorage.setItem('tailremote.pinBar', toolbarPinned ? '1' : '0');
    refreshPin();
    restoreStageFocus($('pinBarButton'));
  };
  function reveal(delay = 2400) {
    toolbar.classList.remove('collapsed');
    $('revealBar').classList.remove('visible');
    scheduleHide(delay);
  }
  function collapse() {
    clearTimeout(hideTimer);
    if (!hasPlayedFirstFrame || toolbarPinned || panel.open || !$('connection').hidden) return;
    toolbar.classList.add('collapsed');
    $('revealBar').classList.add('visible');
  }
  function scheduleHide(delay = 2400) {
    clearTimeout(hideTimer);
    if (!hasPlayedFirstFrame || toolbarPinned || panel.open || !$('connection').hidden) return;
    const baseMs = typeof delay === 'number' ? delay : 2400;
    const waitMs = Math.max(baseMs, initialHideUntil - performance.now());
    hideTimer = setTimeout(() => {
      if (toolbarPinned || toolbar.matches(':focus-within') || panel.open) return;
      collapse();
    }, waitMs);
  }
  refreshPin();

  async function load() {
    const generation = beginSelection();
    panels?.closePanel();
    session.stopSession();
    display = null;
    syncCursorBaked();
    displaySwitcher?.refresh();
    prefs = null;
    session.setSuppressAutoReconnect(true);
    try {
      const status = await api('/api/status');
      if (!isSelectionCurrent(generation)) return;
      host = status;
      if (overlay.completedUpdateVersion && status.update?.current !== overlay.completedUpdateVersion) {
        overlay.clearCompletedUpdateVersion();
      }
      overlay.receiveHostUpdate(host.update);
      if (overlay.hostUpdating) return;
      if (host.sameDevice) {
        overlay.showConnection(t('conn.sameDevice'), true);
        $('reconnect').hidden = true;
        return;
      }
      const routeID =
        location.pathname.split('/')[1] === 'display'
          ? decodeURIComponent(location.pathname.split('/')[2] || '')
          : null;
      const id = routeID ?? localStorage.getItem('tailremote.lastDisplay');
      let next = host.displays.find((d) => d.id === id);
      const fellBackFromRoute = Boolean(routeID && !next);
      next ??= host.displays.find((d) => d.primary) || host.displays[0];
      if (!host.screenRecording && host.platform === 'macos')
        throw new Error(t('conn.needScreenPerm'));
      if (!next) {
        overlay.showConnection(t('conn.noDisplay'), true);
        $('addVirtualButton').hidden = host.virtualDisplays === false;
        return;
      }
      if (fellBackFromRoute) {
        history.replaceState(null, '', '/display/' + encodeURIComponent(next.id));
      }
      await selectDisplay(next, false, generation);
    } catch (error) {
      if (!isSelectionCurrent(generation)) return;
      if (error.status === 401 || error.authRequired) {
        overlay.showAuth();
        return;
      }
      const isPrereq = error.message === t('conn.needScreenPerm') || error.message === t('conn.displayGone');
      if (isPrereq) overlay.showConnection(error.message, true);
      else overlay.showConnection(t('conn.failed'), true, { context: 'Web Viewer status', error: error.detail || error.message || String(error) });
    }
  }

  async function selectDisplay(next, push, generation = beginSelection(), matchViewer = true) {
    if (!isSelectionCurrent(generation)) return;
    await viewerHzReady;
    if (!isSelectionCurrent(generation)) return;
    if (next.isVirtual && matchViewer && !phoneViewer) {
      const isWin = host.platform === 'windows';
      const target = viewerMatchTarget(host.platform, { virtual: true });
      const curW = isWin ? (next.pixelWidth || next.width) : next.width;
      const curH = isWin ? (next.pixelHeight || next.height) : next.height;
      const curHiDPI = !isWin && (next.pixelWidth || next.width) > next.width;
      if (curW !== target.width || curH !== target.height || curHiDPI !== target.hiDPI) {
        try {
          next = await api('/api/displays/' + encodeURIComponent(next.id) + '/mode', 'POST', target);
        } catch {
          // Keep current virtual mode if the host cannot apply this geometry.
        }
      }
    }
    if (!isSelectionCurrent(generation)) return;
    const prevSession = getCurrent();
    const prevCodec = prefs?.codec;
    const prevHdrActive = Boolean(prefs?.hdr && display?.hdr);
    display = next;
    syncCursorBaked();
    let saved = {};
    try {
      const parsed = JSON.parse(localStorage.getItem(prefKey()) || '{}');
      if (parsed && typeof parsed === 'object') saved = parsed;
    } catch {}
    prefs = Object.fromEntries(Object.entries(DEFAULTS).map(([key, value]) => [key, saved[key] ?? value]));
    if (saved.dataSaver === undefined) {
      const oldBitrate = String(saved.maxBitrate ?? '');
      prefs.dataSaver = oldBitrate === '1' || oldBitrate === '6' || (typeof saved.fps === 'number' && saved.fps <= 30);
    } else {
      prefs.dataSaver = Boolean(prefs.dataSaver);
    }
    prefs.hdr = Boolean(prefs.hdr);
    prefs.fps = streamMode(prefs).fps;
    const hostCodecs = Array.isArray(host.codecs) ? host.codecs : [];
    if (prefs.codec !== 'auto' && !hostCodecs.includes(prefs.codec)) prefs.codec = 'auto';
    localStorage.setItem('tailremote.lastDisplay', display.id);
    const path = '/display/' + encodeURIComponent(display.id);
    if (push) history.pushState(null, '', path);
    else if (location.pathname !== path) history.replaceState(null, '', path);
    document.title =
      host.displays.length > 1
        ? host.name + ' · ' + display.name + ' · TailRemote'
        : host.name + ' · TailRemote';
    if (!touchViewer) zoom.setViewMode(prefs.view);
    setLabel('displayButton', display.name);
    $('displayButton').title = t('toolbar.displayTitle');
    displaySwitcher?.refresh();
    refreshBadges();
    refreshTouchMode();
    refreshSound();
    overlay.resetWeakNetworkDetector();
    overlay.refreshHud();
    if (
      prevSession?.id &&
      getCurrent() === prevSession &&
      prevSession.pc?.connectionState === 'connected' &&
      !overlay.hostUpdating &&
      prevCodec === prefs.codec &&
      prevHdrActive === Boolean(prefs.hdr && display.hdr) &&
      !(prefs.audio && !prevSession.audio) &&
      sameOfferMaxSize(prevSession.offerMaxSize, resolveOfferMaxSize(touchViewer, display, Boolean(prefs.dataSaver)))
    ) {
      try {
        while (prevSession.switching) {
          await prevSession.switching;
          if (!isSelectionCurrent(generation) || getCurrent() !== prevSession) return;
        }
        const mode = streamMode(prefs);
        const switchReq = api('/api/sessions/' + encodeURIComponent(prevSession.id) + '/display', 'POST', {
          displayId: display.id,
          fps: mode.fps,
          maxBitrateMbps: mode.maxBitrateMbps,
          updateBitrate: true,
          showCursor: touchViewer && prefs.touch === 'touch',
        });
        prevSession.switching = switchReq.catch(() => {});
        try {
          await switchReq;
        } finally {
          if (prevSession.switching) prevSession.switching = null;
        }
        if (!isSelectionCurrent(generation) || getCurrent() !== prevSession) return;
        session.claimTab(display.id);
        prevSession.applyAudio?.();
        prevSession.sendRaw?.('request-keyframe');
        return;
      } catch {
        if (!isSelectionCurrent(generation)) return;
      }
    }
    session.stopSession();
    await session.connect();
  }

  function createDisplayConfigHandler(activeSession) {
    return async () => {
      if (getCurrent() !== activeSession) return;
      const gen = selectionGeneration;
      try {
        const status = await api('/api/status');
        if (getCurrent() !== activeSession || !isSelectionCurrent(gen)) return;
        host = status;
        const next = display ? status.displays.find((d) => d.id === display.id) : null;
        if (next) {
          await selectDisplay(next, false, beginSelection(), false);
        } else {
          const fallback = status.displays.find((d) => d.primary) || status.displays[0];
          if (fallback) {
            history.replaceState(null, '', '/display/' + encodeURIComponent(fallback.id));
            await selectDisplay(fallback, false, beginSelection(), false);
          } else {
            panels?.closePanel();
            session.stopSession();
            display = null;
            syncCursorBaked();
            displaySwitcher?.refresh();
            prefs = null;
            session.setSuppressAutoReconnect(true);
            overlay.showConnection(t('conn.noDisplay'), true);
            $('addVirtualButton').hidden = status.virtualDisplays === false;
          }
        }
      } catch (err) {
        if (getCurrent() === activeSession && isSelectionCurrent(gen)) {
          overlay.showConnection(t('conn.failed'), true, { context: 'Display refresh', error: err.detail || err.message || String(err) });
        }
      }
    };
  }

  session = initSession({
    touchViewer,
    getHost,
    getDisplay,
    getPrefs,
    refreshSound,
    scheduleHide,
    onFirstFrame: () => {
      if (!hasPlayedFirstFrame) {
        hasPlayedFirstFrame = true;
        initialHideUntil = performance.now() + 2800;
        reveal(2800);
      } else {
        scheduleHide();
      }
    },
    onDisplayChange: createDisplayConfigHandler,
    getInput: () => input,
    getTransfer: () => transfer,
    getOverlay: () => overlay,
  });
  overlay = initOverlay({
    getHost,
    getPrefs,
    getPanels: () => panels,
    getTransfer: () => transfer,
    session,
    reveal,
    load,
  });

  $('revealBar').onclick = (e) => {
    reveal();
    if (e?.detail > 0) restoreStageFocus($('revealBar'));
  };
  $('switchDirection').onclick = () => session.connect(true);
  $('keepDirection').onclick = () => overlay.showConnection(t('conn.kept'), true);
  $('reconnect').onclick = load;
  $('dataSaverButton').onclick = () => {
    if (overlay.hostUpdating || !display || !prefs) return;
    session.resetStartupRecovery();
    prefs.dataSaver = true;
    prefs.fps = streamMode(prefs).fps;
    save();
    refreshBadges();
    session.connect();
  };
  $('fallbackH264Button').onclick = () => {
    if (overlay.hostUpdating || !display || !prefs) return;
    session.resetStartupRecovery();
    session.resetHevcAutoFallback();
    prefs.codec = 'H264';
    save();
    refreshBadges();
    session.connect();
  };
  $('addVirtualButton').onclick = async () => {
    const button = $('addVirtualButton');
    button.disabled = true;
    const generation = beginSelection();
    try {
      const created = await api('/api/displays', 'POST', viewerMatchTarget(host?.platform, { virtual: true }));
      await selectDisplay(created, true, generation);
    } catch (error) {
      if (!isSelectionCurrent(generation)) return;
      if (error.code === 'vdd-not-installed') overlay.showConnection(error.message, true);
      else overlay.showConnection(t('conn.failed'), true, { context: 'Add virtual display', error: error.detail || error.message || String(error) });
      button.hidden = false;
    } finally {
      button.disabled = false;
    }
  };
  toolbar.onpointerenter = () => clearTimeout(hideTimer);
  toolbar.onpointerleave = () => scheduleHide();
  toolbar.addEventListener('keydown', (e) => {
    if (e.key === 'Escape' && !panel.open) {
      e.preventDefault();
      stage.focus({ preventScroll: true });
      collapse();
    }
  });
  stage.addEventListener('pointerdown', () => {
    if (!toolbar.classList.contains('collapsed') && !panel.open) collapse();
  });

  const zoom = touchViewer ? createZoom(stage, video) : createDesktopView(stage, video, $('desktopExtent'), () => (
    display && display.width > 0 ? display.pixelWidth / display.width : 1
  ));
  transfer = installTransfer({
    stage,
    zoom,
    getCurrent,
    getDisplay,
    getHostName: () => host?.name || 'host',
    restoreStageFocus,
  });
  input = viewerInput({
    zoom,
    touchViewer,
    stage,
    mode: () => (prefs?.touch === 'direct' ? 'direct' : 'mouse'),
    getHost,
    getSwapCtrlCmd,
    send: (data) => getCurrent()?.sendInput(data) ?? false,
    cancelPending: () => getCurrent()?.sendInput.cancelPending?.(),
    onBeforePaste: transfer.syncClipboardBeforePaste,
    onRemoteClipboardAction: transfer.noteRemoteClipboardAction,
  });
  panels = installPanels({
    panel,
    toolbar,
    zoom,
    touchViewer,
    input,
    getHost,
    setHost: (next) => {
      host = next;
      displaySwitcher?.refresh();
    },
    getDisplay,
    setDisplay,
    getPrefs,
    getSwapCtrlCmd,
    setSwapCtrlCmd,
    getCurrent,
    save,
    streamMode,
    codecName,
    selectDisplay,
    beginSelection,
    getSelectionGeneration,
    isSelectionCurrent,
    connect: session.connect,
    load,
    refreshBadges,
    refreshHud: overlay.refreshHud,
    subscribeRtcStats: overlay.subscribeRtcStats,
    getLatestRtcStats: overlay.getLatestRtcStats,
    scheduleHide,
    clearHideTimer: () => clearTimeout(hideTimer),
    onHostUpdate: overlay.receiveHostUpdate,
    onCodecChange: session.resetHevcAutoFallback,
    showToast: (msg, ms) => transfer.showToast(msg, ms),
    restoreStageFocus,
  });
  displaySwitcher = viewerSwitcher({
    toolbar,
    getHost,
    getDisplay,
    phoneViewer,
    onSelectDisplay: (nextDisplay) => selectDisplay(nextDisplay, true),
    onOpenPanel: (trigger) => panels.openDisplayPanel(trigger),
    onClosePanel: () => panels.closePanel(),
    restoreStageFocus,
    getMoreLabel: () => t('toolbar.displayTitle'),
  });
  const { refreshTouchMode } = installMobileUI({
    touchViewer,
    zoom,
    input,
    getHost,
    getPrefs,
    save,
    closePanel: panels.closePanel,
    restoreStageFocus,
  });

  window.addEventListener('popstate', load);
  window.addEventListener('pagehide', () => {
    beginSelection();
    session.retireOnPageHide();
  });
  window.addEventListener('pageshow', (event) => {
    if (event.persisted) load();
  });
  onLanguageChange(() => {
    if (display) {
      setLabel('displayButton', display.name);
      $('displayButton').title = t('toolbar.displayTitle');
    }
    displaySwitcher?.refresh();
    refreshBadges();
    if (prefs) refreshSound();
    refreshPin();
    const activeFS = Boolean(document.fullscreenElement);
    setLabel('full', activeFS ? t('toolbar.exitFullscreen') : t('toolbar.fullscreen'));
    if (panel.open) panels.closePanel();
  });
  load();
}
