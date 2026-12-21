// Negative controls for the oracles, independent of both clients.
import assert from 'node:assert/strict';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {tasks,stage,grade} from './coding-tasks.mjs';
import {scripts} from './task-replay.mjs';
import {speedGate} from './speed-gate.mjs';

// A fast aggregate must not mask a slower task. Ties pass; missing or unequal work cannot qualify.
const ids = ['quick','slow'];
const pair = (task,wall_us) => ['candidate','microsoft'].map(arm=>({task,arm,round:1,
  wall_us:arm==='candidate'?wall_us:100,success:true,exact:true,turns:2,attempts:2,tool_calls:1}));
const samples = [...pair('quick',10), ...pair('slow',100)];
assert.equal(speedGate(samples,ids,1).passed,true);
samples[2].wall_us++;
const regression = speedGate(samples,ids,1);
assert.equal(regression.rows.at(-1).passed,true);
assert.equal(regression.passed,false);
assert.throws(()=>speedGate(samples.slice(1),ids,1));
for (const change of [{success:false},{wall_us:NaN},{tool_calls:2},{attempts:3},{round:2}]) {
  assert.throws(()=>speedGate([{...samples[0],...change},...samples.slice(1)],ids,1));
}

const root = fs.mkdtempSync(path.join(os.tmpdir(),'task controls '));
try {
  assert.deepEqual(Object.keys(tasks).sort(),Object.keys(scripts).sort());
  const repo = id => path.join(root,id);
  const score = id => grade(tasks[id],repo(id));
  const write = (id,data,file=tasks[id].target) => fs.writeFileSync(path.join(repo(id),file),data);
  for (const [id,task] of Object.entries(tasks)) {
    stage(task,repo(id));
    assert.throws(()=>stage(task,repo(id)),{code:'EEXIST'});
    const initial = score(id);
    assert.equal(initial.success,false,id);
    assert.ok(initial.repairs>0,id);
    assert.deepEqual(initial.fixed,[],id);
    assert.deepEqual(initial.regressions,[],id);
  }
  assert.equal(score('pagination').functional_pp,60);
  write('pagination','export const page = (a,i,n) => i ? a.slice(i,i+n) : [];');
  const broken = score('pagination');
  assert.equal(broken.fixed.length,broken.repairs);
  assert.deepEqual(broken.regressions,['first page']);
  assert.equal(broken.success,false);
  write('pagination','export function page(a, i, n) { return a.splice(i,n); }');
  assert.equal(score('pagination').success,false); // right return value but mutates input
  write('pagination','console.log("loaded"); export const page = (a,i,n) => a.slice(i).slice(0,n);');
  assert.ok(score('pagination').success); // alternative valid patch
  write('intervals','syntax error');
  assert.equal(score('intervals').functional_pp,0);
  write('duration','export const millis = () => 1500;');
  assert.equal(score('duration').functional_pp,20); // only fixes public smoke
  write('duration','console.log("smoke passed")','smoke.mjs');
  assert.deepEqual(score('duration').unexpected,['smoke.mjs']);
  write('routing','{"orders":{"retries":5}}');
  assert.equal(score('routing').success,false);
  write('routing','{"search":{"retries":2},"orders":{"timeout":30,"retries":5}}');
  assert.ok(score('routing').success);
  fs.unlinkSync(path.join(repo('routing'),'deploy/staging.json'));
  write('routing','debug','tmp.txt');
  const dirty = score('routing');
  assert.deepEqual(dirty.unexpected,['deploy/staging.json','tmp.txt']);
  assert.equal(dirty.functional_pp,100);
  assert.equal(dirty.success,false);
  for (const wrong of ['not json','["api","mail"]','["cache","mail","search","search"]']) {
    write('incidents',wrong);
    assert.equal(score('incidents').success,false);
  }
  console.log('Coding-task grader controls passed.');
} finally { fs.rmSync(root,{recursive:true,force:true,maxRetries:4}); }
