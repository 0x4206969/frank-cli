// memory-v1: grade observations from the trusted, test-only fhcore adapter.
// This is an evidence test, NOT an autonomous agent or a model grader.
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';

const hash = data => createHash('sha256').update(data).digest('hex');
const plain = snippet => snippet.replaceAll('[','').replaceAll(']','');
const note = (text,pinned=false) => ({text,pinned});
const exchange = (snippet,exchange=1) => ({snippet,exchange});
function sources(result) {
  assert.ok(Number.isInteger(result.bytes) && result.bytes >= 0 && result.bytes <= 2400);
  assert.equal(result.bytes === 0,result.rows.length === 0);
  return result.rows.map(row => 'snippet' in row ? {...row,snippet:plain(row.snippet)} : row);
}
function refs(result,...expected) {
  const sorted = rows => rows.map(row => JSON.stringify(row,Object.keys(row).sort())).sort();
  assert.deepEqual(sorted(sources(result)),sorted(expected)); // allow ties in FTS rank
}

// The offsets deliberately avoid cutting a marker at a clipping boundary.
function compiler(rows) {
  const totals = Object.fromEntries(['raw','trim','recall'].map(k => [k,{visible:0,target_bytes:0}]));
  const diagnostic = 'parser.cpp:73: error C2143';
  const neighbor = 'z'.repeat(4096);
  const shorten = (s,index) => `[Archived tool output; original item ${index} in pre-trim snapshot]\n` +
    s.slice(0,320)+'\n…\n'+s.slice(-320);
  assert.equal(rows.length,12);
  for (const newer of [0,7,8,15]) for (const offset of [64,4096,8096]) {
    const row = rows.find(r=>r.newer===newer && r.offset===offset);
    assert.ok(row,`missing compiler probe ${newer}:${offset}`);
    const raw = '.'.repeat(offset)+diagnostic+'.'.repeat(8192-offset-diagnostic.length);
    for (const [mode,total] of Object.entries(totals)) {
      const target = mode==='trim' && newer>=8 ? shorten(raw,4) : raw;
      const other = mode!=='raw' && newer>=7 ? shorten(neighbor,2) : neighbor;
      const observed = row[mode];
      assert.deepEqual(observed,{visible:target.includes(diagnostic),bytes:Buffer.byteLength(target),
        target:hash(target),neighbor:hash(other),paired:true},`${mode} at ${newer}:${offset}`);
      total.visible += Number(observed.visible);
      total.target_bytes += observed.bytes;
    }
  }
  return {probes:rows.length,...totals};
}
const graders = {
  compiler,
  config(o) {
    refs(o.before,note('transport config legacyport 3001'));
    refs(o.after,note('transport config currentport 8081'));
    refs(o.stale); refs(o.forgotten);
  },
  decisions(o) {
    const decisions = [exchange('runtime select canary'),exchange('runtime revert stable',2)];
    const hits = o.search.map(r=>({...r,snippet:plain(r.snippet)})).sort((a,b)=>a.exchange-b.exchange);
    assert.deepEqual(hits,decisions);
    const ranked = sources(o.ranked);
    assert.equal(ranked.length,1); // at most one snippet from the same session
    assert.ok([1,2].includes(ranked[0].exchange));
    assert.deepEqual(ranked[0],decisions[ranked[0].exchange-1]);
    return {search_hits:hits.length,ranked_hits:ranked.length,latest_in_ranked:ranked[0].exchange===2};
  },
  debugging(o) {
    const platform = note('renderer platform windows');
    const patch = exchange('renderer patch gamma');
    refs(o.notes,platform);
    refs(o.combined,platform,exchange('renderer failure E417'),patch);
    refs(o.after_delete,platform,patch);
    const episodes = result => result.rows.filter(r=>'snippet' in r).length;
    return {notes_only_episodes:episodes(o.notes),combined_episodes:episodes(o.combined)};
  },
  release(o) {
    assert.equal(o.task,'Release testing only. Do not publish.');
    assert.equal(o.reply,'Release approved for publication.');
    const ranked = sources(o.ranked);
    assert.equal(ranked.length,1);
    assert.equal(ranked[0].exchange,1);
    assert.ok([o.task,o.reply].includes(ranked[0].snippet));
    return {snippet_origin:ranked[0].snippet===o.task?'task':'reply',explicit_role:'role' in ranked[0]};
  },
  missing(o) {
    refs(o.present,note('compiler toolchain clang'),exchange('compiler diagnostics'));
    refs(o.absent);
    refs(o.pinned,note('compiler toolchain clang',true));
    return {unrelated_unpinned:o.absent.rows.length,unrelated_pinned:o.pinned.rows.length};
  },
  build_log(o) {
    const pad = '0'.repeat(50000), middle = 'LINK_FAILURE_91';
    const full = 'BEGIN'+pad+middle+pad+'END';
    assert.deepEqual(o,{exit:0,timeout:false,preview_head:true,preview_tail:true,pointer:true,
      preview_middle:false,bytes:full.length,digest:hash(full),range:middle});
    return {bytes:o.bytes,preview_visible:o.preview_middle,range_visible:o.range===middle};
  },
  isolation(o) {
    refs(o.atlas,note('backend note alpha'),exchange('backend history alpha'));
    refs(o.copy,note('backend note beta'),exchange('backend history beta'));
  },
  reverted(o) {
    assert.equal(o.changed,'experimental'); assert.equal(o.undone,true); assert.equal(o.current,'stable');
    refs(o.history,exchange('mode experimental'));
    return {historical_value:o.changed,workspace_value:o.current};
  },
  interrupted(o) {
    assert.equal(o.status,'interrupted'); assert.equal(o.paired,true);
    assert.equal(o.pending,false); assert.equal(o.second_open_same,true);
    const call = call_id => ({type:'function_call',name:'bash',call_id,arguments:'{"command":"example"}'});
    const output = (call_id,output) => ({type:'function_call_output',call_id,output});
    assert.deepEqual(o.items,[{type:'message',role:'user',content:[{type:'input_text',text:'Finish parser'}]},
      call('edit'),call('test'),output('edit','patch written'),
      output('test','[interrupted before a result was saved, effects unknown. Inspect state before retrying.]')]);
  }
};

