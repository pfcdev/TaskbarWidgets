const { invoke } = window.__TAURI__.core;
const { t, getLanguage, setLanguage, languages, localizeShell } = window.TaskbarWidgetsI18n;

const supportLinks = {
  github: "https://github.com/pfcdev/TaskbarWidgets",
  reddit: "https://www.reddit.com/r/windowsapps/comments/1v5n3qs/i_built_an_opensource_windows_11_app_that_adds/",
  x: "https://x.com/pfcdev",
  feedback: "https://github.com/pfcdev/TaskbarWidgets/issues/new?labels=feedback&title=%5BFeedback%5D%20",
};

const widgetThumbnailTemplate = "./assets/widgets/widget-thumbnail-template.svg";
const widgetPresentation = {
  "codex-status": { icon: "terminal", accent: "#5fd4ff", featured: true },
  "weather-static": { icon: "partly_cloudy_day", accent: "#f59e0b", featured: true },
  "discord-voice": { icon: "forum", accent: "#5865f2" },
  "parking-lot": { icon: "inventory_2", accent: "#94a3b8", featured: true },
  "media-player": { icon: "play_circle", accent: "#1db954" },
  "steam-download": { icon: "download", accent: "#66c0f4", featured: true },
  "system-cpu": { icon: "memory", accent: "#60a5fa", featured: true },
  "system-storage": { icon: "hard_drive", accent: "#34d399" },
  "system-disk-usage": { icon: "hard_drive", accent: "#2dd4bf" },
  "system-network": { icon: "swap_vert", accent: "#22d3ee", featured: true },
  "system-memory": { icon: "developer_board", accent: "#c084fc" },
};

let widgetCatalog = (window.TASKBAR_WIDGET_CATALOG || []).map((manifest) => ({
  ...manifest,
  title: manifest.displayName,
  authorName: manifest.authorName || manifest.author?.name || "Taskbar Widgets",
  authorWebsite: manifest.authorWebsite || manifest.author?.website || "",
  ...(widgetPresentation[manifest.id] || { icon: "widgets", accent: "#5fd4ff" }),
}));

const defaultWidgets = widgetCatalog.map((widget, index) => ({
  id: widget.id,
  design: widget.id,
  enabled: widget.id === "codex-status",
  moveX: 0,
  positionPct: 100,
  order: index,
  settings: Object.fromEntries((widget.settings || []).map((setting) => [setting.key, setting.default])),
}));

const weatherDesign = "weather-static";
const defaults = {
  activeDesign: "codex-status",
  enabled: true,
  refreshIntervalSecs: 30,
  widgetOffsetPx: 0,
  widgetMoveX: 0,
  widgets: defaultWidgets,
  rotationEnabled: false,
  rotationIntervalSecs: 30,
  rotationDesigns: widgetCatalog.map((item) => item.id),
  codexApiEndpoint: "",
  codexProjectFilter: "",
  weatherCity: "Istanbul",
  weatherTempUnit: "C",
  discordEnabled: false,
  discordBackgroundEnabled: true,
  discordRealTimeVoiceEnabled: false,
  mediaDarkMode: true,
  mediaShowControls: true,
  mediaControlsPosition: "right",
  mediaShowVisualizer: true,
  mediaVisualizerPosition: "right",
  mediaVisualizerBarCount: 10,
  mediaVisualizerCentered: false,
  mediaVisualizerBaseline: false,
  mediaVisualizerBaselineAutoHide: false,
  mediaVisualizerSensitivity: 2,
  mediaVisualizerPeakLevel: 3,
  mediaShowPauseOverlay: true,
  mediaHideWhenInactive: false,
  mediaAutoHidePaused: false,
  mediaScrollingEnabled: true,
  mediaScrollingSpeed: 18,
};

const pageMeta = {
  library: {
    title: "Installed Widgets",
    description: "Manage built-in and local community widgets detected on this computer.",
  },
  explore: {
    title: "Explore",
    description: "Discover permission-reviewed widgets from the PFC remote library.",
  },
  developer: {
    title: "Developer",
    description: "Install folder widgets, inspect validation results, and use twdev for packaging.",
  },
  rotation: {
    title: "Slider Rotation",
    description: "Configure the active widget queue, order, transitions, and timing.",
  },
  updates: {
    title: "System Updates",
    description: "Manage the Stable release channel, check GitHub releases, and install updates.",
  },
  settings: {
    title: "Settings",
    description: "Manage TaskbarWidgets behavior, widget settings, and system integrations.",
  },
  help: {
    title: "Help & Resources",
    description: "Find documentation, community discussions, and project support.",
  },
};

let state = {
  appDir: "",
  page: "library",
  settings: { ...defaults },
  updateStatus: {},
  mediaStatus: {},
  webRenderHealth: {},
  voiceHelperInstalled: false,
  voiceHelperBusy: false,
  taskbarFolders: { schemaVersion: 1, enabled: false, revision: 0, folders: [] },
  systemSources: { disks: [], interfaces: [] },
  runtimeCatalog: { widgets: [] },
  communityWidgetsDir: "",
  releaseTimeline: [],
  releaseTimelineState: "idle",
  search: "",
  dirty: false,
  status: null,
  modalWidgetId: "",
  selectedWeatherId: weatherDesign,
  libraryWeatherDraft: null,
  installPreview: null,
  installSource: "",
  installError: "",
  installEnable: true,
  installAdvertisedPermissions: null,
  installOptionalGrants: [],
  remoteLibrary: [],
  remoteLibraryState: "idle",
  remoteLibraryError: "",
  libraryDownloadAllowed: null,
  remoteSearch: "",
  telemetryConsent: null,
  communityLastCheckedAt: 0,
  communityUpdates: [],
};

let autosaveTimer = 0;
let updatePollTimer = 0;
let updateInstallerLaunchInProgress = false;
let updateInstallRequested = false;
let settingsRequestTimer = 0;
let widgetPositionSyncTimer = 0;
let widgetPositionSyncInProgress = false;
let communityUpdateTimer = 0;
const locallyEditedWidgetPositions = new Set();

function widgetById(id) {
  const design = state.settings.widgets.find((item) => item.id === id)?.design || id;
  return widgetCatalog.find((item) => item.id === design) || widgetCatalog[0];
}

function widgetName(widget) {
  return widget.local ? widget.title : t(widget.title);
}

function widgetDescription(widget) {
  return widget.local ? widget.description : t(widget.description);
}

function isKnownWidget(id) {
  return widgetCatalog.some((item) => item.id === id);
}

function applyRuntimeCatalog(runtimeCatalog) {
  state.runtimeCatalog = runtimeCatalog && Array.isArray(runtimeCatalog.widgets)
    ? runtimeCatalog
    : { widgets: [] };
  for (const manifest of state.runtimeCatalog.widgets.filter((item) =>
    item.valid && (item.renderer === "declarative" || item.renderer === "native" || item.renderer === "web"))) {
    const existingIndex = widgetCatalog.findIndex((item) => item.id === manifest.id);
    const widget = {
      ...(existingIndex >= 0 ? widgetCatalog[existingIndex] : {}),
      ...manifest,
      title: manifest.displayName || manifest.id,
      category: manifest.category || "Community",
      icon: "extension",
      accent: "#5fd4ff",
      local: true,
      authorName: manifest.authorName || "Unknown author",
      authorWebsite: manifest.authorWebsite || "",
    };
    if (existingIndex >= 0) {
      widgetCatalog[existingIndex] = widget;
      continue;
    }
    widgetCatalog.push(widget);
    const defaultsForWidget = Object.fromEntries((manifest.settings || []).map((setting) => [setting.key, setting.default]));
    defaultWidgets.push({
      id: manifest.id,
      design: manifest.id,
      enabled: false,
      moveX: 0,
      positionPct: 100,
      order: defaultWidgets.length,
      settings: defaultsForWidget,
    });
    if (!defaults.rotationDesigns.includes(manifest.id)) defaults.rotationDesigns.push(manifest.id);
  }
}

function mergeSettings(settings) {
  const merged = { ...defaults, ...settings };
  merged.activeDesign = widgetById(merged.activeDesign).id;
  merged.rotationDesigns = normalizeRotation(merged.rotationDesigns);
  merged.widgetOffsetPx = clampNumber(merged.widgetOffsetPx, 0, 480, 0);
  merged.widgetMoveX = Object.prototype.hasOwnProperty.call(settings || {}, "widgetMoveX")
    ? clampNumber(merged.widgetMoveX, -640, 640, 0)
    : -merged.widgetOffsetPx;
  merged.widgets = normalizeWidgets(
    merged.widgets,
    merged.activeDesign,
    merged.enabled,
    merged.widgetMoveX,
  );
  merged.refreshIntervalSecs = clampNumber(merged.refreshIntervalSecs, 1, 3600, 30);
  merged.rotationIntervalSecs = clampNumber(merged.rotationIntervalSecs, 5, 3600, 30);
  return merged;
}

function normalizeWidgets(list, activeDesign, legacyEnabled = true, legacyMoveX = 0) {
  const source = Array.isArray(list) && list.length
    ? list
    : defaultWidgets.map((widget) => ({
        ...widget,
        enabled: widget.design === activeDesign ? Boolean(legacyEnabled) : false,
        moveX: widget.design === activeDesign ? clampNumber(legacyMoveX, -640, 640, 0) : 0,
        positionPct: 100,
      }));

  const result = [];
  for (const item of source) {
    const requested = item.design || item.designId || item.id;
    const design = isKnownWidget(requested) ? requested : String(requested || "unknown-widget");
    const instanceId = String(item.instanceId || item.id || design);
    if (result.some((widget) => widget.id === instanceId)) continue;
    result.push({
      id: instanceId,
      design,
      enabled: isKnownWidget(design) && Boolean(item.enabled),
      moveX: clampNumber(item.moveX ?? item.widgetMoveX ?? 0, -640, 640, 0),
      positionPct: clampNumber(item.positionPct ?? 100, 0, 100, 100),
      order: clampNumber(item.order ?? result.length, 0, 1000, result.length),
      settings: {
        ...(defaultWidgets.find((widget) => widget.design === design)?.settings || {}),
        ...(item.settings || {}),
      },
    });
  }

  for (const widget of defaultWidgets) {
    if (!result.some((item) => item.design === widget.design)) {
      result.push({ ...widget, settings: { ...widget.settings }, enabled: false, moveX: 0, positionPct: 100, order: result.length });
    }
  }

  return result
    .sort((left, right) => left.order - right.order)
    .map((widget, index) => ({ ...widget, order: index }));
}

function normalizeRotation(list) {
  const source = Array.isArray(list) && list.length ? list : defaults.rotationDesigns;
  const result = [];
  for (const id of source) {
    const normalized = widgetById(id).id;
    if (!result.includes(normalized)) result.push(normalized);
  }
  return result.length ? result : ["codex-status"];
}

function activeWidget() {
  if (state.settings.activeDesign === weatherDesign) {
    const current = weatherInstances().find((item) => item.id === state.selectedWeatherId);
    if (current) return current;
  }
  return widgetState(state.settings.activeDesign);
}

function widgetState(id) {
  const exact = state.settings.widgets.find((item) => item.id === id);
  if (exact) return exact;
  const design = widgetById(id).id;
  let widget = state.settings.widgets.find((item) => item.design === design);
  if (!widget) {
    widget = {
      id: design,
      design,
      enabled: false,
      moveX: 0,
      positionPct: 100,
      order: state.settings.widgets.length,
      settings: { ...(defaultWidgets.find((item) => item.design === design)?.settings || {}) },
    };
    state.settings.widgets.push(widget);
  }
  return widget;
}

function weatherInstances() {
  return state.settings.widgets.filter((item) => item.design === weatherDesign);
}

function weatherCity(instance) {
  return String(instance.settings.city || "").trim() || "Istanbul";
}

function widgetEntries() {
  return widgetCatalog.flatMap((widget) => widget.id === weatherDesign
    ? weatherInstances().map((instance) => ({ widget, instance }))
    : [{ widget }]);
}

function widgetEntryName(widget, instance) {
  return instance ? `${widgetName(widget)} · ${weatherCity(instance)}` : widgetName(widget);
}

function selectWidget(id) {
  state.settings.activeDesign = widgetById(id).id;
  if (state.settings.activeDesign === weatherDesign) state.selectedWeatherId = widgetState(id).id;
}

function enabledWidgets() {
  return state.settings.widgets
    .filter((widget) => widget.enabled)
    .sort((left, right) => left.order - right.order)
    .map((widget) => widget.design);
}

function availableCommunityPosition(widget) {
  if (widget.positionPct !== 100 || widget.moveX !== 0) return widget.positionPct;
  const occupied = state.settings.widgets
    .filter((item) => item.enabled && item.id !== widget.id)
    .map((item) => Number(item.positionPct ?? 100));
  const candidates = [75, 50, 25, 0, 100];
  return candidates.find((candidate) =>
    occupied.every((position) => Math.abs(position - candidate) >= 18)) ?? 50;
}

function clampNumber(value, min, max, fallback) {
  const number = Number.parseFloat(value);
  if (!Number.isFinite(number)) return fallback;
  return Math.min(max, Math.max(min, number));
}

async function boot() {
  localizeShell();
  try {
    const loaded = await invoke("load_state");
    state.appDir = loaded.appDir || "";
    state.communityWidgetsDir = loaded.communityWidgetsDir || "";
    applyRuntimeCatalog(loaded.widgetCatalog);
    state.settings = mergeSettings(loaded.settings || {});
    state.updateStatus = loaded.updateStatus || {};
    state.mediaStatus = loaded.mediaStatus || {};
    state.webRenderHealth = loaded.webRenderHealth || {};
    state.voiceHelperInstalled = Boolean(loaded.voiceHelperInstalled);
    state.taskbarFolders = loaded.taskbarFolders || state.taskbarFolders;
    state.systemSources = loaded.systemSources || { disks: [], interfaces: [] };
    applyCommunityUpdateState(loaded.communityUpdateState);
  } catch (error) {
    setStatus("Load failed: {error}", { error });
  }
  render();
  try {
    state.telemetryConsent = await invoke("read_telemetry_consent");
  } catch {
    // An unreadable choice is treated as undecided.
  }
  if (state.page === "settings") renderPage();
  if (state.telemetryConsent === null) openTelemetryConsent();
  await consumeSettingsOpenRequest();
  await consumeWidgetInstallRequest();
  settingsRequestTimer = setInterval(consumeSettingsOpenRequest, 500);
  setInterval(consumeWidgetInstallRequest, 700);
  widgetPositionSyncTimer = setInterval(syncWidgetPositions, 600);
  loadReleaseTimeline();
  if (isUpdateBusy(state.updateStatus)) startUpdatePolling();
  bindCommunityDropTarget();
  setTimeout(() => loadRemoteLibrary(false), 1200);
  communityUpdateTimer = setInterval(() => loadRemoteLibrary(true), 30 * 60 * 1000);
}

async function bindCommunityDropTarget() {
  try {
    const webview = window.__TAURI__?.webview?.getCurrentWebview?.();
    if (!webview) return;
    await webview.onDragDropEvent(async (event) => {
      if (event.payload?.type !== "drop") return;
      for (const source of event.payload.paths || []) {
        await openWidgetInstall(source);
      }
    });
  } catch {
    // Drag/drop is optional on older embedded Tauri webviews; picker install remains available.
  }
}

async function syncWidgetPositions() {
  if (widgetPositionSyncInProgress) return;
  widgetPositionSyncInProgress = true;
  try {
    const loaded = await invoke("load_state");
    state.voiceHelperInstalled = Boolean(loaded.voiceHelperInstalled);
    const updatesChanged = applyCommunityUpdateState(loaded.communityUpdateState);
    const incoming = normalizeWidgets(
      loaded.settings?.widgets,
      state.settings.activeDesign,
      state.settings.enabled,
      state.settings.widgetMoveX,
    );
    let changed = false;
    for (const current of state.settings.widgets) {
      if (locallyEditedWidgetPositions.has(current.id)) continue;
      const saved = incoming.find((widget) => widget.id === current.id);
      if (!saved || (saved.positionPct === current.positionPct && saved.moveX === current.moveX)) continue;
      current.positionPct = saved.positionPct;
      current.moveX = saved.moveX;
      changed = true;
    }
    if (!changed && !updatesChanged) return;

    if (changed) {
      const active = activeWidget();
      state.settings.widgetMoveX = active.moveX;
      state.settings.widgetOffsetPx = Math.max(0, -active.moveX);
      document.querySelectorAll('[data-widget-setting="positionPct"]').forEach((input) => {
        input.value = active.positionPct;
      });
      document.querySelectorAll('[data-widget-setting="moveX"]').forEach((input) => {
        input.value = active.moveX;
      });
      updateValueLabel("widget", "positionPct", active.positionPct, "%");
      updateValueLabel("widget", "moveX", active.moveX, "px");
      renderFloatingTaskbar();
      setStatus("Taskbar position updated");
    }
    if (updatesChanged && state.page === "library") renderPage();
  } catch {
    // The loader may be replacing config.json atomically; retry on the next tick.
  } finally {
    widgetPositionSyncInProgress = false;
  }
}

