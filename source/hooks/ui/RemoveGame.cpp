// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.

#include "hooks/ui/RemoveGame.h"

#include "core/entry.h"
#include "hooks/ui/SteamUI.h"
#include "hooks/ui/CefInject.h"
#include "config/LuaLoader.h"
#include "config/Settings.h"
#include "runtime/DepotCachePublisher.h"
#include "runtime/Logger.h"
#include "steam/Enums.h"
#include "steam/Structs.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

    // ── Watcher state ─────────────────────────────────────────────────────
    // All touched only from SteamUI's RunFrame hook (UI thread), so no lock
    // is needed beyond the codebase's existing tolerance for LuaLoader map
    // reads while DirWatch mutates them on its monitor thread.
    std::unordered_map<AppId_t, uint32_t> g_lastState;
    std::set<AppId_t>                     g_purged;

    // ── luma-removegame.js: injected into steamui/index.html ──────────────
    // Appends a "Remove this game" item to the library game context menu.
    // On click it shows a confirmation dialog, then fetches
    // /luma-purge-<appId>.js. That read lands in the webhelper payload's
    // CreateFileW hook (WebHelperHtmlRedirect.cpp), which queues a marker
    // file; steam.exe's RunFrame hook drains the markers and calls
    // PurgeApp(), which purges registry/depotcache/shadercache and deletes the
    // .lua file live. DirWatch sees the deletion, unloads the app and queues a
    // main-thread license refresh; SteamUI clears the cached owned bit and the
    // card leaves the running library without a restart. A toast after the
    // confirmed click confirms the removal.
    // (The earlier SteamClient.Console.ExecCommand
    // route was abandoned: the JS console dispatches inside webhelper's
    // steamclient64.dll, while the app_uninstall handler lives in steam.exe's
    // steamui.dll, so the command never reached the hook — verified live via
    // Console.RegisterForSpewOutput.)
    //
    // DOM facts (verified against the shipped steamui JS on current builds —
    // sp.js, the bundle that owns ContextMenu):
    //   * items are DIV.contextMenuItem: the readable class literal is emitted
    //     next to the per-build CSS-module hash, so it survives updates;
    //   * items carry NO role="menuitem" and the wrapper carries no
    //     role="menu" on current builds, so ARIA anchors are dead;
    //   * the wrapper renders this.props.children directly, i.e. the items are
    //     its DIRECT children, and it is the element that carries the inline
    //     position style;
    //   * it is mounted over a full-viewport ContextMenuMouseOverlay, which is
    //     what document.elementFromPoint() at the click coordinates lands on
    //     (the menu opens with a small gap from the cursor), so cursor
    //     hit-testing is not a usable host-discovery strategy;
    //   * hover flyouts ("Manage", "Add to") are separate panels that Steam
    //     mounts AFTER the main menu inside the overlay, so the top-level menu
    //     is always the first menu wrapper in DOM order — the script injects
    //     only into that first root and never into submenu panels.
    // The appid is recovered from the row's own data-appid attribute (Steam's
    // library row / AppBody carries data-appid=<nAppID>), falling back to
    // image URLs — BuildLibraryAssetURL serves artwork as
    // assets/steam/apps/<appid>/<file>, store pages use
    // store_item_assets/steam/apps/<appid>/, older builds used
    // assets/<appid>/ — then to the /library/app/<id> route. The library
    // page's own SteamClient has no .Installs nor .Console; the shared JS
    // context it was opened from (window.opener) exposes the full surface.
    constexpr const char* kRemoveGameJs = R"JS(/* luma-removegame (LumaCore) — injected into the Steam UI document.
   Adds "Remove this game" to the library game context menu for Lua-added apps.

   Verified against the live client (Steam 1792618285):
   - the game context menu is rendered IN-PAGE: items are DIV.contextMenuItem
     and they are direct children of the contextMenuContents wrapper;
   - list view rows carry NO data-appid and NO artwork URL, so the appid is
     resolved through the React fiber (__reactFiber$<id> → memoizedProps.appid),
     with data-appid / artwork URL / route as fallbacks.
   - the entry is only added to the MAIN context menu: "Manage" / "Add to"
     flyouts mount after it, so only the first menu root in DOM order is ever
     patched. */
