// LumaCore - Steam client hook layer for SteaMidra.
// Copyright (c) 2025-2026 Midrag (https://github.com/Midrags).
// Distributed under the GNU General Public License v3 or later.
// See <https://www.gnu.org/licenses/> for the full license text.
const { readFileSync } = require('node:fs');
const { runInNewContext } = require('node:vm');
const assert = require('node:assert/strict');
const source = readFileSync(require('node:path').join(__dirname, '../runtime/ManifestRetry.js'), 'utf8');

async function scenario(item, overview = {paused:false}, enabled = true) {
    let calls = 0, tick, acks = 0;
    const request = {app_id:460950, nonce:'1-1', failed_epoch:Math.floor(Date.now()/1000), expires_epoch:Date.now()/1000+60};
    const world = {
        location:{origin:'https://steamloopback.host',pathname:'/index.html'},
        setInterval:fn=>{tick=fn;},
        fetch:async url=> {
            if(url.includes('ready.js')) return {ok:true};
            if(url.includes('ack-')) {acks++; return {ok:true};}
            return {ok:true,text:async()=>JSON.stringify({enabled,requests:[request]})};
        },
        SteamClient:{Downloads:{ResumeAppUpdate:(app,client)=>{assert.equal(app,460950);assert.equal(client,'0');calls++;}}},
        downloadsStore:{GetDownloadItem:()=>item,LocalDownloadOverview:overview}
    };
    world.window=world;
    runInNewContext(source,world);
    await new Promise(resolve=>setImmediate(resolve));
    await tick();
    return {calls,acks,state:world.__lumaManifestRetry};
}
(async()=>{
    let r=await scenario({active:false,paused:false,completed:false,update_result:3,completed_time:0});
    assert.equal(r.calls,1);assert.equal(r.acks,1);
    r=await scenario({active:false,paused:false,completed:true,update_result:0,completed_time:0});
    assert.equal(r.calls,1,'stale completed row cannot mask native failure');
    for (const item of [{active:true},{paused:true},{completed:true,completed_time:Date.now()/1000+10}])
        assert.equal((await scenario(item)).calls,0);
    assert.equal((await scenario({active:false}, {paused:true})).calls,0);
    assert.equal((await scenario({active:false}, {paused:false}, false)).calls,0);
    console.log('Steam retry gating and deduplication contracts passed');
})().catch(error=>{console.error(error);process.exitCode=1;});