async function consumeSettingsOpenRequest() {
  try {
    const widgetId = await invoke("consume_settings_open_request");
    if (!widgetId || !isKnownWidget(widgetId)) return;
    state.settings.activeDesign = widgetId;
    state.modalWidgetId = widgetId;
    state.page = "settings";
    render();
  } catch {
    // A missing or concurrently consumed request is expected.
  }
}

async function consumeWidgetInstallRequest() {
  try {
    const source = await invoke("consume_widget_install_request");
    if (source) await openWidgetInstall(source);
  } catch {
    // A missing or concurrently consumed request is expected.
  }
}

function render() {
  localizeShell();
  renderNavigation();
  renderPage();
  renderWidgetModal();
  renderInstallModal();
  localizeIcons();
}

function localizeIcons() {
  const glyphs = {
    widgets: "\uE71D", terminal: "\uE756", partly_cloudy_day: "\uE706", forum: "\uE8BD",
    play_circle: "\uE768", download: "\uE896", rebase_edit: "\uE8AB", system_update: "\uE895",
    settings: "\uE713", help: "\uE897", chat_bubble: "\uE8F2", search: "\uE721",
    pending: "\uE823", check_circle: "\uE73E", check: "\uE73E", add: "\uE710", view_timeline: "\uE8A5",
    desktop_windows: "\uE7F4", drag_indicator: "\uE700", keyboard_arrow_up: "\uE70E",
    keyboard_arrow_down: "\uE70D", close: "\uE711", tune: "\uE9E9", extension: "\uE74C",
    warning: "\uE7BA", new_releases: "\uEA8F", hourglass_top: "\uE916", sync: "\uE895",
    system_update_alt: "\uE896", history: "\uE81C", save: "\uE74E", folder_open: "\uE838",
    grid_view: "\uE80A", folder: "\uE8B7", language: "\uE774", expand_less: "\uE70E", wifi: "\uE701",
    volume_up: "\uE767", window: "\uE737", eject: "\uF847", play_arrow: "\uE768", light_mode: "\uE706",
    shield: "\uEA18", delete: "\uE74D", memory: "\uE950", hard_drive: "\uEDA2", swap_vert: "\uE8D4",
    developer_board: "\uE950", play_circle_filled: "\uE768", refresh: "\uE72C", open_in_new: "\uE8A7"
  };
  document.querySelectorAll(".material-symbols-outlined:not([data-localized-icon])").forEach((element) => {
    const name = element.textContent.trim();
    element.textContent = glyphs[name] || "\uE74C";
    element.dataset.localizedIcon = name || "unknown";
    element.setAttribute("aria-hidden", "true");
  });
}

function renderNavigation() {
  document.querySelectorAll(".nav-item[data-page]").forEach((button) => {
    button.classList.toggle("active", button.dataset.page === state.page);
    button.onclick = () => {
      state.page = button.dataset.page;
      state.status = null;
      render();
      if (state.page === "explore" && state.remoteLibraryState === "idle") {
        loadRemoteLibrary();
      }
      if (state.page === "updates" && !state.releaseTimeline.length) {
        loadReleaseTimeline();
      }
    };
  });
  document.querySelectorAll("[data-external-link]").forEach((button) => {
    button.onclick = () => openExternalUrl(supportLinks[button.dataset.externalLink]);
  });
}

function renderPage() {
  const page = document.getElementById("page");
  if (state.page === "rotation") {
    page.innerHTML = rotationPage();
    bindRotationPage();
  } else if (state.page === "updates") {
    page.innerHTML = updatesPage();
    bindUpdatesPage();
  } else if (state.page === "settings") {
    page.innerHTML = settingsPage();
    bindSettingsPage();
  } else if (state.page === "explore") {
    page.innerHTML = explorePage();
    bindExplorePage();
  } else if (state.page === "developer") {
    page.innerHTML = developerPage();
    bindDeveloperPage();
  } else if (state.page === "help") {
    page.innerHTML = helpPage();
    bindExternalLinks();
  } else {
    const cityInput = page.querySelector("[data-library-weather-tools] [data-new-weather-city]:focus");
    page.innerHTML = libraryPage();
    bindLibraryPage();
    if (cityInput && state.libraryWeatherDraft !== null) {
      const restored = page.querySelector("[data-library-weather-tools] [data-new-weather-city]");
      restored?.focus({ preventScroll: true });
      restored?.setSelectionRange(cityInput.selectionStart, cityInput.selectionEnd);
    }
  }
  localizeIcons();
}

function explorePage() {
  const query = state.remoteSearch.trim().toLocaleLowerCase(getLanguage());
  const widgets = state.remoteLibrary.filter((item) => !query ||
    [item.displayName, item.description, item.category, item.author?.name, item.id]
      .join(" ").toLocaleLowerCase(getLanguage()).includes(query));
  const body = state.remoteLibraryState === "loading"
    ? `<div class="library-empty"><strong>${ui("Loading community library…")}</strong><span>${ui("Reading index.json and widget details.")}</span></div>`
    : state.remoteLibraryState === "error"
      ? `<section class="fluent-card channel-card library-unavailable"><span class="status-chip">${ui("Library offline")}</span><h3>${ui("The remote library is not ready yet")}</h3><p title="${escapeAttr(state.remoteLibraryError)}">${ui(state.remoteLibraryError ? "Library request failed" : "The server did not return a valid index.json.")}</p><button class="secondary-action" id="retry-remote-library" type="button"><span class="material-symbols-outlined">sync</span><span>${ui("Try Again")}</span></button></section>`
      : widgets.length
        ? `<section class="remote-widget-grid">${widgets.map(remoteWidgetCard).join("")}</section>`
        : `<div class="library-empty"><strong>${ui("No community widgets found")}</strong><span>${ui(query ? "Try another search." : "The catalog is valid but currently empty.")}</span></div>`;
  return `${pageHeader("explore")}
    <section class="library-toolbar">
      <div class="search-box"><span class="material-symbols-outlined">search</span><input id="remote-widget-search" value="${escapeAttr(state.remoteSearch)}" placeholder="${ui("Search community widgets…")}" /></div>
      <button class="secondary-action" id="refresh-remote-library" type="button"><span class="material-symbols-outlined">sync</span><span>${ui("Refresh")}</span></button>
    </section>
    ${state.libraryDownloadAllowed === false ? libraryVersionNotice() : ""}
    ${body}
    ${inlineStatus()}`;
}

const officialReleases = "https://github.com/pfcdev/TaskbarWidgets/releases/latest";

function libraryVersionNotice() {
  return `<section class="fluent-card library-version-notice" role="status">
    <div><strong>${ui("Downloads are unavailable for this version")}</strong><p>${ui("This version can browse the library. Update Taskbar Widgets to download or update widgets.")}</p></div>
    <button class="secondary-action" data-library-release type="button">${ui("View releases on GitHub")}</button>
  </section>`;
}

const permissionCatalog = {
  "accounts.list.read": ["high", "Can list saved accounts", "Can read the list of accounts saved in Taskbar Widgets."],
  "accounts.profile.read": ["high", "Can read account profiles", "Can read profile and identity information from saved accounts."],
  "accounts.history.read": ["critical", "Can read all account history", "Can access historical activity for accounts in Taskbar Widgets."],
  "accounts.tokens.read": ["critical", "Can read account session data", "Can access saved tokens and session data."],
  "accounts.active.write": ["high", "Can switch the active account", "Can change the active account used by Taskbar Widgets."],
  "accounts.delete": ["critical", "Can delete accounts", "Can delete accounts saved in Taskbar Widgets."],
  "filesystem.read": ["high", "Can read files", "Can read the contents of specified files and folders."],
  "filesystem.write": ["high", "Can modify files", "Can create or change data in specified files and folders."],
  "filesystem.delete": ["critical", "Can delete files", "Can delete data in specified files and folders."],
  "filesystem.watch": ["medium", "Can watch for file changes", "Can monitor changes in specified folders in the background."],
  "filesystem.all": ["critical", "Can access all user files", "Can read, change, or delete any file accessible to your Windows account."],
  "registry.read": ["high", "Can read Windows Registry data", "Can read specified Windows Registry keys."],
  "registry.write": ["high", "Can modify Windows Registry data", "Can create or change specified Windows Registry keys."],
  "registry.delete": ["critical", "Can delete Windows Registry data", "Can delete specified Windows Registry keys."],
  "registry.all": ["critical", "Can fully access the Windows Registry", "Can read and modify all Registry areas accessible to your Windows account."],
  "process.list": ["medium", "Can list running applications", "Can read the list of running processes and basic details about them."],
  "process.start": ["high", "Can start programs", "Can start executables or scripts on your computer."],
  "process.stop": ["high", "Can stop programs", "Can terminate running processes."],
  "process.control": ["critical", "Can control other programs", "Can send commands to running applications and change their state."],
  "process.inject": ["critical", "Can load code into other processes", "Can load code into the memory of running applications."],
  "shell.execute": ["critical", "Can run shell commands", "Can run PowerShell, Command Prompt, or other shell commands."],
  "shell.openExternal": ["medium", "Can open links and files", "Can open links or files in their default Windows applications."],
  "network.internet": ["medium", "Can connect to the internet", "Can exchange data with specified internet addresses."],
  "network.local": ["high", "Can access the local network", "Can communicate with computers and devices on the same network."],
  "network.listen": ["high", "Can accept network connections", "Can open a network port on your computer and accept incoming connections."],
  "network.unrestricted": ["critical", "Can use unrestricted network access", "Can communicate with any address on the internet or local network."],
  "windows.win32": ["high", "Can use the Win32 API", "Can access Windows desktop and system APIs."],
  "windows.winrt": ["high", "Can use the Windows Runtime API", "Can access Windows Runtime features."],
  "windows.com": ["high", "Can use COM components", "Can access COM interfaces in Windows and installed applications."],
  "windows.wmi": ["high", "Can access WMI system information", "Can read system information or start operations through WMI."],
  "clipboard.read": ["high", "Can read the clipboard", "Can read copied text and other clipboard data."],
  "clipboard.write": ["medium", "Can modify the clipboard", "Can change the contents of the Windows clipboard."],
  "notifications.show": ["low", "Can display notifications", "Can show notifications in Windows Notification Center."],
  camera: ["critical", "Can use the camera", "Can access images from a connected camera."],
  microphone: ["critical", "Can use the microphone", "Can access audio from a connected microphone."],
  location: ["high", "Can read your location", "Can get location information from Windows Location Service."],
  bluetooth: ["high", "Can access Bluetooth devices", "Can communicate with nearby or paired Bluetooth devices."],
  usb: ["high", "Can access USB devices", "Can communicate with connected USB devices."],
  "media.sessions.read": ["medium", "Can see what media is playing", "Can read the track, artist, and playback status from Windows media sessions."],
  "media.playback.control": ["high", "Can control media playback", "Can send play, pause, next, and previous commands."],
  "steam.downloads.read": ["high", "Can read Steam downloads", "Can read Steam libraries, manifests, and download status."],
  "steam.client.control": ["high", "Can control the Steam client", "Can send commands to Steam or open Steam links."],
  "discord.state.read": ["high", "Can read Discord status", "Can access Discord user, channel, and voice status information."],
  "system.metrics.read": ["low", "Can read system performance", "Can read CPU, memory, disk, and network metrics."],
  "taskbar.control": ["high", "Can control the taskbar", "Can change the Taskbar Widgets taskbar surface and layout."],
  "settings.read": ["medium", "Can read application settings", "Can read Taskbar Widgets settings."],
  "settings.write": ["high", "Can modify application settings", "Can change Taskbar Widgets settings."],
  "system.fullAccess": ["critical", "Can use full access to your Windows account", "Can access files, apps, accounts, Registry data, and network resources available to your Windows account."],
  "system.administrator": ["critical", "Can request administrator access", "Can run as administrator with Windows UAC approval and change system-wide settings."],
  "system.startup": ["high", "Can run when Windows starts", "Can start automatically when you sign in to Windows."],
  "system.background": ["medium", "Can run in the background", "Can keep running in the background while the widget is hidden."],
  "legacy.network": ["medium", "Can connect to the internet", "Can fetch JSON data from the listed HTTPS addresses."],
  "legacy.systemMetrics": ["low", "Can read system performance", "Can read the permitted CPU, memory, disk, or network metrics."],
  "legacy.openExternal": ["medium", "Can open links", "Can open the listed internet addresses in your default browser."],
  "legacy.storage": ["low", "Can use private widget storage", "Can store only its own widget data locally."],
  "legacy.graphics": ["low", "Can use advanced graphics", "Can use WebGL or run continuous animations."]
};

function permissionEntries(permissions) {
  if (Array.isArray(permissions?.required)) {
    return [
      ...permissions.required.map((request) => ({ ...request, optional: false })),
      ...(Array.isArray(permissions.optional) ? permissions.optional.map((request) => ({ ...request, optional: true })) : []),
    ];
  }
  return Object.entries(permissions || {})
    .filter(([, value]) => Array.isArray(value) ? value.length : Boolean(value))
    .map(([key, value]) => ({
      id: `legacy.${key}`,
      scope: Array.isArray(value) ? value : undefined,
      reason: "",
      optional: false,
    }));
}

function permissionInfo(request) {
  const [risk, title, description] = Object.hasOwn(permissionCatalog, request.id)
    ? permissionCatalog[request.id]
    : ["high", request.id, "This widget requests access to this system capability."];
  const scope = Array.isArray(request.scope) ? request.scope.join(", ") : request.scope;
  return { risk, title: t(title), description: t(description), scope: scope ? String(scope) : "" };
}

function permissionLabel(request) {
  const info = permissionInfo(request);
  const permission = info.scope ? `${info.title}: ${info.scope}` : info.title;
  return request.optional ? t("{permission} (optional)", { permission }) : permission;
}

function compareVersions(left, right) {
  const parse = (value) => {
    const parts = String(value || "").split(".");
    if (parts.length < 3 || parts.length > 4 || parts.some((part) => !/^\d+$/.test(part))) return null;
    return parts.map(Number).concat([0, 0, 0, 0]).slice(0, 4);
  };
  const a = parse(left);
  const b = parse(right);
  if (!a || !b) return 0;
  for (let index = 0; index < 4; index += 1) {
    if (a[index] !== b[index]) return a[index] > b[index] ? 1 : -1;
  }
  return 0;
}

function remoteUpdateFor(widgetId) {
  if (state.libraryDownloadAllowed === false) return null;
  const installed = widgetCatalog.find((item) => item.id === widgetId && item.local);
  const remote = state.remoteLibrary.find((item) => item.id === widgetId);
  if (installed && remote && compareVersions(remote.version, installed.version) > 0) return remote;
  const background = state.communityUpdates.find((item) => item.widgetId === widgetId);
  return installed && background && compareVersions(background.availableVersion, installed.version) > 0
    ? { id: widgetId, version: background.availableVersion, displayName: background.displayName || installed.title }
    : null;
}

function applyCommunityUpdateState(updateState) {
  if (!updateState || updateState.schemaVersion !== 1) return false;
  const checkedAt = Number(updateState.checkedAtUnix || 0) * 1000;
  if (checkedAt && checkedAt <= state.communityLastCheckedAt) return false;
  state.communityLastCheckedAt = checkedAt || state.communityLastCheckedAt;
  state.communityUpdates = Array.isArray(updateState.updates) ? updateState.updates : [];
  return true;
}