(function () {
  if (window.__lumaRemoveGame) return;
  window.__lumaRemoveGame = true;

  var ITEM_SEL = '.contextMenuItem';
  var MARK = 'data-luma-remove';
  var LABEL = 'Remove this game';
  var EMBEDDED_APPS = /*LUMA_APPS*/[];

  var lastAppId = null;
  var lastLabel = null;
  var lastAt = 0;
  var apps = null;
  var appsAt = 0;
  var polling = false;

  function log(m) {
    try { (window.__lumaLog = window.__lumaLog || []).push(m); } catch (e) {}
  }

  // ── appid resolution ─────────────────────────────────────────────────
  var APP_RES = [
    /assets\/steam\/apps\/(\d+)\//,
    /steam\/apps\/(\d+)\//,
    /store_item_assets\/steam\/apps\/(\d+)\//,
    /assets\/(\d+)\//
  ];

  // Steam's library is React; every rendered node carries __reactFiber$<id>.
  // Walking up memoizedProps is the only appid source in list view.
  function fiberAppId(el) {
    if (!el || !Object.keys) return null;
    var keys = Object.keys(el), key = null;
    for (var i = 0; i < keys.length; i++) {
      if (keys[i].indexOf('__reactFiber$') === 0) { key = keys[i]; break; }
    }
    if (!key) return null;
    var fiber = el[key], depth = 0;
    while (fiber && depth++ < 20) {
      var p = fiber.memoizedProps;
      if (p && typeof p === 'object') {
        if (typeof p.appid === 'number' && p.appid > 0) return String(p.appid);
        if (typeof p.nAppID === 'number' && p.nAppID > 0) return String(p.nAppID);
        if (typeof p.unAppID === 'number' && p.unAppID > 0) return String(p.unAppID);
        if (p.app && typeof p.app.nAppID === 'number' && p.app.nAppID > 0)
          return String(p.app.nAppID);
      }
      fiber = fiber.return;
    }
    return null;
  }

  function attrAppId(el) {
    var node = el, depth = 0;
    while (node && node.getAttribute && depth++ < 40) {
      var v = node.getAttribute('data-appid') || node.getAttribute('data-ds-appid');
      if (v && /^\d+$/.test(v)) return v;
      node = node.parentElement;
    }
    return null;
  }

  function imgAppId(el) {
    if (!el || !el.querySelectorAll) return null;
    var imgs = el.querySelectorAll('img');
    for (var i = 0; i < imgs.length && i < 16; i++) {
      var src = imgs[i].src || '';
      for (var r = 0; r < APP_RES.length; r++) {
        var m = src.match(APP_RES[r]);
        if (m && m[1]) return m[1];
      }
    }
    return null;
  }

  // Shortest readable text at/above the right-clicked node — the library
  // row's own label. Used only to name the game in the confirmation dialog.
  function rowLabel(target) {
    var node = target, best = null;
    for (var d = 0; node && node.nodeType === 1 && d < 12; d++) {
      var t = (node.textContent || '').replace(/\s+/g, ' ').trim();
      if (t && t.length <= 48 && (!best || t.length < best.length)) best = t;
      if (node === document.body) break;
      node = node.parentElement;
    }
    return best;
  }

  function appIdOf(target) {
    // The click target is an arbitrary child of the row (label, icon, spacer),
    // so try the fiber on each ancestor until one carries the appid.
    var node = target, depth = 0;
    while (node && node.nodeType === 1 && depth++ < 15) {
      var id = fiberAppId(node);
      if (id) return id;
      node = node.parentElement;
    }
    var fallback = attrAppId(target) || imgAppId(target);
    if (fallback) return fallback;
    var m = (location.href || '').match(/\/library\/app\/(\d+)/);
    return m ? m[1] : null;
  }

  // ── Lua gating ───────────────────────────────────────────────────────
  function isLuaApp(id) {
    if (!id) return false;
    var list = apps || EMBEDDED_APPS;
    for (var i = 0; i < list.length; i++) {
      if (String(list[i]) === String(id)) return true;
    }
    return false;
  }

  function refreshApps() {
    if (Date.now() - appsAt < 2000) return;
    appsAt = Date.now();
    try {
      fetch('/luma-apps.js?t=' + Date.now(), { cache: 'no-store' })
        .then(function (r) { return r.text(); })
        .then(function (txt) {
          var m = txt.match(/\[[0-9,\s]*\]/);
          if (!m) return;
          var parts = m[0].slice(1, -1).split(','), out = [];
          for (var i = 0; i < parts.length; i++) {
            var s = parts[i].replace(/\s+/g, '');
            if (s) out.push(s);
          }
          apps = out;
          log('apps=' + out.length);
        })
        .catch(function () {});
    } catch (err) { /* keep the embedded snapshot */ }
  }

  // ── menu patching ────────────────────────────────────────────────────
  function menuRoots() {
    var items = document.querySelectorAll(ITEM_SEL), roots = [];
    for (var i = 0; i < items.length; i++) {
      var p = items[i].parentElement;
      if (!p || roots.indexOf(p) !== -1) continue;
      var r = p.getBoundingClientRect();
      if (!(r.width > 40 && r.height > 8)) continue;
      if (r.width > window.innerWidth * 0.8 || r.height > window.innerHeight * 0.95) continue;
      roots.push(p);
    }
    return roots;
  }

  function setLabel(node, text) {
    var target = null;
    (function walk(el) {
      for (var c = el.firstElementChild; c; c = c.nextElementSibling) walk(c);
      if (!target && el !== node && !el.firstElementChild &&
          el.textContent && el.textContent.trim()) target = el;
    })(node);
    if (target) { target.textContent = text; return; }
    node.textContent = text;
  }

  function pickRef(root) {
    var kids = root.children || [], plain = null, last = null;
    for (var i = 0; i < kids.length; i++) {
      var el = kids[i];
      if (!el.classList || !el.classList.contains('contextMenuItem')) continue;
      if (!el.textContent || !el.textContent.trim()) continue;
      last = el;
      if (!plain && !el.querySelector('svg,img,input')) plain = el;
    }
    return plain || last;
  }

  function injectInto(root) {
    if (!lastAppId || !isLuaApp(lastAppId)) return;
    if (root.querySelector('[' + MARK + ']')) return;
    var ref = pickRef(root);
    if (!ref) { log('no ref in menu'); return; }
    var item = ref.cloneNode(true);
    item.setAttribute(MARK, '1');
    item.setAttribute('aria-label', LABEL);
    item.removeAttribute('id');
    item.removeAttribute('data-appid');
    setLabel(item, LABEL);
    item.addEventListener('mousedown', function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
    }, true);
    item.addEventListener('click', function (ev) {
      ev.preventDefault();
      ev.stopPropagation();
      var id = lastAppId;
      try { if (root.parentNode) root.parentNode.removeChild(root); } catch (err) {}
      confirmRemove(id, lastLabel);
    }, true);
    root.appendChild(item);
    log('injected for ' + lastAppId);
  }

  function patchMenus() {
    if (!lastAppId) return;
    if (Date.now() - lastAt > 4000) return;
    if (!isLuaApp(lastAppId)) return;
    // Inject into the MAIN context menu only. "Manage" / "Add to" open their
    // own flyout panels, and Steam mounts those panels AFTER the main menu's
    // contents inside the same overlay, so the main menu is always the first
    // menu root in DOM order. Injecting into every root would also surface
    // "Remove this game" inside the submenus.
    var roots = menuRoots();
    if (roots.length) injectInto(roots[0]);
  }

  function poll() {
    if (polling) return;
    polling = true;
    (function tick() {
      patchMenus();
      if (Date.now() - lastAt < 1500) setTimeout(tick, 50);
      else polling = false;
    })();
  }

  function clearInjected() {
    var old = document.querySelectorAll('[' + MARK + ']');
    for (var i = 0; i < old.length; i++) {
      if (old[i].parentNode) old[i].parentNode.removeChild(old[i]);
    }
  }

  // ── uninstall routing ────────────────────────────────────────────────
  // The page cannot touch the filesystem, so the confirmed click fetches a
  // magic URL. The webhelper payload's CreateFileW hook sees that read and
  // queues a marker file; steam.exe drains it (RunFrame) and runs PurgeApp.
  function requestPurge(appId) {
    var id = Number(appId);
    if (!isFinite(id) || id <= 0) return;
    log('purge ' + id);
    try {
      fetch('/luma-purge-' + id + '.js', { cache: 'no-store' }).catch(function () {});
    } catch (err) {
      log('purge fetch error');
    }
  }

  // ── confirmation dialog ──────────────────────────────────────────────
  function closeDialog() {
    var old = document.querySelectorAll('[data-luma-dialog]');
    for (var i = 0; i < old.length; i++) {
      if (old[i].parentNode) old[i].parentNode.removeChild(old[i]);
    }
    if (g_dialogKey) {
      document.removeEventListener('keydown', g_dialogKey, true);
      g_dialogKey = null;
    }
  }

  var g_dialogKey = null;

  function btn(text, danger) {
    var b = document.createElement('button');
    b.type = 'button';
    b.textContent = text;
    var base = 'padding:8px 20px;font-size:14px;cursor:pointer;' +
      'font-family:inherit;border:1px solid #0e141b;border-radius:2px;';
    b.style.cssText = base + (danger
      ? 'background:#a8432f;color:#ffffff;'
      : 'background:#3a4048;color:#c7d5e0;');
    b.onmouseover = function () {
      b.style.background = danger ? '#c14f34' : '#464d57';
    };
    b.onmouseout = function () {
      b.style.background = danger ? '#a8432f' : '#3a4048';
    };
    return b;
  }

  // ── pending-removal toast ────────────────────────────────────────────
  // Shown after the user confirms Remove. The game stays visible until Steam
  // restarts (the .lua is deleted on next startup, not live — deleting it in
  // session crashes Steam's library-refresh path), so a clear, separate
  // confirmation that the removal is queued is what the user actually asked for.
  function notify(msg) {
    try {
      var n = document.createElement('div');
      n.setAttribute('data-luma-toast', '1');
      n.style.cssText = 'position:fixed;left:50%;top:64px;transform:translateX(-50%);' +
        'z-index:2147483647;max-width:440px;padding:14px 18px;' +
        'background:#1b2838;border:1px solid #a8432f;border-radius:3px;' +
        'box-shadow:0 0 16px rgba(0,0,0,0.6);color:#c7d5e0;font-size:14px;' +
        'line-height:1.4;font-family:"Motiva Sans",Arial,Helvetica,sans-serif;' +
        'text-align:center;opacity:0;transition:opacity 0.25s ease;';
      n.textContent = msg;
      (document.body || document.documentElement).appendChild(n);
      requestAnimationFrame(function () { n.style.opacity = '1'; });
      setTimeout(function () {
        n.style.opacity = '0';
        setTimeout(function () { if (n.parentNode) n.parentNode.removeChild(n); }, 320);
      }, 4500);
    } catch (e) {}
  }

  function confirmRemove(id, label) {
    if (!id) return;
    closeDialog();
    var name = (label && String(label).trim()) || ('app ' + id);

    var overlay = document.createElement('div');
    overlay.setAttribute('data-luma-dialog', '1');
    overlay.style.cssText = 'position:fixed;left:0;top:0;right:0;bottom:0;' +
      'background:rgba(0,0,0,0.75);z-index:2147483647;display:flex;' +
      'align-items:center;justify-content:center;';

    var dlg = document.createElement('div');
    dlg.setAttribute('data-luma-dialog', '1');
    dlg.style.cssText = 'width:440px;max-width:92vw;background:#1b2838;' +
      'border:1px solid #000;box-shadow:0 0 14px rgba(0,0,0,0.65);' +
      'font-family:"Motiva Sans",Arial,Helvetica,sans-serif;' +
      'color:#c7d5e0;font-size:14px;line-height:1.45;';

    var title = document.createElement('div');
    title.textContent = 'Remove this game';
    title.style.cssText = 'padding:16px 18px 0;font-size:17px;' +
      'font-weight:bold;color:#ffffff;';

    var body = document.createElement('div');
    body.style.cssText = 'padding:10px 18px 2px;';
    body.textContent = 'Remove "' + name + '" from your Steam library? ' +
      'Its configuration will be removed and the game will disappear ' +
      'from your library immediately. ' +
      'This cannot be undone.';

    var row = document.createElement('div');
    row.style.cssText = 'display:flex;justify-content:flex-end;gap:10px;' +
      'padding:18px;';

    var cancel = btn('Cancel', false);
    var remove = btn('Remove', true);

    function done(ok) {
      closeDialog();
      if (ok) {
        notify('Removed "' + name + '" from your library.');
        requestPurge(id);
      }
    }
    cancel.addEventListener('click', function () { done(false); });
    remove.addEventListener('click', function () { done(true); });
    overlay.addEventListener('mousedown', function (ev) {
      if (ev.target === overlay) done(false);
    });

    row.appendChild(cancel);
    row.appendChild(remove);
    dlg.appendChild(title);
    dlg.appendChild(body);
    dlg.appendChild(row);
    overlay.appendChild(dlg);
    (document.body || document.documentElement).appendChild(overlay);

    g_dialogKey = function (ev) {
      if (ev.key === 'Escape' || ev.key === 'Esc') {
        ev.stopPropagation();
        ev.preventDefault();
        done(false);
      }
    };
    document.addEventListener('keydown', g_dialogKey, true);
    try { cancel.focus(); } catch (e) {}
    log('dialog ' + id);
  }

  document.addEventListener('contextmenu', function (e) {
    clearInjected();
    lastAppId = appIdOf(e.target) || null;
    lastLabel = rowLabel(e.target);
    lastAt = Date.now();
    log('ctx appid=' + lastAppId + ' lua=' + isLuaApp(lastAppId));
    refreshApps();
    poll();
  }, true);

  var scheduled = false;
  var obs = new MutationObserver(function () {
    if (scheduled) return;
    scheduled = true;
    setTimeout(function () { scheduled = false; patchMenus(); }, 60);
  });
  obs.observe(document.documentElement, { childList: true, subtree: true });

  refreshApps();
  log('loaded');
})();
)JS";

    // ── Live Lua-appid list (steamui/luma-apps.js) ───────────────────────
    // The menu script has to answer "is this a Lua-added game?" inside the
    // page, where the filesystem is unreachable. LumaCore publishes the
    // tracked set as a tiny script the page fetches on right-click; it is
    // rewritten whenever the set changes, so hot-reloaded .lua files are
    // visible to a UI that never reloads. The same ids are baked into
    // luma-removegame.js as a startup fallback.
    std::mutex g_appListMutex;
    uint64_t   g_appListHash = 0;

    uint64_t HashAppIds(const std::vector<AppId_t>& apps) {
        uint64_t h = 1469598103934665603ull;  // FNV-1a offset basis
        for (AppId_t id : apps) {
            h ^= static_cast<uint64_t>(id);
            h *= 1099511628211ull;
        }
        h ^= static_cast<uint64_t>(apps.size());
        return h;
    }

    std::string AppIdListBody(const std::vector<AppId_t>& apps) {
        std::string body;
        body.reserve(apps.size() * 8);
        for (size_t i = 0; i < apps.size(); ++i) {
            if (i) body += ',';
            body += std::to_string(apps[i]);
        }
        return body;
    }

    // Writes steamui/luma-apps.js when the tracked set actually changed.
    // Cheap to call from the RunFrame hook: a hash compare on the common path.
    void WriteAppList(const std::vector<AppId_t>& apps) {
        namespace fs = std::filesystem;
        std::lock_guard<std::mutex> lock(g_appListMutex);
        const uint64_t hash = HashAppIds(apps);
        if (hash == g_appListHash) return;

        const fs::path path = fs::path(SteamInstallPath) / "steamui" / "luma-apps.js";
        const std::string body =
            "/* luma-apps (LumaCore) */\nwindow.__lumaApps=[" + AppIdListBody(apps) + "];\n";
        // Atomic: the webhelper may read this file on any right-click while the
        // set is being rewritten; a truncated script would drop the menu gate.
        if (!DepotCachePublisher::AtomicWrite(path, body)) {
            LOG_STEAMUICH_WARN("RemoveGame: cannot write {}", path.string());
            return;
        }
        g_appListHash = hash;
        LOG_STEAMUICH_DEBUG("RemoveGame: {} rewritten ({} lua appids)",
                            path.string(), apps.size());
    }

    // Numeric <appid>.lua files in the stplug-in folder. PublishUiAssets can
    // run before the Lua map is populated, but the files are already on disk,
    // so seeding the published list from them keeps the menu correct during
    // the first seconds after launch.
    std::vector<AppId_t> LuaAppIdsFromDisk() {
        namespace fs = std::filesystem;
        std::vector<AppId_t> ids;
        std::error_code ec;
        const fs::path dir(LuaDir);
        if (!fs::is_directory(dir, ec)) return ids;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = entry.path().filename().string();
            if (name.size() < 6) continue;  // "<id>.lua"
            if (name.compare(name.size() - 4, 4, ".lua") != 0) continue;
            const std::string stem = name.substr(0, name.size() - 4);
            if (stem.find_first_not_of("0123456789") != std::string::npos) continue;
            try {
                const unsigned long id = std::stoul(stem);
                if (id > 0) ids.push_back(static_cast<AppId_t>(id));
            } catch (...) {
                /* skip malformed name */
            }
        }
        std::sort(ids.begin(), ids.end());
        return ids;
    }

    // Writes <Steam>\lumacore\index.patched.html — the pristine UI document
    // plus our script tag. The webhelper payload (WebHelperHtmlRedirect.cpp)
    // redirects reads of steamui\index.html here, so the UI loads our script
    // while Steam's own file stays byte-identical. Patching that file in place
    // made Steam re-download the client package on every launch
    // ("BVerifyInstalledFiles: steamui\index.html is N bytes, expected M").
    void WritePatchedHtml() {
        namespace fs = std::filesystem;
        const fs::path src = fs::path(SteamInstallPath) / "steamui" / "index.html";
        const fs::path dir = fs::path(SteamInstallPath) / "lumacore";
        const fs::path dst = dir / "index.patched.html";

        std::ifstream in(src, std::ios::binary);
        if (!in) {
            LOG_STEAMUICH_WARN("RemoveGame: cannot read {}", src.string());
            return;
        }
        std::stringstream ss;
        ss << in.rdbuf();
        std::string html = ss.str();
        if (html.empty()) {
            LOG_STEAMUICH_WARN("RemoveGame: {} is empty; redirect skipped", src.string());
            return;
        }

        if (html.find("luma-removegame.js") == std::string::npos) {
            const std::string tag = "<script defer src=\"/luma-removegame.js\"></script>";
            const auto at = html.find("</head>");
            if (at == std::string::npos) {
                LOG_STEAMUICH_WARN("RemoveGame: {} has no </head>; redirect skipped",
                                   src.string());
                return;
            }
            html.insert(at, tag);
        }
        if (html.find("luma-manifest-retry.js") == std::string::npos) {
            const auto at = html.find("</head>");
            if (at != std::string::npos) html.insert(at, "<script defer src=\"/luma-manifest-retry.js\"></script>");
        }

        // Atomic: the webhelper may open this document at any moment during a
        // client (re)start; serving a half-written copy breaks the UI load.
        if (!DepotCachePublisher::AtomicWrite(dst, html)) {
            LOG_STEAMUICH_WARN("RemoveGame: cannot write {}", dst.string());
            return;
        }
        LOG_STEAMUICH_INFO("RemoveGame: {} written ({} bytes)", dst.string(), html.size());
    }

    // Reads the .lua text and extracts `setManifestid(<depot>, <gid>)`
    // pairs so the depotcache manifests LumaCore wrote for this app can be
    // removed with their exact archive names (<depot>_<gid>.manifest).
    std::vector<std::pair<uint32_t, uint64_t>> ParseSetManifestid(const std::string& text) {
        std::vector<std::pair<uint32_t, uint64_t>> pairs;
        size_t pos = 0;
        while ((pos = text.find("setManifestid", pos)) != std::string::npos) {
            size_t open = text.find('(', pos);
            if (open == std::string::npos) break;
            size_t comma = text.find(',', open);
            if (comma == std::string::npos) { pos = open + 1; continue; }
            size_t close = text.find(')', comma);
            if (close == std::string::npos) { pos = comma + 1; continue; }
            std::string depotStr = text.substr(open + 1, comma - open - 1);
            std::string gidStr = text.substr(comma + 1, close - comma - 1);
            auto trim = [](std::string& s) {
                while (!s.empty() && (s.front() == ' ' || s.front() == '\t')) s.erase(s.begin());
                while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.pop_back();
                // Steam's own lua files quote the gid: "1694455628988259083"
                if (s.size() >= 2 && s.front() == '"' && s.back() == '"')
                    s = s.substr(1, s.size() - 2);
            };
            trim(depotStr); trim(gidStr);
            try {
                size_t used = 0;
                unsigned long depot = std::stoul(depotStr, &used);
                if (used != depotStr.size()) { pos = close + 1; continue; }
                unsigned long long gid = std::stoull(gidStr, &used);
                if (used != gidStr.size()) { pos = close + 1; continue; }
                pairs.emplace_back(static_cast<uint32_t>(depot), static_cast<uint64_t>(gid));
            } catch (...) {
                /* skip malformed call */
            }
            pos = close + 1;
        }
        return pairs;
    }

    void DeleteDepotcacheManifests(const std::string& luaText) {
        namespace fs = std::filesystem;
        const fs::path depotcacheDir = fs::path(SteamInstallPath) / "depotcache";
        std::error_code ec;
        if (!fs::exists(depotcacheDir, ec)) return;
        for (const auto& [depot, gid] : ParseSetManifestid(luaText)) {
            char name[64];
            snprintf(name, sizeof(name), "%u_%llu.manifest",
                     static_cast<unsigned>(depot),
                     static_cast<unsigned long long>(gid));
            const fs::path target = depotcacheDir / name;
            if (fs::exists(target, ec)) {
                if (fs::remove(target, ec)) {
                    LOG_STEAMUICH_INFO("RemoveGame: purged {}", target.string());
                }
            }
        }
    }

    void DeleteRegistryAppKey(AppId_t appId) {
        wchar_t subkey[64];
        swprintf_s(subkey, L"Software\\Valve\\Steam\\Apps\\%u",
                   static_cast<unsigned>(appId));
        LSTATUS st = RegDeleteTreeW(HKEY_CURRENT_USER, subkey);
        if (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND) {
            LOG_STEAMUICH_INFO("RemoveGame: registry key cleared for appId={}", appId);
        } else {
            LOG_STEAMUICH_WARN("RemoveGame: RegDeleteTreeW appId={} winerr={}", appId, st);
        }
    }

    void DeleteShadercacheDir(AppId_t appId) {
        namespace fs = std::filesystem;
        const fs::path dir = fs::path(SteamInstallPath) / "steamapps" / "shadercache"
                           / std::to_string(appId);
        std::error_code ec;
        if (fs::exists(dir, ec)) {
            fs::remove_all(dir, ec);
            LOG_STEAMUICH_INFO("RemoveGame: shadercache{} removed (err={})",
                               dir.string(), ec ? ec.message() : "ok");
        }
    }

    // Every Steam "steamapps" directory: the main install folder plus each
    // "path" entry in libraryfolders.vdf. An app counts as installed iff
    // appmanifest_<id>.acf exists in one of them — the same rule Steam's
    // content system uses. Used to keep the RunFrame watcher away from
    // never-installed Lua apps (see HandleRunFrame).
    std::vector<std::filesystem::path> SteamAppsDirs() {
        namespace fs = std::filesystem;
        std::vector<fs::path> dirs;
        const fs::path mainApps = fs::path(SteamInstallPath) / "steamapps";
        dirs.push_back(mainApps);

        const fs::path vdf = mainApps / "libraryfolders.vdf";
        std::ifstream in(vdf, std::ios::binary);
        if (!in) return dirs;
        std::string line;
        const std::string kPathKey = "\"path\"";
        while (std::getline(in, line)) {
            const size_t pos = line.find(kPathKey);
            if (pos == std::string::npos) continue;
            const size_t q1 = line.find('"', pos + kPathKey.size());
            if (q1 == std::string::npos) continue;
            const size_t q2 = line.find('"', q1 + 1);
            if (q2 == std::string::npos) continue;
            // VDF escapes backslashes/quotes; unescape the common pair.
            std::string p = line.substr(q1 + 1, q2 - q1 - 1);
            std::string unescaped;
            unescaped.reserve(p.size());
            for (size_t i = 0; i < p.size(); ++i) {
                if (p[i] == '\\' && i + 1 < p.size() &&
                    (p[i + 1] == '\\' || p[i + 1] == '"')) {
                    unescaped.push_back(p[i + 1]);
                    ++i;
                } else {
                    unescaped.push_back(p[i]);
                }
            }
            if (!unescaped.empty()) dirs.push_back(fs::path(unescaped) / "steamapps");
        }
        return dirs;
    }

    bool AppHasManifest(AppId_t appId) {
        namespace fs = std::filesystem;
        const std::string name =
            "appmanifest_" + std::to_string(appId) + ".acf";
        std::error_code ec;
        for (const auto& dir : SteamAppsDirs()) {
            if (fs::exists(dir / name, ec)) return true;
        }
        return false;
    }

}  // namespace

