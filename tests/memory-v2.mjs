// Independent offline replay: the probe sees the setup, not the expected answers.
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import fs from 'node:fs';
import path from 'node:path';
import {tasks} from './memory-v2-tasks.mjs';

const hash = data => createHash('sha256').update(data).digest('hex');
const fileHash = file => hash(fs.readFileSync(new URL(file,import.meta.url)));
const frozen = {
  tasks:fileHash('memory-v2-tasks.mjs'), plan:fileHash('../research/memory-v2-plan.md')
};
assert.deepEqual(frozen,{
  tasks:'4cf3201b6fde6051a757c24e8d0e3f74e1fdef7d812391c72f5d02ea114d40c6',
  plan:'611c5197e69bd8b281ca3d8bf158bd089a6ff1a68f6ecb673451f75e94d6be8e'
},'memory-v2 is frozen; version any changed protocol or fixtures separately');
const suite = 'memory-v2';
const arms = ['A','B','C','D','E'];
const label = (n,width=32) => String(n).padStart(width,'0');
const keys = (value,expected) => assert.deepEqual(Object.keys(value).sort(),[...expected].sort());
const idOf = row => 'id' in row ? `n.${Number(row.id)}` :
  `${Number(row.session)}.${row.exchange}.${row.source==='user'?'u':'a'}`;
const bare = ({source,time_ms,match_type,...row}) => row;
const wireBytes = row => Buffer.byteLength(JSON.stringify(row))+1;
function pack(candidates) {
  const rows = [];
  let bytes = 0;
  for (const row of candidates) {
    const cost = wireBytes(row);
    if (cost+bytes <= 2400) { rows.push(row); bytes += cost; }
  }
  return {bytes,rows};
}

// The frozen texts use whole words, not general FTS syntax. Derive acceptable
// highlighted columns and timestamps from the fixture, never from policy output.
function eligible(t) {
  const terms = t.query.split(' ');
  const exchanges = new Map();
  for (const [i,session] of t.sessions.entries()) {
    if ([t.remove,t.other,t.exclude].includes(i+1)) continue;
    for (const [j,record] of session.entries()) {
      const matches = [];
      for (const [field,source] of [['task','user'],['reply','assistant']]) {
        const snippet = record[field].split(' ').map(w=>terms.includes(w)?`[${w}]`:w).join(' ');
        if (snippet!==record[field]) matches.push({session:label(i+1),exchange:j+1,snippet,source,
          time_ms:1700000000000+(i+1)*1000+j+1,match_type:'term'});
      }
      if (matches.length) exchanges.set(`${i+1}.${j+1}`,matches);
    }
  }
  const notes = [];
  for (const [i,n] of (t.notes??[]).entries()) {
    if (n.forget) continue;
    const text = n.edit??n.text, pinned = n.pin??false;
    const count = terms.filter(term=>text.split(' ').includes(term)).length;
    if (count || pinned) notes.push({score:count+(pinned?100:0),row:{id:label(i+1,12),text,pinned,
      source:'note',time_ms:null,match_type:pinned?(count?'pin+term':'pin'):'term'}});
  }
  const top = notes.sort((a,b)=>b.score-a.score).slice(0,4).map(n=>n.row);
  // All alternatives reuse only notes actually admitted by the control.
  const admitted = pack(top.map(bare)).rows.map(r=>top.find(n=>n.id===r.id));
  return {exchanges,admitted};
}

function replay(arm,query,pool,notes) {
  const terms = query.split(' ');
  const preferred = terms.includes('assistant')?'assistant':'user';
  const reverse = arm==='E' && (terms.includes('first') || terms.includes('original'));
  const timeline = [...pool].sort((a,b)=>reverse?a.time_ms-b.time_ms:b.time_ms-a.time_ms);
  const score = row => {
    const rank = pool.indexOf(row), age = timeline.indexOf(row), penalty = Number(row.source!==preferred);
    if (arm==='B') return rank+2*age;
    if (arm==='C') return penalty;
    if (arm==='E') return rank+age+2*penalty;
    return rank;
  };
  const sorted = [...pool].sort((a,b)=>score(a)-score(b)); // stable, so ties retain FTS order
  const first = sorted.filter(r=>sorted.find(x=>x.session===r.session)===r);
  const chosen = arm==='D'?sorted:arm==='E'?[...first,...sorted.filter(r=>!first.includes(r))]:first;
  const targets = [...notes,...chosen.slice(0,3)];
  const attributed = arm==='C'||arm==='E';
  const expected = pack(attributed?targets:targets.map(bare));
  // Join identities only after accounting for non-fitting references.
  const evidence = expected.rows.map(r=>targets.find(x=>'id' in r ? r.id===x.id :
    r.session===x.session && r.exchange===x.exchange));
  return {expected,evidence};
}