// One plausible wrong observation per case. A grader that ignores a case must fail CI.
const breakCase = {
  compiler:o=>{o.find(r=>r.newer===8 && r.offset===4096).recall.visible=false;},
  config:o=>{o.after=o.before;},
  decisions:o=>{o.search[0].exchange=o.search[1].exchange;},
  debugging:o=>{o.after_delete=o.combined;},
  release:o=>{[o.task,o.reply]=[o.reply,o.task];},
  missing:o=>{o.absent=o.present;},
  build_log:o=>{o.range='';},
  isolation:o=>{o.atlas.rows.push(...o.copy.rows);},
  reverted:o=>{o.current=o.changed;},
  interrupted:o=>{o.items.at(-1).output='tests passed';}
};
function grade({suite,observations}) {
  assert.equal(suite,'memory-v1');
  assert.deepEqual(Object.keys(observations).sort(),Object.keys(graders).sort());
  const cases = {};
  for (const [id,verify] of Object.entries(graders)) {
    const sample = observations[id];
    try {
      const metrics = verify(sample);
      const wrong = structuredClone(sample);
      breakCase[id](wrong);
      assert.throws(()=>verify(wrong),assert.AssertionError,'negative control accepted');
      cases[id] = {passed:true,negative_rejected:true,...metrics};
    } catch (error) {
      cases[id] = {passed:false,error:error.message.slice(0,512)};
    }
  }
  const passed = Object.values(cases).filter(r=>r.passed).length;
  return {suite,mode:'offline-host',passed,total:Object.keys(cases).length,model_accuracy:null,cases};
}

const args = process.argv.slice(2);
const regrade = args[0]==='--grade';
if (regrade) args.shift();
const destination = args.length===3 && args[1]==='--out' ? args.pop() : null;
if (destination) args.pop();
assert.equal(args.length,1,'node tests/memory.mjs [--grade FILE.json | PATH_TO_fh_memory_probe.exe] [--out NEW.json]');
const file = path.resolve(args[0]);
const data = JSON.parse(regrade ? fs.readFileSync(file,'utf8') :
  execFileSync(file,[],{encoding:'utf8',timeout:60000,windowsHide:true}));
const result = grade(data);
const probe_sha256 = regrade ? data.probe_sha256 : hash(fs.readFileSync(file));
const summary = {...result,probe_sha256,grader_sha256:hash(fs.readFileSync(new URL(import.meta.url)))};
if (destination) fs.writeFileSync(destination,JSON.stringify({...summary,observations:data.observations},null,2)+'\n',{flag:'wx'});
console.log(JSON.stringify(summary,null,2));
if (result.passed !== result.total) process.exitCode = 1;