namespace RemoveGame {
    // ── Deferred .lua deletion ──────────────────────────────────────────
    // PurgeApp deletes the .lua live. If that fails (file locked), its path is
    // recorded in <Steam>\lumacore\purge\pending.lua-del and the file is
    // deleted at the next startup, at the top of ParseDirectory, so the app
    // never loads and never reaches the library.
    // A hot-reload re-add cancels the pending deletion (DirWatch ADD path).
    std::string PendingLuaListPath() {
        return (std::filesystem::path(SteamInstallPath) / "lumacore" / "purge"
                / "pending.lua-del").string();
    }

    // Every directory a <appid>.lua can live in: the main Lua dir plus the
    // configured extra paths. The purge must find the real file to defer it.
    std::vector<std::filesystem::path> LuaSearchDirs() {
        std::vector<std::filesystem::path> dirs;
        dirs.emplace_back(std::string(LuaDir));
        for (const auto& p : Settings::luaPaths) dirs.emplace_back(p);
        return dirs;
    }

    std::string FindLuaFile(AppId_t appId) {
        const std::string name = std::to_string(appId) + ".lua";
        std::error_code ec;
        for (const auto& dir : LuaSearchDirs()) {
            const auto candidate = dir / name;
            if (std::filesystem::exists(candidate, ec)) return candidate.string();
        }
        return {};
    }