function verify(t,o) {
  keys(o,['pool','arms',...(t.remove?['before_delete']:[]),...(t.undo?['disk']:[])]);
  keys(o.arms,arms);
  if (t.undo) assert.deepEqual(o.disk,{current:t.undo.before,changed:t.undo.after,undone:true});
  if (t.remove) {
    const prior = eligible({...t,remove:null});
    assert.deepEqual(o.before_delete,pack([...prior.exchanges.values()].map(([row])=>bare(row))));
  }
  const {exchanges,admitted} = eligible(t);
  assert.ok(Array.isArray(o.pool));
  assert.equal(o.pool.length,Math.min(30,exchanges.size));
  for (const hit of o.pool) {
    const key = `${Number(hit.session)}.${hit.exchange}`;
    const matches = exchanges.get(key);
    assert.ok(matches,`invalid, duplicate or out-of-scope exchange ${key}`);
    assert.deepEqual(hit,matches.find(m=>m.source===hit.source));
    exchanges.delete(key);
  }
  const metrics = {};
  for (const arm of arms) {
    const {expected,evidence} = replay(arm,t.query,o.pool,admitted);
    const actual = o.arms[arm];
    assert.deepEqual(actual,expected,`${t.id} arm ${arm} failed independent replay`);
    const ids = evidence.map(idOf);
    const identified = ids.filter((id,i)=>id.startsWith('n.')||actual.rows[i].source!==undefined);
    const count = t.need.filter(id=>ids.includes(id)).length;
    const complete = t.need.length>0 && count===t.need.length;
    const conflict = ids.some(id=>t.conflicts.includes(id));
    metrics[arm] = {ids,bytes:actual.bytes,recovered:count,complete,
      attributed:complete && t.need.every(id=>identified.includes(id)),first:t.need.includes(ids[0]),
      conflict,conflict_without_complete:conflict&&!complete,
      missing_nonempty:!t.need.length && ids.length>0,
      missing_term:!t.need.length && evidence.some(row=>row.match_type!=='pin')};
  }
  return metrics;
}

function grade(report) {
  keys(report,['suite','frozen','probe_sha256','grader_sha256','observations']);
  assert.equal(report.suite,suite);
  assert.deepEqual(report.frozen,frozen);
  for (const k of ['probe_sha256','grader_sha256']) assert.match(report[k],/^[a-f0-9]{64}$/);
  keys(report.observations,tasks.map(t=>t.id));
  const cases = {};
  let rejected = 0;
  for (const t of tasks) {
    const o = report.observations[t.id];
    cases[t.id] = verify(t,o);
    // Reject a damaged copy of each arm even when the expected return is empty.
    for (const arm of arms) {
      const bad = structuredClone(o);
      const rows = bad.arms[arm].rows;
      if (!rows.length) rows.push({text:'invented'});
      else if (arm==='C') rows[0].source = 'wrong';
      else if (arm==='E') rows[0].match_type = 'wrong';
      else if (arm==='B') bad.arms[arm].bytes++;
      else if (arm==='D') rows.push(rows[0]);
      else rows.pop();
      assert.throws(()=>verify(t,bad),assert.AssertionError);
      rejected++;
    }
    if (o.pool.length) {
      const bad = structuredClone(o);
      bad.pool[0].time_ms++;
      assert.throws(()=>verify(t,bad),assert.AssertionError);
      rejected++;
    }
  }
  const totals = {};
  for (const arm of arms) {
    const rows = Object.values(cases).map(result=>result[arm]);
    const sum = key => rows.reduce((acc,r)=>acc+Number(r[key]),0);
    totals[arm] = Object.fromEntries(Object.keys(rows[0]).filter(k=>k!=='ids').map(k=>[k,sum(k)]));
  }
  return {suite,questions:tasks.length,answerable:tasks.filter(t=>t.need.length).length,
    required:tasks.flatMap(t=>t.need).length,model_accuracy:null,rejected,totals,cases};
}

function run(probe) {
  const inputs = tasks.map(({id,need,conflicts,group,notes=[],...setup})=>({...setup,notes}));
  const probe_sha256 = hash(fs.readFileSync(probe));
  const results = JSON.parse(execFileSync(probe,[],{input:JSON.stringify(inputs),encoding:'utf8',
    maxBuffer:4*1024*1024,timeout:75000}));
  assert.equal(results.length,tasks.length);
  return {suite,frozen,probe_sha256,grader_sha256:fileHash('memory-v2.mjs'),
    observations:Object.fromEntries(tasks.map(({id},i)=>[id,results[i]]))};
}
const args = process.argv.slice(2);
const saved = args[0]==='--grade';
if (!(saved?args.length===2:args.length===1 || (args.length===3&&args[1]==='--out')))
  throw Error('Usage: node tests/memory-v2.mjs PROBE [--out NEW.json] | --grade SAVED.json');
const report = saved?JSON.parse(fs.readFileSync(args[1],'utf8')):run(path.resolve(args[0]));
const summary = grade(report);
if (!saved && args[2]) fs.writeFileSync(args[2],JSON.stringify(report,null,2)+'\n',{flag:'wx'});
console.log(JSON.stringify(summary,null,2));
