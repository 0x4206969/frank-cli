// Separate capacity experiment: repeat the memory-v2 questions, adding only
// fixed-width dummy references. No new gold labels or changes to the frozen suite.
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import path from 'node:path';
import {tasks} from '../tests/memory-v2-tasks.mjs';

const [parent,current] = process.argv.slice(2).map(p=>path.resolve(p,'fh_memory_v2_probe.exe'));
const profiles = ['parent','default','git'];
const results = [];
for (const profile of profiles) {
    const inputs = tasks.map(({id,need,conflicts,group,notes=[],...setup})=>{
        if (profile==='parent') return {...setup,notes};
        const workspace = {before:'a'.repeat(32),after:'b'.repeat(32),changed_files:1};
        if (profile==='git') workspace.commit = 'c'.repeat(40);
        const sessions = setup.sessions.map(session=>session.map(r=>({...r,workspace})));
        return {...setup,sessions,notes};
    });
    const rows = JSON.parse(execFileSync(profile==='parent'?parent:current,[],{
        input:JSON.stringify(inputs),encoding:'utf8',timeout:75000,maxBuffer:4<<20}));
    assert.equal(rows.length,tasks.length);
    let totalBytes=0, complete=0, records=0, maxBytes=0;
    const cases = rows.map(({pool,arms:{A}},i)=>{
        const t = tasks[i];
        assert.ok(A.bytes<=2400);
        totalBytes+=A.bytes; maxBytes=Math.max(maxBytes,A.bytes);
        const keys = A.rows.map(r=>{
            if (r.id) return `n.${Number(r.id)}`;
            const hit = pool.find(p=>p.session===r.session && p.exchange===r.exchange && p.snippet===r.snippet);
            assert.ok(hit);
            assert.deepEqual(r.workspace,inputs[i].sessions[Number(r.session)-1][r.exchange-1].workspace);
            return `${Number(r.session)}.${r.exchange}.${hit.source==='user'?'u':'a'}`;
        });
        if (t.need.length && t.need.every(k=>keys.includes(k))) complete++;
        records+=t.need.filter(k=>keys.includes(k)).length;
        return keys;
    });
    const changed = results.length ? tasks.filter((_,i)=>JSON.stringify(results[0][i])!==JSON.stringify(cases[i])).map(t=>t.id) : [];
    results.push(cases);
    console.log(JSON.stringify({profile,totalBytes,maxBytes,complete,records,changed}));
}