    void DeferLuaDeletion(const std::string& luaPath) {
        if (luaPath.empty()) return;
        std::error_code ec;
        const auto listPath = std::filesystem::path(PendingLuaListPath());
        std::filesystem::create_directories(listPath.parent_path(), ec);
        std::ofstream out(listPath, std::ios::app | std::ios::binary);
        if (out) out << luaPath << "\n";
    }

    // Startup: delete the deferred .lua files and clear the list. Called from
    // ParseDirectory before the folder scan so the apps never load.
    void ApplyPendingLuaDeletions() {
        namespace fs = std::filesystem;
        const std::string listPath = PendingLuaListPath();
        std::error_code ec;
        if (!fs::exists(listPath, ec)) return;
        std::vector<std::string> keep;
        {
            std::ifstream in(listPath, std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                if (!fs::remove(fs::path(line), ec)) keep.push_back(line);
            }
        }
        if (keep.empty()) {
            fs::remove(listPath, ec);
        } else {
            // Files that could not be deleted (locked?) stay queued.
            std::ofstream out(listPath, std::ios::trunc | std::ios::binary);
            for (const auto& p : keep) out << p << "\n";
        }
    }

    // Hot-reload re-add: the .lua is back, so drop it from the pending list.
    void CancelPendingLuaDeletion(const std::string& luaPath) {
        namespace fs = std::filesystem;
        const std::string listPath = PendingLuaListPath();
        std::error_code ec;
        if (!fs::exists(listPath, ec)) return;
        std::vector<std::string> keep;
        {
            std::ifstream in(listPath, std::ios::binary);
            std::string line;
            while (std::getline(in, line)) {
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.empty()) continue;
                if (line != luaPath) keep.push_back(line);
            }
        }
        if (keep.empty()) {
            fs::remove(listPath, ec);
            return;
        }
        std::ofstream out(listPath, std::ios::trunc | std::ios::binary);
        for (const auto& p : keep) out << p << "\n";
    }


    void PurgeApp(AppId_t appId) {
        if (!LuaLoader::IsLuaTrackedApp(appId)) {
            LOG_STEAMUICH_DEBUG("RemoveGame: appId={} no longer Lua-tracked, skipping purge", appId);
            return;
        }

        // The real file, wherever it lives (main Lua dir or an extra path).
        const std::string luaPath = FindLuaFile(appId);

        // Steam's own uninstall already removed install dir, appmanifest
        // and its depotcache entries; purge the LumaCore-managed leftovers.
        std::string luaText;
        {
            std::ifstream in(luaPath, std::ios::binary);
            if (in) {
                std::stringstream ss;
                ss << in.rdbuf();
                luaText = ss.str();
            }
        }
        DeleteDepotcacheManifests(luaText);
        DeleteRegistryAppKey(appId);
        DeleteShadercacheDir(appId);

        // Drop the .lua file live. DirWatch sees the removal, unloads the app
        // from the Lua state and requests a main-thread license refresh; the
        // explicit-removal mark lets SteamUI clear the card's cached Owned bit
        // and drop the card without a Steam restart.
        bool liveDeleted = false;
        if (!luaPath.empty()) {
            std::error_code ec;
            liveDeleted = std::filesystem::remove(luaPath, ec);
            if (!liveDeleted && ec) {
                LOG_STEAMUICH_WARN("RemoveGame: appId={} live .lua delete failed ({}); deferring to next start",
                                   appId, ec.message());
            }
        }
        if (liveDeleted || luaPath.empty()) {
            SteamUI::MarkExplicitRemoval(appId);
            LOG_STEAMUICH_INFO("RemoveGame: appId={} purged; .lua deleted live", appId);
        } else {
            DeferLuaDeletion(luaPath);
            LOG_STEAMUICH_INFO("RemoveGame: appId={} purged; .lua deletion deferred to next start", appId);
        }
    }

    // Drains <Steam>\lumacore\purge\<appid>.req markers. The menu script's
    // confirmed click fetches /luma-purge-<appid>.js; the webhelper payload's
    // CreateFileW hook turns that read into one of these marker files (the
    // page itself has no filesystem access). PurgeApp deletes the .lua live,
    // and the DirWatch chain queues the main-thread license refresh that
    // evicts the card.
    // Stale markers (app already gone) are discarded on the next drain.
    void DrainPurgeRequests() {
        namespace fs = std::filesystem;
        const fs::path dir = fs::path(SteamInstallPath) / "lumacore" / "purge";
        std::error_code ec;
        if (!fs::is_directory(dir, ec)) return;
        for (const auto& entry : fs::directory_iterator(dir, ec)) {
            if (!entry.is_regular_file(ec)) continue;
            const std::string name = entry.path().filename().string();
            const std::string suffix = ".req";
            if (name.size() <= suffix.size() ||
                name.compare(name.size() - suffix.size(), suffix.size(), suffix) != 0) {
                continue;
            }
            const std::string stem = name.substr(0, name.size() - suffix.size());
            if (stem.find_first_not_of("0123456789") != std::string::npos) continue;
            try {
                const AppId_t appId = static_cast<AppId_t>(std::stoul(stem));
                if (appId > 0) PurgeApp(appId);
            } catch (...) {
                /* malformed marker: drop it below */
            }
            fs::remove(entry.path(), ec);
            // One purge per drain: each .lua deletion kicks a full license
            // refresh through DirWatch, and several in the same frame is the
            // cascade pattern that preceded the crash reports. The drain runs
            // every 30 frames, so a backlog clears in well under a second.
            return;
        }
    }

}  // namespace