function remoteWidgetCard(widget) {
  const installedWidget = widgetCatalog.find((item) => item.id === widget.id);
  const installed = Boolean(installedWidget);
  const blocked = state.libraryDownloadAllowed !== true;
  const updateAvailable = !blocked && installedWidget?.local && compareVersions(widget.version, installedWidget.version) > 0;
  const permissions = permissionEntries(widget.permissions);
  return `<article class="fluent-card remote-widget-card" style="--accent:#5fd4ff">
    ${widgetThumbnail("Explore widget artwork")}
    <div class="remote-widget-body">
      <div class="remote-widget-head"><span class="widget-icon"><span class="material-symbols-outlined">extension</span></span><span class="status-chip">${escapeHtml(widget.category || "Community")}</span><span class="status-chip">${widget.renderer === "web" ? "Legacy Web" : widget.renderer === "native" ? "Native XAML" : "Native DSL"}</span></div>
      <h3>${escapeHtml(widget.displayName)}</h3>
      <p>${escapeHtml(widget.description)}</p>
      <div class="remote-author">${ui("By")} <strong>${escapeHtml(widget.author?.name || "Unknown author")}</strong> · v${escapeHtml(widget.version)}</div>
      <div class="permission-chips">${permissions.length ? permissions.map((request) => `<span class="permission-chip-${escapeAttr(permissionInfo(request).risk)}">${escapeHtml(permissionLabel(request))}</span>`).join("") : `<span>${ui("No additional permissions")}</span>`}</div>
      ${updateAvailable ? `<div class="update-version-line"><strong>${ui("Update available")}</strong><span>v${escapeHtml(installedWidget.version)} → v${escapeHtml(widget.version)}</span></div>` : ""}
      <button class="${blocked || (installed && !updateAvailable) ? "secondary-action" : "accent-action"}" data-download-remote="${escapeAttr(widget.id)}" type="button" ${blocked || (installed && !updateAvailable) ? "disabled" : ""}>
        <span class="material-symbols-outlined">${blocked ? "download" : updateAvailable ? "sync" : installed ? "check_circle" : "download"}</span><span>${ui(blocked ? "Download unavailable" : updateAvailable ? "Review & Update" : installed ? "Installed" : "Review & Install")}</span>
      </button>
    </div>
  </article>`;
}

function widgetThumbnail(label = "Widget artwork") {
  return `<div class="widget-thumbnail"><img src="${widgetThumbnailTemplate}" alt="${escapeAttr(label)}" /><span>${ui("Template")}</span></div>`;
}

async function loadRemoteLibrary(force = false) {
  if (!force && state.remoteLibraryState === "loading") return;
  state.remoteLibraryState = "loading";
  state.remoteLibraryError = "";
  if (state.page === "explore") renderPage();
  try {
    const response = await invoke("fetch_remote_library");
    state.remoteLibrary = response.widgets;
    state.libraryDownloadAllowed = response.downloadAllowed === true;
    state.remoteLibraryState = "ready";
    state.communityLastCheckedAt = Date.now();
    state.communityUpdates = (state.libraryDownloadAllowed ? state.remoteLibrary : []).map((remote) => {
      const installed = widgetCatalog.find((item) => item.id === remote.id && item.local);
      return installed && compareVersions(remote.version, installed.version) > 0
        ? { widgetId: remote.id, installedVersion: installed.version, availableVersion: remote.version, displayName: remote.displayName }
        : null;
    }).filter(Boolean);
  } catch (error) {
    state.remoteLibrary = [];
    state.remoteLibraryState = "error";
    state.remoteLibraryError = String(error);
  }
  if (state.page === "explore" || state.page === "library") renderPage();
}

function bindExplorePage() {
  document.getElementById("remote-widget-search")?.addEventListener("input", (event) => {
    state.remoteSearch = event.target.value;
    renderPage();
  });
  document.getElementById("refresh-remote-library")?.addEventListener("click", () => loadRemoteLibrary(true));
  document.getElementById("retry-remote-library")?.addEventListener("click", () => loadRemoteLibrary(true));
  document.querySelector("[data-library-release]")?.addEventListener("click", () => openExternalUrl(officialReleases));
  document.querySelectorAll("[data-download-remote]").forEach((button) => {
    button.addEventListener("click", () => downloadAndReviewWidget(button.dataset.downloadRemote, button));
  });
}

async function downloadAndReviewWidget(widgetId, button = null) {
  if (button) button.disabled = true;
  setStatus("Downloading and verifying widget package…");
  try {
    const download = await invoke("download_remote_widget", { widgetId });
    setStatus("Package verified");
    await openWidgetInstall(download.source, download.advertisedPermissions);
  } catch (error) {
    if (String(error) === "unsupported_app_version") {
      state.libraryDownloadAllowed = false;
      state.page = "explore";
      setStatus("Downloads are unavailable for this version");
      render();
      return;
    }
    setStatus("Download failed: {error}", { error });
    if (button) button.disabled = false;
  }
}

async function removeCommunityWidget(widgetId, ask = true) {
  const manifest = widgetCatalog.find((item) => item.id === widgetId) ||
    (state.runtimeCatalog.widgets || []).find((item) => item.id === widgetId && !item.trusted);
  if (!manifest || manifest.trusted ||
      (!manifest.local && manifest.renderer !== "declarative" && manifest.renderer !== "native" && manifest.renderer !== "web")) return;
  const title = manifest.title || manifest.displayName || widgetId;
  if (ask && !window.confirm(t("Remove {title}? All instances and saved settings for this widget will be removed.", { title }))) return;
  try {
    await invoke("remove_community_widget", { widgetId });
    state.settings.widgets = state.settings.widgets.filter((item) => item.design !== widgetId);
    state.settings.rotationDesigns = state.settings.rotationDesigns.filter((id) => id !== widgetId);
    state.communityUpdates = state.communityUpdates.filter((item) => item.widgetId !== widgetId);
    state.runtimeCatalog.widgets = (state.runtimeCatalog.widgets || []).filter((item) => item.id !== widgetId);
    widgetCatalog = widgetCatalog.filter((item) => item.id !== widgetId);
    const defaultIndex = defaultWidgets.findIndex((item) => item.design === widgetId);
    if (defaultIndex >= 0) defaultWidgets.splice(defaultIndex, 1);
    defaults.rotationDesigns = defaults.rotationDesigns.filter((id) => id !== widgetId);
    if (state.settings.activeDesign === widgetId) state.settings.activeDesign = "codex-status";
    if (state.modalWidgetId === widgetId) state.modalWidgetId = "";
    await saveSettings(`${title} removed`);
    render();
  } catch (error) {
    setStatus("Remove failed: {error}", { error });
  }
}

function developerPage() {
  const entries = state.runtimeCatalog.widgets || [];
  const community = entries.filter((item) => !item.trusted);
  const renderHealth = state.webRenderHealth || {};
  return `${pageHeader("developer")}
    <div class="developer-grid">
    <section class="fluent-card channel-card developer-card developer-folder-card">
      <div class="developer-card-head"><span class="widget-icon"><span class="material-symbols-outlined">folder_open</span></span><div><h3>${ui("Community widget folder")}</h3><p>${ui("Install and manage local development packages.")}</p></div></div>
      <code class="developer-path">${escapeHtml(state.communityWidgetsDir || "%LocalAppData%\\TaskbarWidgets\\CommunityWidgets")}</code>
      <div class="developer-actions">
        <button class="accent-action" id="open-community-folder" type="button"><span class="material-symbols-outlined">folder_open</span><span>${ui("Open Folder")}</span></button>
        <button class="secondary-action" id="install-community-folder" type="button"><span class="material-symbols-outlined">add</span><span>${ui("Install Folder")}</span></button>
        <button class="secondary-action" id="install-community-package" type="button"><span class="material-symbols-outlined">download</span><span>${ui("Install .twidget")}</span></button>
        <button class="secondary-action" id="reload-community-catalog" type="button"><span class="material-symbols-outlined">sync</span><span>${ui("Reload")}</span></button>
      </div>
    </section>
    <section class="fluent-card channel-card developer-card">
      <div class="developer-card-head"><span class="widget-icon"><span class="material-symbols-outlined">developer_board</span></span><div><h3>${ui("Web renderer diagnostics")}</h3><p>${ui("Runtime state for approved web widgets.")}</p></div></div>
      <div class="diagnostics-card">
        ${statusRow("Active installation", state.appDir || "Unavailable")}
        ${statusRow("RenderHost", t(renderHealth.status || "stopped"))}
        ${statusRow("Isolation", "Separate process · WebView2 Composition")}
        ${renderHealth.error ? statusRow("Last error", renderHealth.error) : ""}
      </div>
      <p class="developer-note">${ui("RenderHost and Edge processes stay stopped until an approved web widget is enabled.")}</p>
    </section>
    </div>
    <section class="widget-library-list" aria-label="${ui("Community validation results")}">
      ${community.length ? community.map((item) => `<article class="widget-library-row ${item.valid ? "enabled" : ""}">
        <div class="widget-icon"><span class="material-symbols-outlined">${item.valid ? "check_circle" : "warning"}</span></div>
        <div class="widget-library-copy"><div class="widget-library-title"><h3>${escapeHtml(item.displayName || item.id)}</h3><span>${ui(item.valid ? "Local / Unverified" : "Rejected")}</span></div>
        <p>${escapeHtml(item.error || (item.valid ? `${item.id} · ${item.version}` : "Validation failed"))}</p></div>
        <button class="icon-button" data-remove-community="${escapeAttr(item.id)}" type="button" title="${ui("Remove local widget")}"><span class="material-symbols-outlined">close</span></button>
      </article>`).join("") : `<div class="library-empty"><strong>${ui("No local widgets")}</strong><span>${ui("Copy a widget folder here or run twdev dev.")}</span></div>`}
    </section>
    <section class="fluent-card channel-card developer-card developer-cli-card">
      <div class="developer-card-head"><span class="widget-icon"><span class="material-symbols-outlined">terminal</span></span><div><h3>${ui("Developer CLI")}</h3><p>${ui("Common commands for creating and validating a widget.")}</p></div></div>
      <div class="developer-command-list"><code>twdev init com.example.clock</code><code>twdev validate ./com.example.clock</code><code>twdev dev ./com.example.clock</code><code>twdev pack ./com.example.clock</code></div>
    </section>
    ${inlineStatus()}`;
}

function bindDeveloperPage() {
  document.getElementById("open-community-folder")?.addEventListener("click", async () => {
    try { await invoke("open_widget_libraries"); setStatus("Community folder opened"); }
    catch (error) { setStatus("Open failed: {error}", { error }); }
  });
  const installFromPicker = async (directory) => {
    try {
      const source = await window.__TAURI__.dialog.open(directory
        ? { directory: true, multiple: false }
        : { multiple: false, filters: [{ name: "Taskbar Widget", extensions: ["twidget"] }] });
      if (!source) return;
      await openWidgetInstall(source);
    } catch (error) { setStatus("Install failed: {error}", { error }); }
  };
  document.getElementById("install-community-folder")?.addEventListener("click", () => installFromPicker(true));
  document.getElementById("install-community-package")?.addEventListener("click", () => installFromPicker(false));
  document.querySelectorAll("[data-remove-community]").forEach((button) => {
    button.addEventListener("click", async () => {
      const id = button.dataset.removeCommunity;
      await removeCommunityWidget(id, true);
    });
  });
  document.getElementById("reload-community-catalog")?.addEventListener("click", async () => {
    try {
      const loaded = await invoke("load_state");
      applyRuntimeCatalog(loaded.widgetCatalog);
      state.runtimeCatalog = loaded.widgetCatalog || { widgets: [] };
      state.webRenderHealth = loaded.webRenderHealth || {};
      setStatus("Catalog reloaded"); render();
    } catch (error) { setStatus("Reload failed: {error}", { error }); }
  });
}

function helpPage() {
  return `${pageHeader("help")}
    <section class="fluent-card help-intro">
      <span class="help-mark"><span class="material-symbols-outlined">help</span></span>
      <div><h3>${ui("How can we help?")}</h3><p>${ui("Start with the project documentation, ask the community, or send feedback directly through GitHub Issues.")}</p></div>
    </section>
    <section class="help-link-grid" aria-label="${ui("Project links")}">
      ${helpLinkCard("github", "terminal", "GitHub", "Source code, releases, documentation, and issue tracking.")}
      ${helpLinkCard("reddit", "forum", "Reddit", "Join the Taskbar Widgets discussion and share widget ideas.")}
      ${helpLinkCard("x", "chat_bubble", "X", "Follow project announcements and short development updates.")}
    </section>
    <section class="fluent-card help-steps">
      <h3>${ui("Quick help")}</h3>
      <div class="help-step"><span>1</span><div><strong>${ui("A widget is not visible")}</strong><p>${ui("Open Installed, turn the widget on, then check Explorer Integration under Settings.")}</p></div></div>
      <div class="help-step"><span>2</span><div><strong>${ui("A community widget will not install")}</strong><p>${ui("Open Developer and review its validation result and requested permissions.")}</p></div></div>
      <div class="help-step"><span>3</span><div><strong>${ui("Something is not working")}</strong><p>${ui("Use Feedback in the sidebar to open a pre-filled GitHub issue.")}</p></div></div>
    </section>
    ${inlineStatus()}`;
}

function helpLinkCard(key, icon, title, description) {
  return `<button class="fluent-card help-link-card" data-external-url="${escapeAttr(supportLinks[key])}" type="button">
    <span class="widget-icon"><span class="material-symbols-outlined">${icon}</span></span>
    <span><strong>${escapeHtml(title)}</strong><small>${ui(description)}</small></span>
    <span class="material-symbols-outlined">open_in_new</span>
  </button>`;
}

function bindExternalLinks() {
  document.querySelectorAll("[data-external-url]").forEach((button) => {
    button.addEventListener("click", () => openExternalUrl(button.dataset.externalUrl));
  });
}

async function openExternalUrl(url) {
  if (!url) return;
  try {
    await window.__TAURI__.shell.open(url);
  } catch (error) {
    setStatus("Link could not be opened: {error}", { error });
  }
}

function pageHeader(pageId = state.page) {
  const meta = pageMeta[pageId];
  return `
    <header class="page-header">
      <div>
        <h2>${ui(meta.title)}</h2>
        <p>${ui(meta.description)}</p>
      </div>
      <div class="save-pill ${state.dirty ? "dirty" : ""}">
        <span class="material-symbols-outlined">${state.dirty ? "pending" : "check_circle"}</span>
        ${ui(state.dirty ? "Unsaved" : "Saved")}
      </div>
    </header>
  `;
}

function libraryPage() {
  const q = state.search.trim().toLocaleLowerCase(getLanguage());
  const filtered = widgetEntries().filter(({ widget, instance }) => {
    if (!q) return true;
    return [widget.title, widgetName(widget), widget.category, t(widget.category),
      widget.description, widgetDescription(widget), widget.authorName, instance ? weatherCity(instance) : ""]
      .join(" ").toLocaleLowerCase(getLanguage()).includes(q);
  });
  const checked = state.communityLastCheckedAt
    ? new Date(state.communityLastCheckedAt).toLocaleTimeString(getLanguage(), { hour: "2-digit", minute: "2-digit" })
    : "";
  const otherRows = filtered.filter(({ instance }) => !instance);
  const weatherRows = filtered.filter(({ instance }) => instance);
  return `
    ${pageHeader("library")}
    <section class="library-toolbar">
      <div class="search-box">
        <span class="material-symbols-outlined">search</span>
        <input id="widget-search" value="${escapeAttr(state.search)}" placeholder="${ui("Search widgets...")}" />
      </div>
      <div class="library-toolbar-actions">
        <span class="library-count">${ui(filtered.length === 1 ? "{count} widget" : "{count} widgets", { count: filtered.length })}${checked ? ` · ${ui("Checked: {time}", { time: checked })}` : ""}</span>
        <button class="secondary-action" id="check-community-updates" type="button"><span class="material-symbols-outlined">sync</span><span>${ui("Check Updates")}</span></button>
      </div>
    </section>

    <section class="widget-library-list" aria-label="${ui("Available widgets")}">
      ${filtered.length
        ? otherRows.map(({ widget }) => widgetLibraryRow(widget)).join("") +
          (weatherRows.length ? libraryWeatherGroup(weatherRows) : "")
        : `<div class="library-empty"><strong>${ui("No widgets found")}</strong><span>${ui("Try a different search.")}</span></div>`}
    </section>
  `;
}

function libraryWeatherGroup(rows) {
  return `
    <section class="widget-library-list weather-library" aria-labelledby="weather-library-title">
      <div class="weather-library-tools" data-library-weather-tools>
        <div class="weather-library-header">
          <h3 id="weather-library-title">${ui("Weather")}</h3>
          <div data-weather-editor ${state.libraryWeatherDraft === null ? "" : "hidden"}>
            <button class="accent-action" type="button" data-add-weather>
              <span class="material-symbols-outlined">add</span><span>${ui("Add city")}</span>
            </button>
          </div>
        </div>
        ${weatherCityAddForm(state.libraryWeatherDraft)}
      </div>
      ${rows.map(({ widget, instance }) => widgetLibraryRow(widget, instance)).join("")}
    </section>
  `;
}

