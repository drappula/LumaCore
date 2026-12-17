// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
(function () {
    'use strict';
    if (location.origin !== 'https://steamloopback.host' || location.pathname !== '/index.html' || window.__lumaManifestRetry) return;
    var handled = new Set();
    window.__lumaManifestRetry = {state: 'waiting', lastApp: 0};
    var busy = false;
    var readinessSent = false;
    async function tick() {
        if (busy || !window.SteamClient || !SteamClient.Downloads || !window.downloadsStore) return;
        busy = true;
        try {
            if (!readinessSent) {
                var ready = await fetch('/luma-manifest-ready.js', {cache: 'no-store'});
                readinessSent = ready.ok;
            }
            var response = await fetch('/luma-manifest-retry.json?t=' + Date.now(), {cache: 'no-store'});
            if (!response.ok) return;
            var text = await response.text();
            if (text.length > 16384) return;
            var data = JSON.parse(text);
            window.__lumaManifestRetry.state = data.enabled ? 'watching' : 'disabled';
            if (!data.enabled || !Array.isArray(data.requests) || data.requests.length > 32) return;
            for (var request of data.requests) {
                if (!Number.isInteger(request.app_id) || request.app_id <= 0 || request.app_id > 4294967295 ||
                    typeof request.nonce !== 'string' || !/^\d+-\d+$/.test(request.nonce) ||
                    request.expires_epoch < Date.now() / 1000 || handled.has(request.nonce)) continue;
                var item = downloadsStore.GetDownloadItem(request.app_id, '0');
                var overview = downloadsStore.LocalDownloadOverview;
                if (!item || item.active || item.paused || !overview || overview.paused) continue;
                // Validation failures can retain completed=true and result=0
                // from the earlier install. The native acquire failure is the
                // trigger; only a later completion supersedes it.
                if (item.completed && item.completed_time > request.failed_epoch) continue;
                handled.add(request.nonce);
                if (handled.size > 128) handled.delete(handled.values().next().value);
                SteamClient.Downloads.ResumeAppUpdate(request.app_id, '0');
                window.__lumaManifestRetry.state = 'resume-requested';
                window.__lumaManifestRetry.lastApp = request.app_id;
                fetch('/luma-manifest-ack-' + request.nonce + '-' + request.app_id + '.js', {cache: 'no-store'}).catch(function () {});
            }
        } catch (error) {
            window.__lumaManifestRetry.state = 'unavailable';
        } finally {
            busy = false;
        }
    }
    setInterval(tick, 2000);
    tick();
})();