namespace RemoveGame {

    void PublishUiAssets() {
        namespace fs = std::filesystem;
        const fs::path uiDir = fs::path(SteamInstallPath) / "steamui";
        const fs::path jsPath = uiDir / "luma-removegame.js";

        // Snapshot of the Lua-tracked set: published for live gating and baked
        // into the script as the fallback used before the first fetch. The Lua
        // map may still be empty this early, so the on-disk .lua names are
        // unioned in; the RunFrame refresh narrows it to the tracked set.
        std::vector<AppId_t> apps = LuaLoader::GetLibraryAppIds();
        for (AppId_t id : LuaAppIdsFromDisk()) {
            if (std::find(apps.begin(), apps.end(), id) == apps.end()) {
                apps.push_back(id);
            }
        }
        std::sort(apps.begin(), apps.end());
        WriteAppList(apps);

        // 1. Write the companion script (idempotent, overwrite is fine).
        std::string js;
        {
            js.assign(kRemoveGameJs);
            const std::string token = "/*LUMA_APPS*/[]";
            const auto at = js.find(token);
            if (at != std::string::npos) {
                js.replace(at, token.size(), "[" + AppIdListBody(apps) + "]");
            } else {
                LOG_STEAMUICH_WARN("RemoveGame: appid placeholder missing in script");
            }
            if (!DepotCachePublisher::AtomicWrite(jsPath, js)) {
                LOG_STEAMUICH_WARN("RemoveGame: cannot write {}", jsPath.string());
                return;
            }
            LOG_STEAMUICH_INFO("RemoveGame: {} written ({} lua appids)",
                               jsPath.string(), apps.size());
        }

        // 2. Publish the patched document the webhelper redirect serves in
        //    place of steamui\index.html (Steam's own file is left untouched).
        WritePatchedHtml();

        // 3. Dev delivery over DevTools, so a running UI picks the script up
        //    without a restart. Note: the webhelper redirect above only reaches
        //    the hidden SharedJSContext document — the library window is
        //    created as about:blank and has the UI evaluated into it, so it
        //    never reads index.html from disk. Until the pipe-based transport
        //    lands, this push is the only channel that reaches the library.
        if (Settings::cefDebugPort > 0) {
            CefInject::PushScriptAsync(js, Settings::cefDebugPort);
        }

        // NOTE: steamui\index.html is deliberately NOT touched. Steam verifies
        // the sizes of its own files at every start
        // ("BVerifyInstalledFiles: steamui\index.html is N bytes, expected M")
        // and re-downloads the whole client package when one differs, so
        // patching it made every launch trigger a client update. The script
        // above is only an asset on disk; it reaches the UI through the CEF
        // DevTools channel ([dev] cef_debug_port), which injects it into the
        // live document and re-injects on every load.
    }