function widgetLibraryRow(widget, instance) {
  const id = instance?.id || widget.id;
  const name = widgetEntryName(widget, instance);
  const enabled = isWidgetEnabled(id);
  const update = remoteUpdateFor(widget.id);
  return `
    <article class="widget-library-row ${enabled ? "enabled" : ""}" style="--accent:${widget.accent}" data-open-widget="${escapeAttr(id)}" role="button" tabindex="0" aria-label="${ui("Open {name} settings", { name })}">
      ${widgetThumbnail(t("{name} artwork", { name: widgetName(widget) }))}
      <div class="widget-library-copy">
        <div class="widget-library-title">
          <span class="widget-accent-dot"></span>
          <h3>${escapeHtml(name)}</h3>
          <span>${ui(widget.category)}</span>
        </div>
        <p>${escapeHtml(widgetDescription(widget))}</p>
        <small class="installed-author">${ui("By {author}", { author: widget.authorName || "Taskbar Widgets" })}</small>
        ${update ? `<div class="installed-update"><strong>${ui("Update available")}</strong><span>v${escapeHtml(widget.version)} → v${escapeHtml(update.version)}</span></div>` : ""}
      </div>
      <div class="installed-widget-actions">
        ${update ? `<button class="secondary-action compact-action" data-update-community="${escapeAttr(widget.id)}" type="button"><span class="material-symbols-outlined">sync</span><span>${ui("Update")}</span></button>` : ""}
        ${widget.local ? `<button class="native-icon-action danger-action" data-remove-installed="${escapeAttr(widget.id)}" type="button" title="${ui("Remove widget")}" aria-label="${ui("Remove {name}", { name: widgetName(widget) })}"><span class="material-symbols-outlined">delete</span></button>` : ""}
        ${toggleButton(id, name)}
      </div>
    </article>
  `;
}

function toggleButton(id, name = widgetName(widgetById(id))) {
  const enabled = isWidgetEnabled(id);
  const label = ui(enabled ? "Disable {name}" : "Enable {name}", { name });
  return `<label class="widget-toggle-control" title="${label}">
    <span>${ui(enabled ? "On" : "Off")}</span>
    <span class="win-toggle"><input type="checkbox" data-toggle-widget="${escapeAttr(id)}" ${enabled ? "checked" : ""} aria-label="${label}" /><span><i></i></span></span>
  </label>`;
}

function rotationPage() {
  const queue = state.settings.rotationDesigns;
  return `
    ${pageHeader("rotation")}
    <section class="rotation-header">
      <div>
        <h3>${ui("Active Sequence")}</h3>
        <p>${ui("Choose widgets and arrange the order used by Slider Rotation.")}</p>
      </div>
      ${settingToggle("rotationEnabled", "Enable Rotation", state.settings.rotationEnabled, "large")}
    </section>

    <div class="rotation-layout">
      <section class="sequence-column">
        <div class="sequence-head">
          <h3><span class="material-symbols-outlined">view_timeline</span> ${ui("Active Sequence")}</h3>
          <button class="text-action" id="enable-all-rotation" type="button">
            <span class="material-symbols-outlined">add</span>
            ${ui("Add Widgets")}
          </button>
        </div>
        <div class="sequence-list">
          ${queue.map((id, index) => sequenceItem(id, index)).join("")}
          <div class="drop-zone">${ui("Drop new widget here")}</div>
        </div>
      </section>
      <aside class="rotation-options fluent-card">
        <div class="rotation-option-copy"><span class="material-symbols-outlined">history</span><div><strong>${ui("Slide Interval")}</strong><p>${ui("Time before moving to the next widget.")}</p></div></div>
        <div class="rotation-interval-input"><input type="number" min="5" max="3600" data-setting="rotationIntervalSecs" value="${escapeAttr(state.settings.rotationIntervalSecs)}" /><span>${ui("sec")}</span></div>
        <div class="rotation-summary"><span>${queue.length}</span><small>${ui("widgets in sequence")}</small></div>
      </aside>
    </div>
    ${inlineStatus()}
  `;
}

function sequenceItem(id, index) {
  const widget = widgetById(id);
  return `
    <article class="sequence-item" draggable="true" data-sequence-id="${widget.id}" style="--accent:${widget.accent}">
      <div class="drag-handle"><span class="material-symbols-outlined">drag_indicator</span></div>
      <div class="sequence-icon"><span class="material-symbols-outlined">${widget.icon}</span></div>
      <div class="sequence-copy">
        <strong>${escapeHtml(widgetName(widget))}</strong>
        <small>${ui("Queue #{position}", { position: index + 1 })}</small>
      </div>
      <select data-transition="${widget.id}">
        <option value="fade">${ui("Fade")}</option>
        <option value="slide_up" selected>${ui("Slide Up")}</option>
        <option value="slide_left">${ui("Slide Left")}</option>
      </select>
      <button class="icon-button" data-move="${widget.id}" data-dir="-1" ${index === 0 ? "disabled" : ""} type="button">
        <span class="material-symbols-outlined">keyboard_arrow_up</span>
      </button>
      <button class="icon-button" data-move="${widget.id}" data-dir="1" ${index === state.settings.rotationDesigns.length - 1 ? "disabled" : ""} type="button">
        <span class="material-symbols-outlined">keyboard_arrow_down</span>
      </button>
      <button class="icon-button danger" data-remove-rotation="${widget.id}" type="button">
        <span class="material-symbols-outlined">close</span>
      </button>
    </article>
  `;
}

function settingsPage() {
  const current = widgetById(state.settings.activeDesign);
  const selected = current.id === weatherDesign ? activeWidget().id : current.id;
  return `
    ${pageHeader("settings")}
    <div class="settings-stack">
      <section class="fluent-card settings-section">
        <div class="setting-row">
          <div><strong>${ui("Language")}</strong><p>${ui("Choose the display language for Settings.")}</p></div>
          <select id="settings-language" aria-label="${ui("Language")}">
            ${Object.entries(languages).map(([id, label]) =>
              `<option value="${id}" lang="${id}" ${id === getLanguage() ? "selected" : ""}>${ui(label)}</option>`).join("")}
          </select>
        </div>
      </section>
      <section class="fluent-card settings-section">
        <div class="setting-row">
          <div><strong>${ui("Automatic error reporting")}</strong><p>${ui(state.telemetryConsent === true ? "Reporting is on" : "Reporting is off")}</p></div>
          <button class="secondary-action" id="reporting-settings" type="button">${ui("Manage reporting")}</button>
        </div>
      </section>
      <section class="fluent-card settings-section">
        <div class="settings-section-head"><div class="section-title"><span class="material-symbols-outlined">tune</span><div><h3>${ui("Current Widget Settings")}</h3><p>${ui("Choose a widget, then adjust only its available options.")}</p></div></div></div>
        <div class="current-widget-toolbar">
          <div class="current-widget-identity" style="--accent:${current.accent}">
            <span class="widget-icon"><span class="material-symbols-outlined">${current.icon}</span></span>
            <div><strong>${escapeHtml(widgetName(current))}</strong><small>${ui(current.category)} · ${ui(activeWidget().enabled ? "Enabled" : "Disabled")}</small></div>
          </div>
          <label class="widget-select-field"><span>${ui("Widget")}</span><select id="active-widget-select">
            ${widgetEntries().map(({ widget, instance }) => {
              const id = instance?.id || widget.id;
              return `<option value="${escapeAttr(id)}" ${selected === id ? "selected" : ""}>${escapeHtml(widgetEntryName(widget, instance))}</option>`;
            }).join("")}
          </select></label>
        </div>
        <div class="current-widget-fields">
          ${current.id.startsWith("system-") ? systemMeterTabs() : ""}
          ${currentWidgetSettingsFields()}
        </div>
      </section>

      ${taskbarFoldersSettingsCard()}

      <section class="fluent-card settings-section">
        <div class="settings-section-head"><div class="section-title"><span class="material-symbols-outlined">extension</span><div><h3>${ui("Explorer Integration")}</h3><p>${ui("Control the taskbar runtime without restarting Windows.")}</p></div></div></div>
        ${runtimeControlPanel()}
      </section>

      <section class="fluent-card settings-section danger-section">
        <div class="settings-section-head"><div class="section-title"><span class="material-symbols-outlined">warning</span><div><h3>${ui("Danger Zone")}</h3><p>${ui("Restore the last settings saved on this computer.")}</p></div></div></div>
        <div class="setting-row">
          <div><strong>${ui("Reset to Saved Settings")}</strong><p>${ui("Discard unsaved local edits and reload the settings file.")}</p></div>
          <button class="outline-danger" id="reset-settings" type="button">${ui("Reset")}</button>
        </div>
      </section>
    </div>
    ${actionFooter()}
  `;
}

function openTelemetryConsent() {
  if (document.getElementById("telemetry-consent")) return;
  const dialog = document.createElement("dialog");
  dialog.id = "telemetry-consent";
  dialog.className = "reporting-dialog";
  dialog.setAttribute("aria-labelledby", "reporting-title");
  const detailItems = [
    "Error reports record the failing component, error type, code location when available, and how often it occurred. They omit error text, logs, and file paths.",
    "Windows build and Taskbar Widgets version help identify which releases and Windows builds are affected.",
    "RAM and CPU are sampled from the Taskbar Widgets background process. The report includes the average RAM used and average share of available CPU capacity.",
    "Widget usage records the widget ID and how long it was switched on or active on the taskbar. In rotation mode, only the displayed widget is counted as active. Widget settings and contents are omitted.",
    "A random ID created for reporting links reports from the same Windows user installation. It is unrelated to your account or hardware identifiers.",
    "The application sends a report about once an hour while it runs. You can turn reporting off at any time in Settings. This stops future reports and discards unsent data.",
  ];
  dialog.innerHTML = `<form class="reporting-form">
    <h2 id="reporting-title">${ui("Automatic error reporting")}</h2>
    <p>${ui("Automatic reports help us find and fix errors in Taskbar Widgets. Would you like to enable error and usage reporting?")}</p>
    <label class="reporting-choice"><input name="enabled" type="checkbox" ${state.telemetryConsent !== false ? "checked" : ""}>${ui("Send error and usage reports")}</label>
    <details class="reporting-details"><summary>${ui("Details")}</summary><ul>${detailItems.map((item) => `<li>${ui(item)}</li>`).join("")}</ul></details>
    <p class="reporting-error" role="alert" hidden></p>
    <footer><button class="accent-action" type="submit">${ui("Save")}</button></footer>
  </form>`;
  dialog.addEventListener("close", () => dialog.remove(), { once: true });
  dialog.querySelector("form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const form = event.currentTarget;
    const button = form.querySelector("button");
    const enabled = form.elements.enabled.checked;
    button.disabled = true;
    try {
      await invoke("save_telemetry_consent", { enabled });
      state.telemetryConsent = enabled;
      dialog.close();
      if (state.page === "settings") {
        renderPage();
        document.getElementById("reporting-settings")?.focus();
      }
    } catch {
      const error = dialog.querySelector(".reporting-error");
      error.textContent = t("Reporting preference could not be saved. Try again.");
      error.hidden = false;
      button.disabled = false;
    }
  });
  document.body.append(dialog);
  dialog.showModal();
  dialog.querySelector("input").focus();
}

function taskbarFoldersSettingsCard() {
  const feature = state.taskbarFolders || {};
  const folders = Array.isArray(feature.folders) ? feature.folders : [];
  const enabled = Boolean(feature.enabled);
  const folderRows = folders.length
    ? folders.map((folder) => {
        const members = Array.isArray(folder.members) ? folder.members : [];
        return `<div class="setting-row">
          <div><strong>${escapeHtml(folder.name || "Apps")}</strong><p>${escapeHtml(members.map((member) => member.label || member.appId).join(" · "))}</p></div>
          <span class="status-chip">${ui(members.length === 1 ? "{count} app" : "{count} apps", { count: members.length })}</span>
        </div>`;
      }).join("")
    : `<div class="setting-row"><div><strong>${ui("No folders yet")}</strong><p>${ui("Turn the feature on, then drag one pinned taskbar app over another.")}</p></div><span class="status-chip">${ui("Ready")}</span></div>`;
  return `<section class="fluent-card settings-section">
    <div class="settings-section-head"><div class="section-title"><span class="material-symbols-outlined">folder_copy</span><div><h3>${ui("Taskbar Folders")}</h3><p>${ui("Group pinned applications inside their real taskbar button slot. This is a Windows integration feature, not a widget.")}</p></div></div></div>
    <div class="setting-row">
      <div><strong>${ui("Enable Taskbar Folders")}</strong><p>${ui("Drag a taskbar icon onto another icon. Hover over the closed folder to reveal its apps.")}</p></div>
      <label class="win-toggle"><input id="taskbar-folders-enabled" type="checkbox" ${enabled ? "checked" : ""} /><span><i></i></span></label>
    </div>
    ${folderRows}
    <div class="setting-row">
      <div><strong>${ui("Restore native taskbar icons")}</strong><p>${ui("Clears every folder and immediately restores the original application buttons.")}</p></div>
      <button class="outline-danger" id="clear-taskbar-folders" type="button" ${folders.length ? "" : "disabled"}>${ui("Clear folders")}</button>
    </div>
  </section>`;
}

function systemMeterTabs() {
  const ids = ["system-cpu", "system-storage", "system-disk-usage", "system-network", "system-memory"];
  const widgets = state.settings.widgets.filter((widget) => ids.includes(widget.design)).sort((a, b) => a.order - b.order);
  return `<div class="system-meter-tabs" aria-label="${ui("System meter order")}">
    ${widgets.map((widget) => `<button draggable="true" data-system-meter-tab="${widget.design}" class="${state.settings.activeDesign === widget.design ? "active" : ""}" type="button">
      <span class="system-tab-check"><input type="checkbox" data-system-tab-enabled="${widget.design}" ${widget.enabled ? "checked" : ""} aria-label="${ui("Enable {name}", { name: widgetName(widgetById(widget.design)) })}" /></span>
      <span>${escapeHtml(widgetName(widgetById(widget.design)))}</span><i></i>
    </button>`).join("")}
  </div>`;
}

function currentWidgetSettingsFields() {
  const id = state.settings.activeDesign;
  const manifest = widgetById(id);
  if (manifest?.local) return communityWidgetSettingsFields(manifest);
  if (id.startsWith("system-")) return systemWidgetSettingsFields(id);
  if (id === weatherDesign) return weatherSettingsFields(activeWidget());
  if (id === "discord-voice") {
    const discordWidget = activeWidget();
    const discordDisplayMode = discordWidget.settings?.displayMode || "avatars";
    const helperStatus = state.voiceHelperInstalled ? "Installed" : "Optional";
    const helperAction = state.voiceHelperInstalled
      ? `<button class="outline-danger" data-remove-voice-helper type="button" ${state.voiceHelperBusy ? "disabled" : ""}><span class="material-symbols-outlined">delete</span><span>${ui("Remove helper")}</span></button>`
      : `<button class="accent-action" data-install-voice-helper type="button" ${state.voiceHelperBusy ? "disabled" : ""}><span class="material-symbols-outlined">bolt</span><span>${ui("Enable instant detection")}</span></button>`;
    return `
      ${settingToggle("discordEnabled", "Discord Detection", state.settings.discordEnabled)}
      ${settingToggle("discordBackgroundEnabled", "Widget Background", state.settings.discordBackgroundEnabled)}
      ${instanceRadioSetting("displayMode", "Theme", discordDisplayMode, [["avatars", "Avatars"], ["channel", "Voice room"]])}
      <div class="setting-row">
        <div><strong>${ui("Local Discord Detection")}</strong><p>${ui("Reads the active voice channel and participant rows from the normal Discord window. No Discord application, OAuth login, or client secret is required.")}</p></div>
        <span class="status-chip">${ui("Automatic")}</span>
      </div>
      <div class="voice-helper-card">
        <div class="voice-helper-head">
          <div><strong>${ui("Instant Speaking Detection")}</strong><p>${ui("Makes the green speaking ring react immediately instead of waiting for Discord's periodic status update.")}</p></div>
          <span class="status-chip">${ui(helperStatus)}</span>
        </div>
        ${state.voiceHelperInstalled
          ? settingToggle("discordRealTimeVoiceEnabled", "Use instant detection", state.settings.discordRealTimeVoiceEnabled)
          : ""}
        <div class="discord-trust-note">
          <span class="material-symbols-outlined">verified_user</span>
          <p><strong>${ui("Discord stays untouched.")}</strong> ${ui("Taskbar Widgets never changes Discord, adds anything to it, or listens to or records your calls. The optional Windows helper only notices when someone starts or stops speaking so the green ring can react instantly.")}</p>
        </div>
        <p class="voice-helper-consent">${ui("Windows asks for permission once when this helper is installed or removed. It runs only when instant detection is enabled.")}</p>
        ${state.voiceHelperBusy ? `<p class="voice-helper-feedback">${ui("Waiting for Windows approval…")}</p>` : ""}
        <div class="voice-helper-actions">${helperAction}</div>
      </div>
    `;
  }
  if (id === "media-player") {
    return `
      ${settingToggle("mediaDarkMode", "Dark Mode", state.settings.mediaDarkMode)}
      ${settingToggle("mediaShowControls", "Media Controls", state.settings.mediaShowControls)}
      ${selectSetting("mediaControlsPosition", "Controls Position", "Place previous, play or pause, and next before or after the media information.", state.settings.mediaControlsPosition, [["left", "Left"], ["right", "Right"]])}
      ${settingToggle("mediaShowVisualizer", "Real-time Audio Visualizer", state.settings.mediaShowVisualizer)}
      ${selectSetting("mediaVisualizerPosition", "Visualizer Position", "Place the visualizer before or after the media widget.", state.settings.mediaVisualizerPosition, [["left", "Left"], ["right", "Right"]])}
      ${rangeSetting("mediaVisualizerBarCount", "Visualizer Bars", "Number of frequency bars.", state.settings.mediaVisualizerBarCount, 1, 20)}
      ${settingToggle("mediaVisualizerCentered", "Centered Bars", state.settings.mediaVisualizerCentered)}
      ${settingToggle("mediaVisualizerBaseline", "Visualizer Baseline", state.settings.mediaVisualizerBaseline)}
      ${settingToggle("mediaVisualizerBaselineAutoHide", "Hide Baseline During Silence", state.settings.mediaVisualizerBaselineAutoHide)}
      ${rangeSetting("mediaVisualizerSensitivity", "Audio Sensitivity", "Raise quiet audio into view.", state.settings.mediaVisualizerSensitivity, 1, 3)}
      ${rangeSetting("mediaVisualizerPeakLevel", "Peak Level", "Calibrate the maximum bar height.", state.settings.mediaVisualizerPeakLevel, 1, 3)}
      ${settingToggle("mediaShowPauseOverlay", "Pause Cover Overlay", state.settings.mediaShowPauseOverlay)}
      ${settingToggle("mediaHideWhenInactive", "Hide Without Media", state.settings.mediaHideWhenInactive)}
      ${settingToggle("mediaAutoHidePaused", "Hide While Paused", state.settings.mediaAutoHidePaused)}
      ${settingToggle("mediaScrollingEnabled", "Scroll Long Titles", state.settings.mediaScrollingEnabled)}
      ${rangeSetting("mediaScrollingSpeed", "Title Scroll Speed", "Pixels per second.", state.settings.mediaScrollingSpeed, 1, 100, " px/s")}
      ${mediaDiagnostics()}
    `;
  }
  if (id === "steam-download") {
    return `
      <div class="setting-row">
        <div><strong>${ui("Steam Source")}</strong><p>${ui("Reads local Steam manifests and content logs from the installed Steam client.")}</p></div>
        <span class="status-chip">${ui("Automatic")}</span>
      </div>
    `;
  }
  if (id === "weather-static") return "";
  return `
    ${textSetting("codexApiEndpoint", "API Endpoint", "Custom API endpoint URL.", state.settings.codexApiEndpoint, "https://api.example.com")}
    ${textSetting("codexProjectFilter", "Project Filter", "Filter displayed projects by name.", state.settings.codexProjectFilter, "my-project")}
  `;
}

