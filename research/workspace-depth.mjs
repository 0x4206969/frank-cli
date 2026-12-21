// Isolate the cost of a long workspace index, not a growing source tree.
// Seed only a disposable home, using a real initial checkpoint and shared objects.
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {performance} from 'node:perf_hooks';

const probe = path.resolve(process.argv[2],'fh_workspace_probe.exe');
const root = fs.mkdtempSync(path.join(os.tmpdir(),'fh-depth-'));
const cwd = path.join(root,'repo'), home = path.join(root,'private');
const env = {...process.env,FHWIN_HOME:home};
for (const k of Object.keys(env)) if (/^(GIT_|OPENAI_|FREEHAND_|FHWIN_HISTORY)/i.test(k)) delete env[k];
function save() {
    const start = performance.now();
    const p = spawnSync(probe,[],{cwd,env,input:'/snapshot\n',timeout:30000,encoding:'utf8',windowsHide:true});
    const elapsed = performance.now()-start;
    assert.equal(p.status,0,p.stderr); assert.match(p.stderr,/Saved workspace:/);
    return elapsed;
}
try {
    fs.mkdirSync(cwd);
    for (let i=0;i<32;i++) fs.writeFileSync(path.join(cwd,`unit${i}.cpp`),`// unit ${i}`.padEnd(4095,'x')+'\n');
    save();
    const dir = path.join(home,'workspaces');
    const [key] = fs.readdirSync(dir);
    const index = path.join(dir,key,'index.json');
    const base = JSON.parse(fs.readFileSync(index,'utf8'));
    const [point] = base.points;
    assert.equal(point.files,32);
    const cases = [1,100,1000,10000].map(count=>{
        const points = Array.from({length:count},(_,i)=>({...point,id:i.toString(16).padStart(32,'0'),time_ms:point.time_ms-count+i}));
        return {count,bytes:Buffer.from(JSON.stringify({...base,points})),samples:[]};
    });
    if (process.argv[3]==='--index-model') await compareIndexes(cases,point);
    else {
        for (let round=0;round<9;round++) {
            for (const {count,bytes,samples} of cases) {
                fs.writeFileSync(index,bytes);
                const elapsed = save();
                if (round>0) samples.push(elapsed);
                const actual = JSON.parse(fs.readFileSync(index,'utf8')).points;
                assert.equal(actual.length,count+1);
                assert.equal(actual.at(-1).tree,point.tree);
            }
            cases.push(cases.shift());
        }
        for (const {count,bytes,samples} of cases.sort((a,b)=>a.count-b.count)) {
            const sorted = [...samples].sort((a,b)=>a-b);
            console.log(JSON.stringify({count,index_bytes:bytes.length,median_ms:(sorted[3]+sorted[4])/2,samples}));
        }
    }
} finally { fs.rmSync(root,{recursive:true,force:true,maxRetries:5}); }

// A cost model, not an alternative implementation of recovery. Same checkpoint
// bodies, metadata only, no tree scan. Keep the two durable writes comparable.
async function compareIndexes(cases,point) {
    const {DatabaseSync} = await import('node:sqlite');
    const mode = process.argv[4] ?? 'DELETE';
    assert.ok(['DELETE','WAL'].includes(mode));
    const make = i=>({...point,id:`a${String(i).padStart(31,'0')}`});
    const file = path.join(root,'model.json');
    for (const c of cases) {
        c.db = new DatabaseSync(path.join(root,`${c.count}.sqlite`));
        assert.equal(c.db.prepare(`PRAGMA journal_mode=${mode}`).get().journal_mode,mode.toLowerCase());
        c.db.exec(`PRAGMA synchronous=FULL;
            CREATE TABLE points(seq INTEGER PRIMARY KEY,id TEXT UNIQUE,body TEXT NOT NULL);
            BEGIN IMMEDIATE`);
        c.add = c.db.prepare('INSERT INTO points(id,body) VALUES(?,?)');
        for (const p of JSON.parse(c.bytes).points) c.add.run(p.id,JSON.stringify(p));
        c.db.exec('COMMIT');
        if (mode==='WAL') c.db.exec('PRAGMA wal_checkpoint(TRUNCATE)');
        c.last = c.db.prepare('SELECT body FROM points ORDER BY seq DESC LIMIT 1');
        c.jsonTimes=[]; c.dbTimes=[];
    }
    function measure(f) { const start = performance.now(); f(); return performance.now()-start; }
    for (let i=0;i<17;i++) {
        for (const c of cases) {
            const next = make(i);
            const json = ()=>{
                fs.writeFileSync(file,c.bytes);
                const elapsed = measure(()=>{
                    const data=JSON.parse(fs.readFileSync(file));
                    assert.equal(data.points.at(-1).tree,point.tree);
                    data.points.push(next);
                    fs.writeFileSync(file+'.new',JSON.stringify(data),{flush:true});
                    fs.renameSync(file+'.new',file);
                });
                assert.equal(JSON.parse(fs.readFileSync(file)).points.at(-1).id,next.id);
                if (i) c.jsonTimes.push(elapsed);
            };
            const sql = ()=>{
                const elapsed = measure(()=>{
                    c.db.exec('BEGIN IMMEDIATE');
                    assert.equal(JSON.parse(c.last.get().body).tree,point.tree);
                    c.add.run(next.id,JSON.stringify(next));
                    c.db.exec('COMMIT');
                });
                assert.equal(JSON.parse(c.last.get().body).id,next.id);
                if (i) c.dbTimes.push(elapsed);
            };
            if (i%2) { sql(); json(); } else { json(); sql(); }
        }
        cases.push(cases.shift());
    }
    const median = v=>{v.sort((a,b)=>a-b);return (v[7]+v[8])/2;};
    for (const c of cases.sort((a,b)=>a.count-b.count)) {
        c.db.close();
        console.log(JSON.stringify({mode,prior:c.count,json_ms:median(c.jsonTimes),sqlite_ms:median(c.dbTimes)}));
    }
}