    void HandleRunFrame(void* pController) {
        // Purge markers from the UI's "Remove this game" dialog. Throttled:
        // a directory scan every 30 frames is imperceptible next to the
        // per-app state walk below and keeps the click→purge latency < 1s.
        static uint32_t purgeTick = 0;
        if (++purgeTick >= 30) {
            purgeTick = 0;
            DrainPurgeRequests();
        }

        // Only apps Steam reports as fully uninstalled after having been
        // installed+tracked qualify. Seed the map on first sight so apps
        // already in Uninstalled state at startup are never purged.
        std::vector<AppId_t> apps = LuaLoader::GetLibraryAppIds();

        // Keep steamui/luma-apps.js in step with the tracked set so the menu
        // gates on "Lua-added" even after a hot reload added or dropped a .lua.
        WriteAppList(apps);

        // Forget apps that left the Lua set (their .lua was dropped by some
        // other path); keeps the map bounded and re-seeds fresh additions.
        std::set<AppId_t> current(apps.begin(), apps.end());
        for (auto it = g_lastState.begin(); it != g_lastState.end();) {
            if (!current.count(it->first)) it = g_lastState.erase(it);
            else ++it;
        }

        for (AppId_t appId : apps) {
            const uint32_t flags = SteamUI::GetAppStateFlags(pController, appId);
            auto [it, inserted] = g_lastState.try_emplace(appId, flags);
            if (inserted) {
                // Seed only — and never watch never-installed apps. A
                // Lua-added app with no appmanifest sits at
                // k_EAppStateUninstalled permanently, and every license
                // refresh (adding/removing any .lua) flickers its flags back
                // into that state. Watching such an app turned each flicker
                // into a false "Steam just uninstalled it" transition and
                // purged live library entries. Only apps Steam has actually
                // installed (manifest present) are watched for the
                // installed -> uninstalled transition.
                if (!AppHasManifest(appId)) g_lastState.erase(it);
                continue;
            }

            const uint32_t prev = it->second;
            it->second = flags;
            if (prev == k_EAppStateUninstalled || flags != k_EAppStateUninstalled)
                continue;
            if (g_purged.count(appId)) continue;
            g_purged.insert(appId);
            LOG_STEAMUICH_INFO("RemoveGame: appId={} transitioned to Uninstalled; purging", appId);
            PurgeApp(appId);
        }
    }

    void Reset() {
        g_lastState.clear();
        g_purged.clear();
    }

}  // namespace RemoveGame