function communityWidgetSettingsFields(manifest) {
  const widget = activeWidget();
  const values = widget.settings || (widget.settings = {});
  const permissions = permissionEntries(manifest.permissions);
  const fields = (manifest.settings || []).map((setting) => {
    const value = values[setting.key] ?? setting.default;
    if (setting.type === "boolean") return instanceToggle(setting.key, setting.label || setting.key, setting.description || t("Widget setting"), Boolean(value));
    if (setting.type === "number") return instanceNumberSetting(setting.key, setting.label || setting.key, setting.description || t("Widget setting"), value, setting.minimum ?? 0, setting.maximum ?? 1000000, setting.step ?? 1);
    if (setting.type === "select" && Array.isArray(setting.options)) return instanceSelectSetting(setting.key, setting.label || setting.key, setting.description || t("Widget setting"), value, setting.options.map((option) => [option.value, option.label || option.value]));
    return `<div class="setting-block"><div class="setting-head"><div><strong>${escapeHtml(setting.label || setting.key)}</strong><p>${escapeHtml(setting.description || t("Widget setting"))}</p></div></div><input class="text-input" type="${setting.type === "secret" ? "password" : "text"}" data-instance-setting="${escapeAttr(setting.key)}" value="${escapeAttr(value ?? "")}" /></div>`;
  });
  fields.unshift(`<div class="setting-row"><div><strong>${ui("Trust")}</strong><p>${ui("Local folders are not reviewed by the Taskbar Widgets registry.")}</p></div><span class="status-chip">${ui("Local / Unverified")}</span></div>`);
  if (permissions.length) fields.unshift(`<div class="setting-block"><div class="setting-head"><div><strong>${ui("Requested permissions")}</strong><p>${escapeHtml(permissions.map(permissionLabel).join(" · "))}</p></div></div></div>`);
  return fields.join("");
}

function systemWidgetSettingsFields(id) {
  const widget = activeWidget();
  const values = widget.settings || (widget.settings = {});
  const defaultMode = id === "system-cpu" ? "bar" : id === "system-memory" ? "pie" : "text";
  const mode = values.displayMode || defaultMode;
  const fields = [
    instanceRadioSetting("displayMode", "Type", mode, [["bar", "Bar"], ["pie", "Pie"], ["text", "Text"]]),
  ];
  if (id !== "system-disk-usage") fields.push(instanceRangeSetting("refreshSeconds", "Refresh Rate", "Sampling interval used by this meter.", Number(values.refreshSeconds ?? 3), 0.1, 10, 0.1, " Seconds"));
  if (mode === "text") fields.push(instanceToggle("boldText", "Bold text", "Use heavier lettering for taskbar readings.", values.boldText === true));
  if (mode !== "text") fields.push(instanceColorSetting("outlineColor", "Outline", values.outlineColor || (id === "system-memory" ? "systemAccent" : "#FFFFFFFF")));
  if (id === "system-cpu") {
    fields.push(instanceToggle("showIndividualCores", "Show Individual Cores", "Draw one meter for each logical core.", values.showIndividualCores !== false));
    if (values.showIndividualCores !== false) fields.push(instanceToggle("combineLogicalCores", "Combine Logical Cores", "Combine adjacent logical cores into physical-core pairs.", values.combineLogicalCores === true));
    fields.push(instanceToggle("separateUtilization", "Separate User / Privileged Utilization", "Show user and privileged activity as separate colors.", values.separateUtilization !== false));
    if (values.separateUtilization !== false) {
      fields.push(instanceColorSetting("systemColor", "System", values.systemColor || "#FFFFFFFF"));
      fields.push(instanceColorSetting("userColor", "User", values.userColor || "systemAccent"));
    } else {
      fields.push(instanceColorSetting("cpuColor", "CPU", values.cpuColor || "systemAccent"));
    }
  }
  if (id === "system-storage") {
    fields.push(instanceColorSetting("readColor", "Read", values.readColor || "#FFFFFFFF"));
    fields.push(instanceColorSetting("writeColor", "Write", values.writeColor || "#FFFFFFFF"));
    fields.push(instanceSelectSetting("diskId", "Disk", "Use all physical disks or a counter discovered by the loader.", values.diskId || "_Total", sourceOptions(values.diskId, "_Total", "All disks", state.systemSources.disks)));
  }
  if (id === "system-network") {
    fields.push(instanceColorSetting("sendColor", "Send", values.sendColor || "systemAccent"));
    fields.push(instanceColorSetting("receiveColor", "Receive", values.receiveColor || "systemAccent"));
    fields.push(instanceSelectSetting("interfaceId", "Network Interface", "All sums every active interface.", values.interfaceId || "all", sourceOptions(values.interfaceId, "all", "All interfaces", state.systemSources.interfaces)));
    if (mode !== "text") {
      fields.push(instanceToggle("autoBandwidth", "Automatically Detect Bandwidth", "Use the link speed reported by Windows.", values.autoBandwidth !== false));
      if (values.autoBandwidth === false) fields.push(instanceNumberSetting("bandwidthKiloBytes", "Bandwidth (KiloBytes)", "Manual capacity used for bar and pie utilization.", values.bandwidthKiloBytes || 125000, 1, 1000000000, 1));
    }
  }
  if (id === "system-memory") {
    fields.push(instanceColorSetting("usedColor", "Memory Used", values.usedColor || "systemAccent"));
  }
  if (id === "system-disk-usage") {
    fields.push(instanceSelectSetting("drive", "Drive", "Choose a local drive or a mapped network drive.", values.drive || "system", sourceOptions(values.drive, "system", "Windows drive", state.systemSources.drives)));
    fields.push(instanceColorSetting("usedColor", "Used space", values.usedColor || "systemAccent"));
  }
  return fields.join("");
}

function weatherSettingsFields(widget) {
  const values = widget.settings;
  return `
    <div class="setting-block" data-weather-settings="${escapeAttr(widget.id)}">
      <div data-weather-editor>
        <label class="weather-city-label">
          <strong>${ui("City")}</strong>
          <input class="text-input" data-weather-city value="${escapeAttr(weatherCity(widget))}" />
        </label>
        <div class="weather-city-actions">
          <button class="secondary-action" type="button" data-add-weather>${ui("Add city")}</button>
          ${weatherInstances().length > 1 ? `<button class="outline-danger" type="button" data-remove-weather>${ui("Remove city")}</button>` : ""}
        </div>
      </div>
      ${weatherCityAddForm()}
    </div>
    ${instanceSelectSetting("temperatureUnit", "Temperature Unit", "Display format.", values.temperatureUnit || "C", [["C", "Celsius"], ["F", "Fahrenheit"]])}
    ${instanceSelectSetting("clockDisplay", "Time and date", "Show or hide the forecast update time.", values.clockDisplay || "24h", [["24h", "24-hour"], ["12h", "12-hour"], ["hidden", "Hidden"]])}
  `;
}

function weatherCityAddForm(draft = null) {
  return `
    <form data-weather-add-form ${draft === null ? "hidden" : ""} novalidate>
      <label class="weather-city-label">
        <strong>${ui("New city")}</strong>
        <input class="text-input" data-new-weather-city value="${escapeAttr(draft ?? "")}" required />
      </label>
      <div class="weather-city-actions">
        <button class="accent-action" type="submit">${ui("Add city")}</button>
        <button class="secondary-action" type="button" data-cancel-add-weather>${ui("Cancel")}</button>
      </div>
    </form>
  `;
}

function sourceOptions(current, fallbackId, fallbackName, source) {
  const options = [[fallbackId, fallbackName]];
  for (const item of source || []) {
    if (!options.some(([id]) => id === item.id)) options.push([item.id, item.name || item.id]);
  }
  if (current && !options.some(([id]) => id === current)) options.push([current, t("{name} (unavailable)", { name: current })]);
  return options;
}

function updateMessage(update) {
  const kind = {
    checking: "Checking for updates...",
    current: "System is up to date",
    available: "Update available",
    downloading: "Downloading update...",
    ready: "Update installer is ready",
    installing: "Installer downloaded. Starting setup...",
    "no-release": "No GitHub release was found.",
    error: "Update check failed",
  };
  return t(Object.hasOwn(kind, update.state) ? kind[update.state] : "Run a check to refresh update status.");
}

function updatesPage() {
  const update = state.updateStatus || {};
  const busy = isUpdateBusy(update);
  const downloading = update.state === "downloading";
  const installing = update.state === "installing" || updateInstallerLaunchInProgress;
  const current = update.currentVersion || "0.5.38";
  const latest = update.latestVersion || "Not checked";
  const checked = update.updatedAtUnix ? formatUnixTime(update.updatedAtUnix) : "Not checked";
  const isCurrent = update.state === "current" || (latest !== "Not checked" && latest.replace(/^v/i, "") === current.replace(/\.0$/, ""));
  return `
    ${pageHeader("updates")}
    <div class="updates-status fluent-card">
      <div class="status-orb ${isCurrent ? "ok" : "pending"}"><span class="material-symbols-outlined filled">${isCurrent ? "check_circle" : "new_releases"}</span></div>
      <div>
        <h3>${ui(isCurrent ? "System is up to date" : update.updateAvailable ? "Update available" : "Release status")}</h3>
        <p>${ui("Checked: {time}", { time: t(checked) })}</p>
      </div>
    </div>

    <div class="updates-layout">
      <section class="fluent-card channel-card">
        <h3>${ui("Update Channel")}</h3>
        <div class="segmented">
          <button class="active" type="button">${ui("Stable")}</button>
          <button disabled type="button">${ui("Dev")}</button>
        </div>
        <p>${ui("Currently on {channel}. The Dev channel is not available in this build.", { channel: t("Stable") })}</p>
      </section>

      <section class="fluent-card update-card">
        <div>
          <span class="status-chip">${ui(update.updateAvailable ? "Available" : "Stable")}</span>
          <h3>${ui(latest)}</h3>
          <p>${ui("Current: {version}", { version: current })}</p>
        </div>
        <div class="update-actions">
          <button class="accent-action" id="check-updates" ${busy ? "disabled" : ""} type="button">
            <span class="material-symbols-outlined">${busy ? "hourglass_top" : "sync"}</span>
            <span>${ui(downloading ? "Downloading" : busy ? "Checking" : "Check Updates")}</span>
          </button>
          <button class="secondary-action" id="install-update" ${!update.updateAvailable || busy || installing ? "disabled" : ""} type="button">
            <span class="material-symbols-outlined">${installing ? "hourglass_top" : "system_update_alt"}</span>
            <span>${ui(installing ? "Starting Setup" : downloading ? "Downloading" : "Install Update")}</span>
          </button>
        </div>
        <p class="${busy ? "pulse" : ""}" title="${escapeAttr(update.state === "error" ? update.message : "")}">${escapeHtml(updateMessage(update))}</p>
        ${updateProgressMarkup(update)}
      </section>

      <section class="fluent-card release-timeline">
        <h3><span class="material-symbols-outlined">history</span> ${ui("Release Timeline")}</h3>
        <div class="timeline-list">
          ${releaseTimelineMarkup()}
        </div>
      </section>
    </div>
    ${inlineStatus()}
  `;
}

function updateProgressMarkup(update) {
  if (update.state !== "downloading" && update.progressPercent == null) return "";
  const percent = Number.isFinite(Number(update.progressPercent))
    ? Math.min(100, Math.max(0, Number(update.progressPercent)))
    : 0;
  const sizeText = update.downloadedBytes || update.totalBytes
    ? `${formatBytes(update.downloadedBytes || 0)}${update.totalBytes ? ` / ${formatBytes(update.totalBytes)}` : ""}`
    : "Preparing download...";
  return `
    <div class="download-progress" aria-label="${ui("Update download progress")}">
      <div class="download-progress-head">
        <span>${ui(sizeText)}</span>
        <strong>${Number.isFinite(percent) ? `${percent.toFixed(percent % 1 ? 1 : 0)}%` : ""}</strong>
      </div>
      <div class="download-progress-track"><i style="width:${escapeAttr(percent)}%"></i></div>
    </div>
  `;
}

function releaseTimelineMarkup() {
  if (state.releaseTimelineState === "loading") {
    return `<div class="timeline-empty pulse">${ui("Loading local update status...")}</div>`;
  }
  const items = state.releaseTimeline.length ? state.releaseTimeline : fallbackTimeline();
  return items.map((release, index) => `
    <article class="timeline-item ${index === 0 ? "current" : ""}">
      <div class="timeline-dot"></div>
      <div class="timeline-head">
        <h4>${escapeHtml(release.name || release.tagName)} ${index === 0 ? `<span>${ui("(Latest)")}</span>` : ""}</h4>
        <time>${escapeHtml(formatDate(release.publishedAt || release.createdAt))}</time>
      </div>
      <div class="timeline-body">${releaseBodyMarkup(release.body)}</div>
    </article>
  `).join("");
}

function releaseBodyMarkup(body) {
  const text = String(body || t("Taskbar Widgets release build. Use TaskbarWidgetsSetup-x64.exe for normal Windows installation/update.")).trim();
  const lines = text.split(/\r?\n/).filter(Boolean).slice(0, 4);
  return `<p>${escapeHtml(lines.join(" "))}</p>`;
}

function fallbackTimeline() {
  const update = state.updateStatus || {};
  return [
    {
      tagName: update.latestVersion || "v0.1.5",
      name: update.latestVersion ? `Taskbar Widgets ${update.latestVersion}` : "Taskbar Widgets",
      publishedAt: update.updatedAtUnix ? new Date(update.updatedAtUnix * 1000).toISOString() : new Date().toISOString(),
      body: updateMessage(update),
    },
  ];
}

function settingToggle(key, label, checked, mode = "setting") {
  return `
    <div class="setting-row">
      <div><strong>${ui(label)}</strong><p>${toggleHint(key)}</p></div>
      <label class="win-toggle">
        <input type="checkbox" data-${mode === "widget" ? "widget-" : ""}setting="${key}" ${checked ? "checked" : ""} />
        <span><i></i></span>
      </label>
    </div>
  `;
}

