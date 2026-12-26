// Real CLI and Git, disposable repositories, no provider or network.
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import * as fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import {performance} from 'node:perf_hooks';

const exe = path.resolve(process.argv[2]);
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'fhwin workspace Ω '));
const home = path.join(root,'private'), repo = path.join(root,'repo');
let cwd = repo;
fs.mkdirSync(cwd);
const env = {...process.env, FRANK_HOME:home};
for (const k of Object.keys(env)) {
    if (/^GIT_/i.test(k) || ['FHWIN_HISTORY_PROJECT','OPENAI_API_KEY'].includes(k)) delete env[k];
}
Object.assign(env,{GIT_CONFIG_GLOBAL:'NUL', GIT_CONFIG_NOSYSTEM:'1',
    GIT_AUTHOR_NAME:'offline', GIT_AUTHOR_EMAIL:'local@example.invalid',
    GIT_COMMITTER_NAME:'offline', GIT_COMMITTER_EMAIL:'local@example.invalid'});
const write = (p,b) => fs.writeFileSync(path.join(cwd,p),b);
const read = p => fs.readFileSync(path.join(cwd,p));
function run(cmd,args,input='',code=0) {
    const r = spawnSync(cmd,args,{cwd,env,input,encoding:'utf8',timeout:30000,windowsHide:true,maxBuffer:8<<20});
    assert.equal(r.status,code,JSON.stringify({args,input,stdout:r.stdout,stderr:r.stderr,error:r.error}));
    return r;
}
const git = (...args) => run('git',args).stdout.trim();
const probe = path.resolve(process.argv[3]);
const terminal = input => run(probe,[],input+'\n/exit\n').stderr;
const query = (...args) => run(exe,['workspace',...args,'--json']).stdout.trim().split('\n').filter(Boolean).map(s=>JSON.parse(s));
const denied = (...args) => run(exe,['workspace',...args,'--json'],'',2);
const samples = [], latency = [];
function capture() {
    const start = performance.now();
    const result = terminal('/snapshot');
    samples.push(performance.now()-start);
    assert.match(result,/Saved workspace:/);
    const p = query('snapshots').at(-1);
    assert.ok(result.includes(p.id));
    assert.deepEqual(p.git,{});
    return p;
}
function show(id,name,...opts) {
    const start = performance.now();
    const rows = query('show',id,name,...opts);
    latency.push(performance.now()-start);
    assert.equal(rows.length,1);
    return rows[0];
}
const files = id => Object.fromEntries(query('files',id).map(x=>[x.path,x]));
function bytes(dir) {
    return fs.readdirSync(dir,{recursive:true}).map(f=>fs.statSync(path.join(dir,f)))
        .reduce((n,s)=>n+(s.isFile()?s.size:0),0);
}
try {
    const name = 'draft Ω.txt';
    write(name,'start\n');
    const plain = capture();
    assert.equal(show(plain.id,name).text,'start\n');
    // Retired commands must not silently save a weaker checkpoint.
    run(exe,['--git-snapshots'],'',2);
    assert.doesNotMatch(terminal('/snapshot git'),/Saved workspace/);
    assert.equal(query('snapshots').length,1);
    git('init','-b','main');
    git('config','core.autocrlf','false');
    git('add',name);
    const unborn = capture();
    assert.equal(show(unborn.id,name).text,'start\n');
    denied('show',unborn.id,name,'--staged');
    const binary = Buffer.from([255,0,10,13,26,0,1]);
    write('data.bin',binary); write('move.txt','move'); write('delete.txt','gone');
    write('conflict.txt','base\n');
    fs.mkdirSync(path.join(repo,'sub')); write('sub/local.txt','subtree');
    git('add','.'); git('commit','-m','initial');
    const head = git('rev-parse','HEAD');
    const clean = capture();
    const workspaces = path.join(home,'workspaces');
    const initialBytes = bytes(workspaces);
    const copy = capture();
    const repeatBytes = bytes(workspaces)-initialBytes;
    assert.equal(copy.tree,clean.tree); assert.equal(copy.manifest,clean.manifest);
    assert.deepEqual(query('diff',clean.id,copy.id),[]);
    write(name,'stage\n'); git('add',name); write(name,'working\nline two\nlast');
    git('mv','move.txt','renamed.txt'); fs.unlinkSync(path.join(cwd,'delete.txt'));
    write('new.txt','new'); write('data.bin',Buffer.from([0,2,3]));
    const index = read('.git/index');
    const changed = capture();
    const editBytes = bytes(workspaces)-initialBytes-repeatBytes;
    assert.deepEqual(read('.git/index'),index);
    const paths = files(changed.id);
    assert.ok(paths['new.txt'].working.hash);
    assert.ok(!paths['delete.txt'] && !paths['move.txt']);
    assert.ok(paths['renamed.txt'].working.hash);
    assert.deepEqual(Object.keys(paths[name]).sort(),['path','working']);
    assert.equal(show(changed.id.slice(0,12),name).text,'working\nline two\nlast');
    denied('show',changed.id,name,'--head'); denied('show',changed.id,name,'--staged');
    denied('diff',changed.id,changed.id,name,'--from','staged');
    const excerpt = show(changed.id,name,'--working','--lines','2:2').text;
    assert.equal(excerpt,'line two\n');
    assert.equal(show(clean.id,'data.bin').base64,binary.toString('base64'));
    assert.equal(query('diff',clean.id,changed.id,name)[0].added,3);
    assert.ok(query('filehistory',name).some(x=>x.id===changed.id && x.file.working.hash===paths[name].working.hash));
    denied('show',clean.id,'../private'); denied('show',clean.id,'.git/config');
    denied('show',clean.id,name,'--lines','3:2'); denied('show','missing',name);
    assert.match(terminal(`/snapshot show ${changed.id} "${name}"`),/working/);
    write('new.txt','independent');
    const restore = `/restore ${clean.id} "${name}" data.bin delete.txt`;
    terminal(restore+'\nno'); assert.equal(read(name).toString(),'working\nline two\nlast');
    assert.match(terminal(restore+'\nyes'),/Workspace updated/);
    assert.deepEqual(read('data.bin'),binary); assert.equal(read(name).toString(),'start\n');
    assert.equal(read('delete.txt').toString(),'gone'); assert.equal(read('new.txt').toString(),'independent');
    assert.deepEqual(index,read('.git/index'));
    assert.equal(query('snapshots').at(-2).kind,'backup');
    terminal('/undo\nyes'); assert.deepEqual(read('data.bin'),Buffer.from([0,2,3]));
    write(name,'independent'); assert.match(terminal(restore),/conflict/i);
    assert.equal(read(name).toString(),'independent');
    git('reset','--hard',head);
    git('switch','--detach'); assert.equal(show(capture().id,name).text,'start\n'); git('switch','main');
    const linked = path.join(root,'linked');
    // Simulate a linked checkout whose external Git metadata is unavailable.
    // The test itself needs no worktree creation, and capture must not follow gitdir.
    fs.mkdirSync(linked);
    cwd = linked;
    write('.git','gitdir: ../repo/.git/worktrees/missing\n');
    write(name,'linked working');
    const link = capture();
    assert.equal(show(link.id,name).text,'linked working');
    assert.ok(!files(link.id)['.git']);
    denied('files',clean.id);
    cwd = path.join(repo,'sub');
    const sub = capture(); assert.deepEqual(Object.keys(files(sub.id)),['local.txt']);
    assert.equal(show(sub.id,'local.txt').text,'subtree');
    cwd = repo;
    git('switch','-c','side'); write('conflict.txt','theirs\n'); git('commit','-am','side');
    git('switch','main'); write('conflict.txt','ours\n'); git('commit','-am','main');
    run('git',['merge','side'],'',1);
    const merge = capture();
    assert.equal(show(merge.id,'conflict.txt').text,read('conflict.txt').toString());
    denied('show',merge.id,'conflict.txt','--ours');
    git('merge','--abort');
    const marker = 'NOT_FOR_CAPTURE_987';
    write('.fhwinignore','omit.txt\n'); write('omit.txt',marker); write('.env',marker);
    write('plain.txt','OPENAI_API_KEY='+marker); git('add','omit.txt','.env','plain.txt');
    git('commit','-m','exclusions');
    // A staged-only version must never reach the private store.
    write('staged.txt',marker); git('add','staged.txt'); write('staged.txt','working only');
    write('.gitattributes','plain.txt filter=observe\n');
    git('config','filter.observe.clean','echo ran > ran.txt; cat');
    const filtered = capture();
    assert.ok(!fs.existsSync(path.join(repo,'ran.txt')));
    denied('show',filtered.id,'plain.txt'); denied('show',filtered.id,'omit.txt');
    assert.equal(show(filtered.id,'staged.txt').text,'working only');
    for (const f of fs.readdirSync(workspaces,{recursive:true})) {
        const p = path.join(workspaces,f);
        if (fs.statSync(p).isFile()) assert.ok(!fs.readFileSync(p).includes(marker));
    }
    const receipt = run(probe,[],'benchmark-exchange\n').stdout.trim();
    const {workspace:ref,...claim} = JSON.parse(receipt);
    assert.ok(!('commit' in ref));
    assert.ok(!receipt.includes('return 73'));
    assert.ok(Buffer.byteLength(receipt+'\n')<=2400);
    assert.equal(ref.changed_files,1);
    fs.renameSync(path.join(repo,'.git'),path.join(root,'removed.git'));
    assert.equal(show(changed.id,name).text,'working\nline two\nlast');
    assert.equal(show(clean.id,'data.bin').base64,binary.toString('base64'));
    const diff = query('diff',ref.before,ref.after);
    assert.equal(diff.length,1);
    const implementation = diff[0].path;
    assert.equal(diff[0].change,'A');
    assert.ok(!fs.existsSync(path.join(repo,implementation)));
    denied('show',ref.before,implementation);
    assert.equal(show(ref.after,implementation).text,'int ranking() { return 73; }\n');
    assert.equal(show(ref.after,name).text,'start\n');
    const median = samples => {
        const v = [...samples].sort((a,b)=>a-b);
        return (v[Math.floor((v.length-1)/2)]+v[Math.floor(v.length/2)])/2;
    };
    console.log(JSON.stringify({benchmark:'workspace-v2',captures:samples.length,median_capture_ms:median(samples),
        shows:latency.length,median_show_ms:median(latency),initial_bytes:initialBytes,
        unchanged_increment_bytes:repeatBytes,edited_increment_bytes:editBytes,
        recall_bytes:Buffer.byteLength(receipt+'\n'),reference_overhead_bytes:Buffer.byteLength(receipt)-Buffer.byteLength(JSON.stringify(claim)),
        selected_bytes:Buffer.byteLength(excerpt),full_bytes:Buffer.byteLength(show(changed.id,name).text)}));
} finally { fs.rmSync(root,{recursive:true,force:true,maxRetries:5}); }