function rangeSetting(key, label, hint, value, min, max, unit = "", mode = "setting") {
  return `
    <div class="setting-block">
      <div class="setting-head"><div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div><span id="${mode}-${key}-value">${value}${ui(unit)}</span></div>
      <input type="range" min="${min}" max="${max}" step="1" data-${mode === "widget" ? "widget-" : ""}setting="${key}" data-unit="${ui(unit)}" value="${escapeAttr(value)}" />
    </div>
  `;
}

function numberSetting(key, label, hint, value, min, max) {
  return `
    <div class="setting-row">
      <div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div>
      <input class="compact-input" type="number" min="${min}" max="${max}" data-setting="${key}" value="${escapeAttr(value)}" />
    </div>
  `;
}

function textSetting(key, label, hint, value, placeholder, secret = false) {
  return `
    <div class="setting-block">
      <div class="setting-head"><div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div></div>
      <input class="text-input" type="${secret ? "password" : "text"}" data-setting="${key}" value="${escapeAttr(value || "")}" placeholder="${escapeAttr(placeholder)}" />
    </div>
  `;
}

function selectSetting(key, label, hint, value, options) {
  return `
    <div class="setting-row">
      <div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div>
      <select class="compact-input" data-setting="${key}">
        ${options.map(([id, text]) => `<option value="${escapeAttr(id)}" ${id === value ? "selected" : ""}>${ui(text)}</option>`).join("")}
      </select>
    </div>
  `;
}

function instanceSelectSetting(key, label, hint, value, options) {
  return `
    <div class="setting-row">
      <div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div>
      <select class="compact-input" data-instance-setting="${escapeAttr(key)}">
        ${options.map(([id, text]) => `<option value="${escapeAttr(id)}" ${String(id) === String(value) ? "selected" : ""}>${ui(text)}</option>`).join("")}
      </select>
    </div>
  `;
}

function instanceColorSetting(key, label, value) {
  const color = /^#[0-9a-f]{6}$/i.test(String(value || "")) ? value : /^#[0-9a-f]{8}$/i.test(String(value || "")) ? `#${String(value).slice(3)}` : "#2986cc";
  return `
    <div class="setting-row">
      <div><strong>${ui(label)}</strong><p>${ui("Hex color or systemAccent.")}</p></div>
      <div class="meter-color-control"><input class="color-input" type="color" data-color-target="${escapeAttr(key)}" value="${escapeAttr(color)}" /><input class="compact-input color-text" data-instance-setting="${escapeAttr(key)}" value="${escapeAttr(value || "systemAccent")}" /></div>
    </div>
  `;
}

function instanceRadioSetting(key, label, value, options) {
  return `<div class="setting-block"><div class="setting-head"><div><strong>${ui(label)}</strong></div></div><div class="meter-type-radios">${options.map(([id, text]) => `<label><input type="radio" name="meter-${escapeAttr(key)}" data-instance-setting="${escapeAttr(key)}" value="${id}" ${id === value ? "checked" : ""}/><span>${ui(text)}</span></label>`).join("")}</div></div>`;
}

function instanceRangeSetting(key, label, hint, value, min, max, step, unit) {
  return `<div class="setting-block"><div class="setting-head"><div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div><span id="instance-${key}-value">${Number(value).toFixed(1)}${ui(unit)}</span></div><input type="range" min="${min}" max="${max}" step="${step}" data-instance-setting="${key}" data-unit="${ui(unit)}" value="${escapeAttr(value)}" /></div>`;
}

function instanceNumberSetting(key, label, hint, value, min, max, step) {
  return `<div class="setting-row"><div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div><input class="compact-input" type="number" min="${min}" max="${max}" step="${step}" data-instance-setting="${key}" value="${escapeAttr(value)}" /></div>`;
}

function instanceToggle(key, label, hint, checked) {
  return `
    <div class="setting-row">
      <div><strong>${ui(label)}</strong><p>${ui(hint)}</p></div>
      <label class="win-toggle"><input type="checkbox" data-instance-setting="${escapeAttr(key)}" ${checked ? "checked" : ""} /><span><i></i></span></label>
    </div>
  `;
}

function toggleHint(key) {
  const hints = {
    enabled: "Show the active widget on the taskbar.",
    rotationEnabled: "Cycle through selected widgets in the configured order.",
    discordEnabled: "Read selected voice channel users from Discord.",
    discordBackgroundEnabled: "Show the black capsule behind Discord avatars.",
    discordRealTimeVoiceEnabled: "Use the optional Windows helper for immediate speaking rings.",
    mediaDarkMode: "Use the modern dark media palette.",
    mediaShowControls: "Show native previous, play or pause, and next controls.",
    mediaShowVisualizer: "Draw FFT frequency bars from the active Windows output device.",
    mediaVisualizerCentered: "Grow frequency bars outward from the center line.",
    mediaVisualizerBaseline: "Draw a stable line below or through the visualizer.",
    mediaVisualizerBaselineAutoHide: "Hide the baseline when no audible signal is detected.",
    mediaShowPauseOverlay: "Show a pause glyph over the cover when playback is paused.",
    mediaHideWhenInactive: "Remove the media widget when no Windows media session is active.",
    mediaAutoHidePaused: "Temporarily remove the media widget while playback is paused.",
    mediaScrollingEnabled: "Scroll titles that do not fit in the available width.",
  };
  return ui(hints[key] || "");
}

function mediaDiagnostics() {
  const media = state.mediaStatus || {};
  return `
    <div class="diagnostics-card">
      ${statusRow("Active", formatBool(media.active))}
      ${statusRow("Playing", formatBool(media.playing))}
      ${statusRow("Play / pause control", formatBool(media.canToggle))}
      ${statusRow("Previous control", formatBool(media.canPrevious))}
      ${statusRow("Next control", formatBool(media.canNext))}
      ${statusRow("Audio capture", formatBool(media.visualizerCaptureReady))}
      ${statusRow("Audible signal", formatBool(media.visualizerHasAudio))}
      ${statusRow("Visualizer sample rate", media.visualizerSampleRate ? `${media.visualizerSampleRate} Hz` : t("Not available"))}
      ${statusRow("Visualizer peak", Number.isFinite(Number(media.visualizerPeak)) ? Number(media.visualizerPeak).toFixed(3) : t("Not available"))}
      ${statusRow("Metadata source", media.metadataSource || t("Not available"))}
      ${statusRow("Source app", media.sourceApp || t("Not available"))}
      ${media.error ? statusRow("Error", media.error) : ""}
    </div>
  `;
}

function actionFooter() {
  return `
    <footer class="action-footer">
      <button class="accent-action" id="save-settings" type="button"><span class="material-symbols-outlined">save</span><span>${ui("Save Changes")}</span></button>
      <button class="secondary-action" id="open-packs" type="button"><span class="material-symbols-outlined">folder_open</span><span>${ui("Design Packs")}</span></button>
      ${inlineStatus()}
    </footer>
  `;
}

function inlineStatus() {
  return `<p id="inline-status" class="inline-status">${state.status ? ui(state.status.message, state.status.values) : ""}</p>`;
}

function renderFloatingTaskbar() {
  // Kept as a compatibility hook for settings input handlers.
}

function renderWidgetModal() {
  let modal = document.getElementById("widget-modal-root");
  if (!state.modalWidgetId) {
    modal?.remove();
    return;
  }
  if (!modal) {
    modal = document.createElement("div");
    modal.id = "widget-modal-root";
    document.body.appendChild(modal);
  }
  modal.innerHTML = widgetSettingsModal(state.modalWidgetId);
  bindWidgetModal();
  localizeIcons();
}

async function openWidgetInstall(source, advertisedPermissions = null) {
  state.installSource = String(source || "");
  state.installAdvertisedPermissions = advertisedPermissions;
  state.installPreview = { loading: true };
  state.installError = "";
  state.installEnable = true;
  renderInstallModal();
  try {
    state.installPreview = await invoke("inspect_community_widget", {
      source: state.installSource,
      advertisedPermissions: state.installAdvertisedPermissions,
    });
    state.installOptionalGrants = permissionEntries(state.installPreview.permissions)
      .filter((request) => request.optional)
      .map((request) => request.id);
    if (state.installPreview.alreadyInstalled) {
      state.installEnable = isWidgetEnabled(state.installPreview.id);
    }
  } catch (error) {
    state.installPreview = null;
    state.installError = String(error);
  }
  renderInstallModal();
}

function installPermissionCard(request) {
  const info = permissionInfo(request);
  const optionalControl = request.optional
    ? `<label class="permission-optional-toggle"><input type="checkbox" data-optional-permission="${escapeAttr(request.id)}" ${state.installOptionalGrants.includes(request.id) ? "checked" : ""}/><span>${ui("Allow this optional permission")}</span></label>`
    : `<span class="permission-required-badge">${ui("Required")}</span>`;
  return `<li class="permission-card permission-risk-${escapeAttr(info.risk)}">
    <div class="permission-card-head"><strong>${escapeHtml(info.title)}</strong><span>${ui(info.risk === "critical" ? "Critical" : info.risk === "high" ? "High risk" : info.risk === "medium" ? "Medium risk" : "Low risk")}</span></div>
    <p>${escapeHtml(info.description)}</p>
    ${info.scope ? `<div class="permission-scope"><span>${ui("Scope")}</span><code>${escapeHtml(info.scope)}</code></div>` : ""}
    ${request.reason ? `<div class="permission-reason"><span>${ui("Developer's reason")}</span><p>${escapeHtml(request.reason)}</p></div>` : ""}
    ${optionalControl}
  </li>`;
}

function renderInstallModal() {
  let root = document.getElementById("widget-install-modal-root");
  if (!state.installPreview && !state.installError) {
    root?.remove();
    return;
  }
  if (!root) {
    root = document.createElement("div");
    root.id = "widget-install-modal-root";
    document.body.appendChild(root);
  }
  if (state.installPreview?.loading) {
    root.innerHTML = `<div class="modal-backdrop"></div><section class="widget-modal install-modal fluent-card" role="dialog" aria-modal="true"><div class="install-loading"><span class="material-symbols-outlined">sync</span><strong>${ui("Inspecting widget package…")}</strong><p>${ui("Checking package paths, manifest, author and requested permissions.")}</p></div></section>`;
    localizeIcons();
    return;
  }
  if (state.installError) {
    root.innerHTML = `<div class="modal-backdrop" data-close-install></div><section class="widget-modal install-modal fluent-card" role="dialog" aria-modal="true"><header class="modal-head"><div><h3>${ui("Widget cannot be installed")}</h3><p>${ui("The package did not pass pre-install validation.")}</p></div><button class="icon-button" data-close-install type="button"><span class="material-symbols-outlined">close</span></button></header><div class="install-error"><span class="material-symbols-outlined">warning</span><p>${escapeHtml(state.installError)}</p></div><footer class="modal-actions"><button class="secondary-action" data-close-install type="button">${ui("Close")}</button></footer></section>`;
    bindInstallModal();
    localizeIcons();
    return;
  }
  const preview = state.installPreview;
  const permissions = permissionEntries(preview.permissions);
  const title = ui(preview.isUpdate ? "Update {name}" : "Install {name}", { name: preview.displayName });
  const blockedExisting = preview.alreadyInstalled && !preview.isUpdate;
  root.innerHTML = `
    <div class="modal-backdrop" data-close-install></div>
    <section class="widget-modal install-modal fluent-card" role="dialog" aria-modal="true" aria-label="${title}">
      <header class="modal-head">
        <div class="widget-title-block"><div class="widget-icon"><span class="material-symbols-outlined">extension</span></div><div><h3>${title}</h3><p>${escapeHtml(preview.id)} · ${preview.isUpdate ? `v${escapeHtml(preview.installedVersion)} → ` : ""}v${escapeHtml(preview.version)}</p></div></div>
        <button class="icon-button" data-close-install type="button"><span class="material-symbols-outlined">close</span></button>
      </header>
      <div class="install-scroll">
        <div class="install-summary">
          <p>${escapeHtml(preview.description)}</p>
          <div class="install-meta"><span>${ui("Provider")}</span><strong>${ui(preview.providerType)}</strong><span>${ui("Renderer")}</span><strong>${ui(preview.rendererType === "web" ? "Legacy WebView2 UI" : preview.rendererType === "native" ? "Native XAML UI" : "Native DSL")}</strong><span>${ui("Run level")}</span><strong>${ui(preview.runAs === "administrator" ? "Administrator (UAC)" : "Windows user")}</strong><span>SHA-256</span><code>${escapeHtml(preview.packageSha256)}</code></div>
        </div>
        <div class="install-warning-stack">
          ${preview.rendererType === "web" ? `<div class="install-warning"><strong>${ui("Legacy web UI")}</strong><span>${ui("HTML, CSS and JavaScript run in a separate RenderHost process and may use more resources.")}</span></div>` : ""}
          ${preview.providerType === "process" ? `<div class="install-warning install-warning-critical"><strong>${ui("Full-access process")}</strong><span>${ui("This package runs a separate executable or script. See the critical permissions below for the scope of full access.")}</span></div>` : ""}
          ${preview.rendererChanged ? `<div class="install-warning"><strong>${ui("Renderer changed")}</strong><span>${ui("This update changes the rendering environment and requires a new approval.")}</span></div>` : ""}
        </div>
        ${preview.executableFiles?.length ? `<div class="install-executables"><strong>${ui("Executable content")}</strong><ul>${preview.executableFiles.map((file) => `<li><code>${escapeHtml(file)}</code></li>`).join("")}</ul></div>` : ""}
        <div class="permission-review">
          <div><span class="material-symbols-outlined">shield</span><div><h4>${ui("Requested permissions")}</h4><p>${ui("Review what this version can access before installing it.")}</p></div></div>
          ${permissions.length ? `<ul class="permission-card-list">${permissions.map(installPermissionCard).join("")}</ul>` : `<p class="permission-none">${ui("This widget does not request additional permissions.")}</p>`}
        </div>
        <label class="install-enable"><input id="enable-installed-widget" type="checkbox" ${state.installEnable ? "checked" : ""}/><span>${ui(preview.isUpdate ? "Keep enabled after updating" : "Enable after installing")}</span></label>
        ${blockedExisting ? `<div class="install-warning">${ui("Version {version} is already installed. Updates must have a higher version number.", { version: preview.installedVersion || t("Unknown") })}</div>` : ""}
      </div>
      <footer class="modal-actions">
        <button class="secondary-action" data-close-install type="button">${ui("Cancel")}</button>
        <button class="accent-action" id="confirm-widget-install" type="button" ${blockedExisting ? "disabled" : ""}><span class="material-symbols-outlined">${preview.isUpdate ? "sync" : "download"}</span><span>${ui(preview.isUpdate ? "Approve and update" : "Approve and install")}</span></button>
      </footer>
    </section>`;
  bindInstallModal();
  localizeIcons();
}

function closeInstallModal() {
  state.installPreview = null;
  state.installError = "";
  state.installSource = "";
  state.installAdvertisedPermissions = null;
  state.installOptionalGrants = [];
  renderInstallModal();
}

function bindInstallModal() {
  document.querySelectorAll("[data-close-install]").forEach((button) => {
    button.onclick = () => closeInstallModal();
  });
  document.getElementById("enable-installed-widget")?.addEventListener("change", (event) => {
    state.installEnable = event.target.checked;
  });
  document.querySelectorAll("[data-optional-permission]").forEach((input) => {
    input.addEventListener("change", () => {
      const permissionId = input.dataset.optionalPermission;
      state.installOptionalGrants = input.checked
        ? [...new Set([...state.installOptionalGrants, permissionId])]
        : state.installOptionalGrants.filter((id) => id !== permissionId);
    });
  });
  document.getElementById("confirm-widget-install")?.addEventListener("click", async (event) => {
    const button = event.currentTarget;
    button.disabled = true;
    const preview = state.installPreview;
    const enableAfter = state.installEnable;
    let runtimeUnloaded = false;
    try {
      if (preview?.isUpdate) {
        setStatus("Stopping the widget runtime for a safe update…");
        await invoke("control_runtime", { action: "unload" });
        runtimeUnloaded = true;
      }
      const id = await invoke("install_community_widget", {
        reviewToken: preview.reviewToken,
        grantedOptionalPermissions: state.installOptionalGrants,
        replaceExisting: Boolean(preview?.isUpdate),
      });
      if (runtimeUnloaded) {
        await invoke("control_runtime", { action: "load" });
        runtimeUnloaded = false;
      }
      closeInstallModal();
      setStatus(preview?.isUpdate ? "{id} updated. Validating…" : "{id} installed. Validating…", { id });
      setTimeout(async () => {
        try {
          const loaded = await invoke("load_state");
          applyRuntimeCatalog(loaded.widgetCatalog);
          state.settings = mergeSettings(state.settings);
          const installed = widgetState(id);
          installed.settings._permissionsApproved = true;
          installed.enabled = enableAfter;
          state.settings.activeDesign = id;
          state.page = "library";
          setDirty(true);
          await saveSettings();
          render();
          if (preview?.isUpdate) {
            setStatus("{id} updated to {version}", { id, version: preview.version });
          } else {
            setStatus(installed.enabled ? "{id} installed and enabled" : "{id} installed", { id });
          }
        } catch (error) { setStatus("Installed, but catalog refresh failed: {error}", { error }); }
      }, 1200);
    } catch (error) {
      if (runtimeUnloaded) {
        try { await invoke("control_runtime", { action: "load" }); } catch {}
      }
      state.installError = String(error);
      state.installPreview = null;
      renderInstallModal();
    }
  });
}

function widgetSettingsModal(id) {
  const catalog = widgetById(id);
  const widget = widgetState(id);
  const weather = catalog.id === weatherDesign;
  const name = widgetEntryName(catalog, weather ? widget : undefined);
  const wasActive = state.settings.activeDesign;
  const previousWeather = state.selectedWeatherId;
  selectWidget(id);
  const fields = currentWidgetSettingsFields();
  state.settings.activeDesign = wasActive;
  state.selectedWeatherId = previousWeather;
  return `
    <div class="modal-backdrop" data-close-modal></div>
    <section class="widget-modal fluent-card" style="--accent:${catalog.accent}" role="dialog" aria-modal="true" aria-label="${ui("{name} settings", { name })}">
      <header class="modal-head">
        <div class="widget-title-block">
          <div class="widget-icon"><span class="material-symbols-outlined filled">${catalog.icon}</span></div>
          <div>
            <h3 ${weather ? "data-weather-title" : ""}>${escapeHtml(name)}</h3>
            <p>${ui("{category} widget settings", { category: t(catalog.category) })}</p>
          </div>
        </div>
        <button class="icon-button" data-close-modal type="button" aria-label="${ui("Close")}">
          <span class="material-symbols-outlined">close</span>
        </button>
      </header>

      <div class="modal-settings">
        ${weather ? fields : ""}
        ${settingToggle("enabled", "Enable Widget", widget.enabled, "widget")}
        ${rangeSetting("positionPct", "Taskbar Position", "0% is taskbar left, 100% is before the system tray", widget.positionPct ?? 100, 0, 100, "%", "widget")}
        ${rangeSetting("moveX", "Move X", "Fine tune horizontal offset in pixels.", widget.moveX ?? 0, -640, 640, "px", "widget")}
        ${weather ? "" : fields}
      </div>

      <footer class="modal-actions">
        ${catalog.supportsMultipleInstances ? `<button class="secondary-action" data-duplicate-widget="${catalog.id}" type="button"><span class="material-symbols-outlined">add</span><span>${ui("Duplicate")}</span></button>` : ""}
        <button class="secondary-action" data-open-full-settings="${escapeAttr(widget.id)}" type="button">
          <span class="material-symbols-outlined">tune</span>
          <span>${ui("Full Settings")}</span>
        </button>
        <button class="accent-action" id="save-widget-modal" type="button">
          <span class="material-symbols-outlined">save</span>
          <span>${ui("Save")}</span>
        </button>
      </footer>
    </section>
  `;
}

function runtimeControlPanel() {
  return `
    <section class="runtime-control-card">
      <div>
        <strong>${ui("Explorer Integration")}</strong>
        <p>${ui("Load injects TaskbarWidgets widgets into explorer.exe. Unload removes every TaskbarWidgets hook from explorer.exe and stops the loader.")}</p>
      </div>
      <div class="runtime-actions">
        <button class="secondary-action" data-runtime-action="unload" type="button">
          <span class="material-symbols-outlined">eject</span>
          <span>${ui("Unload")}</span>
        </button>
        <button class="accent-action" data-runtime-action="load" type="button">
          <span class="material-symbols-outlined">play_arrow</span>
          <span>${ui("Load")}</span>
        </button>
      </div>
      <p id="runtime-control-status"></p>
    </section>
  `;
}

function statusRow(label, value) {
  return `<div class="status-row"><span>${ui(label)}</span><strong>${escapeHtml(value)}</strong></div>`;
}

function bindLibraryPage() {
  const weatherTools = document.querySelector("[data-library-weather-tools]");
  if (weatherTools) {
    bindWeatherAdd(weatherTools, widgetState(weatherDesign), (id) => {
      state.search = "";
      selectWidget(id);
      render();
      document.querySelector(`[data-open-widget="${id}"]`)?.focus();
    });
  }
  document.getElementById("widget-search")?.addEventListener("input", (event) => {
    state.search = event.target.value;
    render();
  });
  document.getElementById("check-community-updates")?.addEventListener("click", async () => {
    setStatus("Checking community widget updates…");
    await loadRemoteLibrary(true);
    if (state.remoteLibraryState === "error") {
      setStatus("Update check failed: {error}", { error: state.remoteLibraryError });
      return;
    }
    const count = widgetCatalog.filter((widget) => remoteUpdateFor(widget.id)).length;
    const message = count === 1 ? "1 community widget update available" : "{count} community widget updates available";
    setStatus(count ? message : "Community widgets are up to date", { count });
  });
  document.querySelectorAll("[data-update-community]").forEach((button) => {
    button.addEventListener("click", (event) => {
      event.preventDefault();
      event.stopPropagation();
      downloadAndReviewWidget(button.dataset.updateCommunity, button);
    });
  });
  document.querySelectorAll("[data-remove-installed]").forEach((button) => {
    button.addEventListener("click", (event) => {
      event.preventDefault();
      event.stopPropagation();
      removeCommunityWidget(button.dataset.removeInstalled, true);
    });
  });
  bindWidgetButtons();
}

function bindWidgetButtons() {
  document.querySelectorAll(".widget-toggle-control").forEach((label) => {
    label.onclick = (event) => event.stopPropagation();
  });
  document.querySelectorAll("[data-toggle-widget]").forEach((control) => {
    control.onclick = (event) => {
      event.stopPropagation();
      const id = control.dataset.toggleWidget;
      const widget = widgetState(id);
      const manifest = widgetById(id);
      if (!widget.enabled && manifest?.local) {
        const requested = permissionEntries(manifest.permissions);
        if (requested.length) {
          const details = requested.map(permissionLabel).join("\n");
          if (!window.confirm(t("This local or unverified widget requests:\n\n{details}\n\nEnable and approve these permissions?", { details }))) {
            control.checked = false;
            return;
          }
          widget.settings._permissionsApproved = true;
        }
        if (!widget.settings._positionInitialized) {
          widget.positionPct = availableCommunityPosition(widget);
          widget.moveX = 0;
          widget.settings._positionInitialized = true;
        }
      }
      widget.enabled = !widget.enabled;
      selectWidget(id);
      setDirty(true);
      scheduleAutosave();
      render();
    };
  });
  document.querySelectorAll("[data-open-widget]").forEach((element) => {
    element.onclick = (event) => {
      event.preventDefault();
      event.stopPropagation();
      openWidgetModal(element.dataset.openWidget);
    };
    element.onkeydown = (event) => {
      if (event.target !== element) return;
      if (event.key !== "Enter" && event.key !== " ") return;
      event.preventDefault();
      event.stopPropagation();
      openWidgetModal(element.dataset.openWidget);
    };
  });
  document.querySelectorAll("[data-select-widget]").forEach((button) => {
    button.onclick = () => {
      state.settings.activeDesign = button.dataset.selectWidget;
      state.page = "settings";
      render();
    };
  });
}

function bindRotationPage() {
  bindInputs(document.getElementById("page"));
  bindSequenceDragAndDrop();
  document.querySelectorAll("[data-move]").forEach((button) => {
    button.onclick = () => {
      const id = button.dataset.move;
      const dir = Number(button.dataset.dir);
      const index = state.settings.rotationDesigns.indexOf(id);
      const next = index + dir;
      if (index >= 0 && next >= 0 && next < state.settings.rotationDesigns.length) {
        [state.settings.rotationDesigns[index], state.settings.rotationDesigns[next]] =
          [state.settings.rotationDesigns[next], state.settings.rotationDesigns[index]];
        setDirty(true);
        scheduleAutosave();
        render();
      }
    };
  });
  document.querySelectorAll("[data-remove-rotation]").forEach((button) => {
    button.onclick = () => {
      const id = button.dataset.removeRotation;
      state.settings.rotationDesigns = state.settings.rotationDesigns.filter((item) => item !== id);
      if (!state.settings.rotationDesigns.length) state.settings.rotationDesigns = [id];
      setDirty(true);
      scheduleAutosave();
      render();
    };
  });
  document.getElementById("enable-all-rotation")?.addEventListener("click", () => {
    state.settings.rotationDesigns = widgetCatalog.map((item) => item.id);
    setDirty(true);
    scheduleAutosave();
    render();
  });
}

function bindSequenceDragAndDrop() {
  document.querySelectorAll("[data-sequence-id]").forEach((item) => {
    item.addEventListener("dragstart", (event) => {
      event.dataTransfer.effectAllowed = "move";
      event.dataTransfer.setData("text/plain", item.dataset.sequenceId);
      item.classList.add("dragging");
    });
    item.addEventListener("dragend", () => {
      item.classList.remove("dragging");
      document.querySelectorAll(".sequence-item.drag-over").forEach((node) => node.classList.remove("drag-over"));
    });
    item.addEventListener("dragover", (event) => {
      event.preventDefault();
      event.dataTransfer.dropEffect = "move";
      item.classList.add("drag-over");
    });
    item.addEventListener("dragleave", () => {
      item.classList.remove("drag-over");
    });
    item.addEventListener("drop", (event) => {
      event.preventDefault();
      const fromId = event.dataTransfer.getData("text/plain");
      const toId = item.dataset.sequenceId;
      item.classList.remove("drag-over");
      reorderRotation(fromId, toId);
    });
  });
}

function reorderRotation(fromId, toId) {
  if (!fromId || !toId || fromId === toId) return;
  const queue = [...state.settings.rotationDesigns];
  const fromIndex = queue.indexOf(fromId);
  const toIndex = queue.indexOf(toId);
  if (fromIndex < 0 || toIndex < 0) return;
  const [moved] = queue.splice(fromIndex, 1);
  queue.splice(toIndex, 0, moved);
  state.settings.rotationDesigns = queue;
  setDirty(true);
  scheduleAutosave();
  render();
}

function openWidgetModal(id) {
  selectWidget(id);
  state.modalWidgetId = widgetState(id).id;
  render();
}

function closeWidgetModal() {
  state.modalWidgetId = "";
  render();
}

function bindWidgetModal() {
  document.querySelector("[data-duplicate-widget]")?.addEventListener("click", (event) => {
    const design = event.currentTarget.dataset.duplicateWidget;
    const source = widgetState(design);
    const instanceId = `${design}-${Date.now().toString(36)}`;
    state.settings.widgets.push({
      ...source,
      id: instanceId,
      enabled: true,
      moveX: Math.max(-640, Number(source.moveX || 0) - 24),
      order: state.settings.widgets.length,
      settings: { ...(source.settings || {}) },
    });
    setDirty(true); scheduleAutosave(); setStatus("Created {instanceId}", { instanceId }); render();
  });
  bindInputs(document.getElementById("widget-modal-root"), state.modalWidgetId);
  bindSystemMeterTabs();
  document.querySelectorAll("[data-close-modal]").forEach((button) => {
    button.onclick = () => closeWidgetModal();
  });
  bindRuntimeControls();
  bindDiscordVoiceHelper(document.getElementById("widget-modal-root"));
  document.querySelector("[data-open-full-settings]")?.addEventListener("click", (event) => {
    selectWidget(event.currentTarget.dataset.openFullSettings);
    state.modalWidgetId = "";
    state.page = "settings";
    render();
  });
  document.getElementById("save-widget-modal")?.addEventListener("click", async () => {
    await saveSettings();
    closeWidgetModal();
  });
}

async function runRuntimeAction(action) {
  const status = document.getElementById("runtime-control-status");
  const buttons = document.querySelectorAll("[data-runtime-action]");
  const label = action === "unload" ? "Unloading from explorer.exe..." : "Loading into explorer.exe...";
  buttons.forEach((button) => { button.disabled = true; });
  if (status) status.textContent = t(label);
  try {
    const loaded = await invoke("control_runtime", { action });
    state.settings = mergeSettings(loaded.settings || state.settings);
    state.updateStatus = loaded.updateStatus || state.updateStatus;
    state.mediaStatus = loaded.mediaStatus || state.mediaStatus;
    setStatus(action === "unload" ? "Explorer hooks unloaded" : "Explorer hooks loaded");
    if (status) status.textContent = t(action === "unload" ? "Unloaded from explorer.exe" : "Loaded into explorer.exe");
  } catch (error) {
    const message = action === "unload" ? "Unload failed: {error}" : "Load failed: {error}";
    setStatus(message, { error });
    if (status) status.textContent = t(message, { error });
  } finally {
    buttons.forEach((button) => { button.disabled = false; });
  }
}

function bindSettingsPage() {
  bindInputs(document.getElementById("page"));
  bindWidgetButtons();
  bindSystemMeterTabs();
  bindRuntimeControls();
  bindDiscordVoiceHelper(document.getElementById("page"));
  bindTaskbarFolders();
  document.getElementById("reporting-settings")?.addEventListener("click", openTelemetryConsent);
  document.getElementById("settings-language").addEventListener("change", (event) => {
    setLanguage(event.currentTarget.value);
    render();
    document.getElementById("settings-language").focus();
  });
  document.getElementById("active-widget-select")?.addEventListener("change", (event) => {
    selectWidget(event.target.value);
    render();
  });
  document.getElementById("save-settings")?.addEventListener("click", () => saveSettings());
  document.getElementById("open-packs")?.addEventListener("click", async () => {
    try {
      await invoke("open_widget_libraries");
      setStatus("WidgetLibraries opened");
    } catch (error) {
      setStatus("Open failed: {error}", { error });
    }
  });
  document.getElementById("reset-settings")?.addEventListener("click", async () => {
    try {
      const loaded = await invoke("load_state");
      state.settings = mergeSettings(loaded.settings || {});
      state.updateStatus = loaded.updateStatus || {};
      state.mediaStatus = loaded.mediaStatus || {};
      state.voiceHelperInstalled = Boolean(loaded.voiceHelperInstalled);
      state.taskbarFolders = loaded.taskbarFolders || state.taskbarFolders;
      setDirty(false);
      setStatus("Settings reloaded");
      render();
    } catch (error) {
      setStatus("Reset failed: {error}", { error });
    }
  });
}

function bindTaskbarFolders() {
  document.getElementById("taskbar-folders-enabled")?.addEventListener("change", async (event) => {
    const input = event.currentTarget;
    input.disabled = true;
    try {
      const loaded = await invoke("set_taskbar_folders_enabled", { enabled: input.checked });
      state.taskbarFolders = loaded.taskbarFolders || state.taskbarFolders;
      setStatus(input.checked ? "Taskbar Folders enabled" : "Native taskbar icons restored");
    } catch (error) {
      input.checked = !input.checked;
      setStatus("Taskbar Folders update failed: {error}", { error });
    }
    render();
  });
  document.getElementById("clear-taskbar-folders")?.addEventListener("click", async (event) => {
    event.currentTarget.disabled = true;
    try {
      const loaded = await invoke("clear_taskbar_folders");
      state.taskbarFolders = loaded.taskbarFolders || state.taskbarFolders;
      setStatus("Taskbar folders cleared; native icons restored");
    } catch (error) {
      setStatus("Taskbar folder restore failed: {error}", { error });
    }
    render();
  });
}

function bindDiscordVoiceHelper(root = document) {
  root?.querySelectorAll("[data-install-voice-helper]").forEach((button) => button.addEventListener("click", async () => {
    state.voiceHelperBusy = true;
    setStatus("Waiting for Windows approval...");
    render();
    try {
      await invoke("install_voice_helper");
      if (!await waitForVoiceHelper(true)) {
        throw new Error(t("The helper was not installed. The Windows approval may have been cancelled."));
      }
      state.settings.discordRealTimeVoiceEnabled = true;
      setDirty(true);
      await saveSettings("Instant speaking detection enabled");
    } catch (error) {
      setStatus("Voice helper setup failed: {error}", { error });
    } finally {
      state.voiceHelperBusy = false;
      render();
    }
  }));

  root?.querySelectorAll("[data-remove-voice-helper]").forEach((button) => button.addEventListener("click", async () => {
    state.voiceHelperBusy = true;
    state.settings.discordRealTimeVoiceEnabled = false;
    await saveSettings("Instant speaking detection disabled");
    setStatus("Waiting for Windows approval...");
    render();
    try {
      await invoke("uninstall_voice_helper");
      if (!await waitForVoiceHelper(false)) {
        throw new Error(t("The helper is still installed. The Windows approval may have been cancelled."));
      }
      setStatus("Instant speaking helper removed");
    } catch (error) {
      setStatus("Voice helper removal failed: {error}", { error });
    } finally {
      state.voiceHelperBusy = false;
      render();
    }
  }));
}

async function waitForVoiceHelper(expected) {
  for (let attempt = 0; attempt < 60; attempt += 1) {
    await new Promise((resolve) => setTimeout(resolve, 500));
    const loaded = await invoke("load_state");
    state.voiceHelperInstalled = Boolean(loaded.voiceHelperInstalled);
    state.taskbarFolders = loaded.taskbarFolders || state.taskbarFolders;
    if (state.voiceHelperInstalled === expected) return true;
  }
  return false;
}

function bindRuntimeControls() {
  document.querySelectorAll("[data-runtime-action]").forEach((button) => {
    button.onclick = async () => {
      await runRuntimeAction(button.dataset.runtimeAction);
    };
  });
}

function bindUpdatesPage() {
  document.getElementById("check-updates")?.addEventListener("click", async () => {
    try {
      setStatus("Checking for updates...");
      state.updateStatus = { ...state.updateStatus, state: "checking", message: "Checking GitHub latest release..." };
      render();
      const loaded = await invoke("run_loader_command", { arg: "--check-updates" });
      state.updateStatus = loaded.updateStatus || {};
      setStatus("Update check finished");
      render();
      loadReleaseTimeline(true);
    } catch (error) {
      setStatus("Update check failed: {error}", { error });
      await refreshState();
    }
  });
  document.getElementById("install-update")?.addEventListener("click", async () => {
    try {
      setStatus("Installing update...");
      updateInstallRequested = true;
      if (state.updateStatus?.state === "ready" || state.updateStatus?.installerPath) {
        autoLaunchDownloadedInstaller();
        return;
      }

      state.updateStatus = {
        ...state.updateStatus,
        state: "downloading",
        message: "Downloading update...",
        progressPercent: 0,
        downloadedBytes: 0,
      };
      render();
      const loaded = await invoke("start_loader_command", { arg: "--download-update" });
      state.updateStatus = loaded.updateStatus || state.updateStatus;
      startUpdatePolling();
    } catch (error) {
      setStatus("Update install failed: {error}", { error });
      await refreshState();
    }
  });
}

function bindInputs(root = document, instanceDesign = "") {
  bindWeatherControls(root);
  root?.querySelectorAll("[data-color-target]").forEach((input) => {
    input.addEventListener("input", () => {
      const textInput = document.querySelector(`[data-instance-setting="${input.dataset.colorTarget}"]`);
      if (!textInput) return;
      textInput.value = input.value.toUpperCase();
      textInput.dispatchEvent(new Event("input", { bubbles: true }));
    });
  });
  root?.querySelectorAll("[data-setting]").forEach((input) => {
    input.addEventListener("input", () => {
      const key = input.dataset.setting;
      if (input.type === "checkbox") {
        state.settings[key] = input.checked;
      } else if (input.type === "number" || input.type === "range") {
        state.settings[key] = clampNumber(input.value, Number(input.min || 0), Number(input.max || 3600), defaults[key] || 0);
        updateValueLabel("setting", key, state.settings[key], input.dataset.unit || "");
      } else {
        state.settings[key] = input.value;
      }
      setDirty(true);
      scheduleAutosave();
      renderFloatingTaskbar();
    });
  });
  root?.querySelectorAll("[data-widget-setting]").forEach((input) => {
    input.addEventListener("input", () => {
      const widget = instanceDesign ? widgetState(instanceDesign) : activeWidget();
      const key = input.dataset.widgetSetting;
      if (input.type === "checkbox") {
        widget[key] = input.checked;
      } else if (input.type === "number" || input.type === "range") {
        widget[key] = clampNumber(input.value, Number(input.min || -640), Number(input.max || 640), widget[key] || 0);
        updateValueLabel("widget", key, widget[key], input.dataset.unit || "");
      } else {
        widget[key] = input.value;
      }
      if (key === "positionPct" || key === "moveX") {
        locallyEditedWidgetPositions.add(widget.id);
      }
      state.settings.enabled = widget.enabled;
      state.settings.widgetMoveX = widget.moveX;
      state.settings.widgetOffsetPx = Math.max(0, -widget.moveX);
      setDirty(true);
      scheduleAutosave();
      renderFloatingTaskbar();
    });
  });
  root?.querySelectorAll("[data-instance-setting]").forEach((input) => {
    input.addEventListener("input", () => {
      const widget = instanceDesign ? widgetState(instanceDesign) : activeWidget();
      widget.settings ||= {};
      const key = input.dataset.instanceSetting;
      widget.settings[key] = input.type === "checkbox"
        ? input.checked
        : input.type === "number" || input.type === "range"
          ? clampNumber(input.value, Number(input.min || 0), Number(input.max || 1000000000), Number(widget.settings[key] ?? 0))
          : input.value;
      if (input.type === "range") updateValueLabel("instance", key, Number(widget.settings[key]).toFixed(1), input.dataset.unit || "");
      setDirty(true);
      scheduleAutosave();
      renderFloatingTaskbar();
      if (["displayMode", "showIndividualCores", "separateUtilization", "autoBandwidth"].includes(key)) {
        if (state.modalWidgetId) renderWidgetModal(); else renderPage();
      }
    });
  });
}

function bindWeatherControls(root) {
  const block = root?.querySelector("[data-weather-settings]");
  if (!block) return;
  const widget = widgetState(block.dataset.weatherSettings);
  const cityInput = block.querySelector("[data-weather-city]");

  cityInput.addEventListener("keydown", (event) => {
    if (event.key === "Enter" && !event.isComposing) cityInput.blur();
  });
  cityInput.addEventListener("change", () => {
    const city = cityInput.value.trim() || weatherCity(widget);
    cityInput.value = city;
    if (city === weatherCity(widget)) return;
    widget.settings.city = city;
    const name = widgetEntryName(widgetById(widget.id), widget);
    const title = root.querySelector("[data-weather-title]");
    if (title) {
      title.textContent = name;
      title.closest('[role="dialog"]').setAttribute("aria-label", t("{name} settings", { name }));
    }
    const choices = document.getElementById("active-widget-select");
    const option = choices && Array.from(choices.options).find(({ value }) => value === widget.id);
    if (option) option.textContent = name;
    setDirty(true);
    scheduleAutosave();
  });
  bindWeatherAdd(block, widget, (id) => {
    selectWidget(id);
    if (state.modalWidgetId) state.modalWidgetId = id;
    render();
  });
  block.querySelector("[data-remove-weather]")?.addEventListener("click", () => {
    const replacement = weatherInstances().find((item) => item.id !== widget.id);
    if (!replacement) return;
    state.settings.widgets = state.settings.widgets.filter((item) => item.id !== widget.id);
    setDirty(true);
    scheduleAutosave();
    selectWidget(replacement.id);
    if (state.modalWidgetId) closeWidgetModal();
    else render();
  });
}

function bindWeatherAdd(block, widget, onAdded) {
  const addButton = block.querySelector("[data-add-weather]");
  const editor = block.querySelector("[data-weather-editor]");
  const form = block.querySelector("[data-weather-add-form]");
  const newCity = form.querySelector("[data-new-weather-city]");
  const inLibrary = block.hasAttribute("data-library-weather-tools");
  addButton.addEventListener("click", () => {
    editor.hidden = true;
    form.hidden = false;
    if (inLibrary) state.libraryWeatherDraft = "";
    newCity.focus();
  });
  form.querySelector("[data-cancel-add-weather]").addEventListener("click", () => {
    form.reset();
    newCity.setCustomValidity("");
    form.hidden = true;
    editor.hidden = false;
    if (inLibrary) state.libraryWeatherDraft = null;
    addButton.focus();
  });
  newCity.addEventListener("input", () => {
    newCity.setCustomValidity("");
    if (inLibrary) state.libraryWeatherDraft = newCity.value;
  });
  form.addEventListener("submit", (event) => {
    event.preventDefault();
    const city = newCity.value.trim();
    const duplicate = weatherInstances().some((instance) =>
      weatherCity(instance).localeCompare(city, "en", { sensitivity: "base" }) === 0);
    if (!city || duplicate) {
      newCity.setCustomValidity(t(city ? "This city already has a widget." : "Enter a city name."));
      newCity.reportValidity();
      return;
    }
    const idBase = `${weatherDesign}-${Date.now().toString(36)}`;
    let id = idBase;
    for (let suffix = 1; state.settings.widgets.some((item) => item.id === id); suffix += 1) id = `${idBase}-${suffix}`;
    const instance = { ...widget, id, enabled: true, moveX: 0, positionPct: 100,
      order: state.settings.widgets.length, settings: { ...widget.settings, city } };
    instance.positionPct = availableCommunityPosition(instance);
    state.settings.widgets.push(instance);
    if (inLibrary) state.libraryWeatherDraft = null;
    setDirty(true);
    scheduleAutosave();
    onAdded(id);
  });
}

function bindSystemMeterTabs() {
  document.querySelectorAll("[data-system-meter-tab]").forEach((tab) => {
    tab.addEventListener("click", (event) => {
      if (event.target.matches("[data-system-tab-enabled]")) return;
      state.settings.activeDesign = tab.dataset.systemMeterTab;
      if (state.modalWidgetId) state.modalWidgetId = tab.dataset.systemMeterTab;
      render();
    });
    tab.addEventListener("dragstart", (event) => event.dataTransfer.setData("text/plain", tab.dataset.systemMeterTab));
    tab.addEventListener("dragover", (event) => event.preventDefault());
    tab.addEventListener("drop", (event) => {
      event.preventDefault();
      reorderSystemMeters(event.dataTransfer.getData("text/plain"), tab.dataset.systemMeterTab);
    });
  });
  document.querySelectorAll("[data-system-tab-enabled]").forEach((checkbox) => {
    checkbox.addEventListener("click", (event) => event.stopPropagation());
    checkbox.addEventListener("change", () => {
      widgetState(checkbox.dataset.systemTabEnabled).enabled = checkbox.checked;
      setDirty(true); scheduleAutosave(); renderFloatingTaskbar();
    });
  });
}

function reorderSystemMeters(fromId, toId) {
  if (!fromId || !toId || fromId === toId) return;
  const all = [...state.settings.widgets].sort((a, b) => a.order - b.order);
  const slots = all.map((widget, index) => widget.design.startsWith("system-") ? index : -1).filter((index) => index >= 0);
  const systems = slots.map((index) => all[index]);
  const from = systems.findIndex((widget) => widget.design === fromId);
  const to = systems.findIndex((widget) => widget.design === toId);
  if (from < 0 || to < 0) return;
  const [moved] = systems.splice(from, 1); systems.splice(to, 0, moved);
  slots.forEach((slot, index) => { all[slot] = systems[index]; });
  state.settings.widgets = all.map((widget, index) => ({ ...widget, order: index }));
  setDirty(true); scheduleAutosave(); render();
}

function updateValueLabel(prefix, key, value, unit) {
  const label = document.getElementById(`${prefix}-${key}-value`);
  if (label) label.textContent = `${value}${unit}`;
}

function scheduleAutosave() {
  clearTimeout(autosaveTimer);
  autosaveTimer = setTimeout(() => saveSettings("Applied"), 450);
}

async function saveSettings(successMessage = "Settings saved") {
  try {
    state.settings.rotationDesigns = normalizeRotation(state.settings.rotationDesigns);
    state.settings.widgets = normalizeWidgets(
      state.settings.widgets,
      state.settings.activeDesign,
      state.settings.enabled,
      state.settings.widgetMoveX,
    );
    const widget = activeWidget();
    state.settings.enabled = widget.enabled;
    state.settings.widgetMoveX = widget.moveX;
    state.settings.widgetOffsetPx = Math.max(0, -widget.moveX);
    await invoke("save_settings", { settings: state.settings });
    locallyEditedWidgetPositions.clear();
    setDirty(false);
    setStatus(successMessage);
  } catch (error) {
    setStatus("Save failed: {error}", { error });
  }
}

async function refreshState() {
  try {
    const loaded = await invoke("load_state");
    state.updateStatus = loaded.updateStatus || {};
    state.mediaStatus = loaded.mediaStatus || {};
    state.voiceHelperInstalled = Boolean(loaded.voiceHelperInstalled);
    state.systemSources = loaded.systemSources || state.systemSources;
    if (updateInstallRequested && (state.updateStatus?.state === "ready" || state.updateStatus?.installerPath)) {
      autoLaunchDownloadedInstaller();
    }
    render();
    if (!isUpdateBusy(state.updateStatus)) stopUpdatePolling();
  } catch {
    render();
  }
}

async function autoLaunchDownloadedInstaller() {
  if (updateInstallerLaunchInProgress) return;
  updateInstallerLaunchInProgress = true;
  stopUpdatePolling();
  const readyStatus = state.updateStatus || {};
  state.updateStatus = {
    ...readyStatus,
    state: "installing",
    message: "Installer downloaded. Starting setup...",
  };
  setStatus("Starting setup...");
  render();
  try {
    await invoke("launch_downloaded_installer");
    setStatus("Setup started");
  } catch (error) {
    updateInstallerLaunchInProgress = false;
    state.updateStatus = {
      ...readyStatus,
      state: "ready",
      message: `Setup could not be started: ${error}`,
    };
    setStatus("Setup start failed: {error}", { error });
    render();
  }
}

function isUpdateBusy(update) {
  return update?.state === "checking" || update?.state === "downloading";
}

function startUpdatePolling() {
  clearInterval(updatePollTimer);
  updatePollTimer = setInterval(() => {
    refreshState();
  }, 900);
}

function stopUpdatePolling() {
  clearInterval(updatePollTimer);
  updatePollTimer = 0;
}

async function loadReleaseTimeline(force = false) {
  if (state.releaseTimelineState === "loading") return;
  if (state.releaseTimeline.length && !force) return;
  state.releaseTimelineState = "ready";
  state.releaseTimeline = [];
  if (state.page === "updates") render();
}

function setDirty(value) {
  state.dirty = value;
  renderNavigation();
  const pill = document.querySelector(".save-pill");
  if (pill) {
    pill.classList.toggle("dirty", value);
    pill.innerHTML = `<span class="material-symbols-outlined">${value ? "pending" : "check_circle"}</span>${ui(value ? "Unsaved" : "Saved")}`;
    localizeIcons();
  }
}

function setStatus(message, values) {
  state.status = message ? { message, values } : null;
  const status = document.getElementById("inline-status");
  if (status) status.textContent = message ? t(message, values) : "";
}

function isWidgetEnabled(id) {
  return Boolean((state.settings.widgets.find((widget) => widget.id === id) ||
    state.settings.widgets.find((widget) => widget.design === id))?.enabled);
}

function formatBool(value) {
  if (value === true) return t("Yes");
  if (value === false) return t("No");
  return t("Unknown");
}

function formatUnixTime(value) {
  const seconds = Number(value);
  if (!Number.isFinite(seconds) || seconds <= 0) return t("Not checked");
  return new Date(seconds * 1000).toLocaleString(getLanguage());
}

function formatBytes(value) {
  let bytes = Number(value || 0);
  if (!Number.isFinite(bytes) || bytes < 0) bytes = 0;
  const units = ["B", "KB", "MB", "GB"];
  let index = 0;
  while (bytes >= 1024 && index < units.length - 1) {
    bytes /= 1024;
    index += 1;
  }
  return `${bytes.toFixed(bytes >= 10 || index === 0 ? 0 : 1)} ${units[index]}`;
}

function formatDate(value) {
  if (!value) return t("Unknown");
  return new Date(value).toLocaleDateString(getLanguage(), { year: "numeric", month: "short", day: "2-digit" });
}

function ui(message, values) {
  return escapeHtml(t(message, values));
}

function escapeHtml(value) {
  return String(value ?? "")
    .replaceAll("&", "&amp;")
    .replaceAll("<", "&lt;")
    .replaceAll(">", "&gt;")
    .replaceAll('"', "&quot;");
}

function escapeAttr(value) {
  return escapeHtml(value).replaceAll("'", "&#39;");
}

window.addEventListener("error", (event) => {
  if (event.error) void invoke("report_settings_error", { kind: "ScriptError" }).catch(() => {});
});
window.addEventListener("unhandledrejection", () => {
  void invoke("report_settings_error", { kind: "UnhandledRejection" }).catch(() => {});
});

boot();
