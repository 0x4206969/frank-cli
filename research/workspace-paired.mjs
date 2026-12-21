// Offline, serial Windows A/B study. Inputs: two trusted Release test directories.
import assert from 'node:assert/strict';
import {spawn, spawnSync} from 'node:child_process';
import {once} from 'node:events';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import {performance} from 'node:perf_hooks';

if (process.argv[2]==='--summary') {
    const text = fs.readFileSync(process.argv[3],'utf8').replace(/^\uFEFF/,'');
    summarize(text.trim().split('\n').map(s=>JSON.parse(s)));
    process.exit(0);
}
const parent = path.resolve(process.argv[2]), current = path.resolve(process.argv[3]);
const root = fs.mkdtempSync(path.join(os.tmpdir(),'fh-paired-'));
const env = {...process.env};
for (const k of Object.keys(env)) if (/^(GIT_|FHWIN_|OPENAI_|FREEHAND_)/i.test(k)) delete env[k];
Object.assign(env,{GIT_CONFIG_GLOBAL:'NUL',GIT_CONFIG_NOSYSTEM:'1',GIT_AUTHOR_NAME:'offline',
    GIT_AUTHOR_EMAIL:'local@example.invalid',GIT_COMMITTER_NAME:'offline',GIT_COMMITTER_EMAIL:'local@example.invalid'});
const exe = dir => path.join(dir,'fhwin.exe');
const emit = row => console.log(JSON.stringify(row));
const lines = text => text.trim().split('\n').filter(Boolean).map(s=>JSON.parse(s));
function run(lab,cmd,args,input='') {
    const r = spawnSync(cmd,args,{...lab.options,input,encoding:'utf8',timeout:60000,maxBuffer:16<<20});
    assert.equal(r.status,0,JSON.stringify({cmd,args,error:r.error,stdout:r.stdout?.slice(0,400),stderr:r.stderr}));
    return r.stdout;
}
function labFor(arm,size) {
    const id = `${arm}-${size}`, cwd = path.join(root,id), home = cwd+'-home';
    fs.mkdirSync(cwd);
    const options = {cwd,env:{...env,FHWIN_HOME:home},windowsHide:true};
    const bin = arm==='parent' ? parent : current;
    return {options,home,cwd,arm,bin,size};
}
const policy = n => `int policy() { return ${n}; }\n`;
const name = 'policy.cpp';
function seed(lab) {
    const write = (p,b) => fs.writeFileSync(path.join(lab.cwd,p),b);
    const git = (...args) => run(lab,'git',args);
    git('init','-b','main'); git('config','core.autocrlf','false');
    for (let i=1;i<lab.size;i++) write(`module${i}.cpp`, `// module ${i}`.padEnd(4095,'x')+'\n');
    write(name,policy(1)); git('add','.'); git('commit','-m','seed');
    write(name,policy(2)); git('add',name); write(name,policy(3));
    lab.head = git('rev-parse','HEAD').trim();
}
function bytes(dir) {
    return fs.readdirSync(dir,{recursive:true}).map(f=>fs.statSync(path.join(dir,f)))
        .reduce((n,s)=>n+(s.isFile()?s.size:0),0);
}
// One fixed Bash action followed by a deliberately incomplete claim. No API key.
let queue=[];
const service = http.createServer(async (req,res)=>{
    req.resume(); await once(req,'end');
    assert.equal(req.url,'/v1/responses'); assert.equal(req.headers.authorization,undefined);
    const item = queue.shift(); assert.ok(item);
    const usage = {input_tokens:100,output_tokens:10,input_tokens_details:{cached_tokens:0}};
    const frames = [{type:'response.output_item.done',item,output_index:0},
        {type:'response.completed',response:{status:'completed',usage}}];
    if (item.type==='message') frames.unshift({type:'response.output_text.delta',delta:item.content[0].text});
    res.writeHead(200,{'Content-Type':'text/event-stream'});
    res.end(frames.map(f=>'data: '+JSON.stringify(f)+'\r\n\r\n').join(''));
});
const tag = i => `variant${String(i).padStart(2,'0')}`;
const value = i => 10000+((i*7919+877)%90000);
async function submit(lab,i) {
    const {size,arm,options,bin,cwd,home} = lab;
    const command = `printf '%s\\n' '${policy(value(i)).trim()}' > ${name}`;
    queue = [{type:'function_call',name:'bash',call_id:'edit',status:'completed',arguments:JSON.stringify({command})},
        {type:'message',role:'assistant',content:[{type:'output_text',text:'Shipped the change.',annotations:[]}]}];
    const args = ['--api-base',`http://127.0.0.1:${service.address().port}/v1`,'--allow-host-exec',
        '--json',...(arm==='git'?['--git-snapshots']:[]),'-p',`policy experiment ${tag(i)}`];
    const start = performance.now();
    const child = spawn(exe(bin),args,{...options,timeout:60000});
    let out='',err='';
    child.stdout.on('data',d=>out+=d); child.stderr.on('data',d=>err+=d); child.stdin.end();
    const [code] = await once(child,'close');
    const wall = performance.now()-start;
    assert.equal(code,0,err); assert.equal(queue.length,0);
    assert.equal(fs.readFileSync(path.join(cwd,name),'utf8'),policy(value(i)));
    const events = lines(out);
    assert.equal(events.find(e=>e.type==='workspace')?.files,1);
    const phase = a => events.find(e=>e.type==='timing' && e.action===a).duration_us/1000;
    const before = phase('workspace_before'), after = phase('workspace_after');
    const total = events.find(e=>e.type==='timing_summary');
    const stored = bytes(path.join(home,'workspaces'));
    emit({test:'edit',size,arm,i,wall,before,after,both:before+after,bash:total.bash_us/1000,
        local:total.local_us/1000,stored,growth:stored-(lab.previous??0)});
    lab.previous = stored;
}
const orders = ['012','120','201','210','102','021'];
const order = (labs,i) => [...orders[i%6]].map(n=>labs[n]);
async function study(size) {
    const labs = ['parent','default','git'].map(a=>labFor(a,size));
    labs.forEach(seed);
    // Cold start i=0 is separate. Each arm occupies each position four times.
    for (let i=0;i<=12;i++) for (const lab of order(labs,i)) await submit(lab,i);
    for (let i=0;i<=12;i++) for (const lab of order(labs,i)) {
        const start = performance.now();
        const hits = lines(run(lab,exe(lab.bin),['history','search',tag(i),'--json']));
        const wall = performance.now()-start;
        assert.equal(hits.length,1);
        assert.equal(Boolean(hits[0].workspace),lab.arm!=='parent');
        emit({test:'search',size,arm:lab.arm,i,wall});
    }
    for (const lab of labs) grade(lab);
}
function native(short) {
    // Native's nested scratch/object paths can exceed MAX_PATH in a normal TEMP.
    const pair = ['parent','default'].map(a=>labFor(a,'native'));
    for (const lab of pair) lab.options.env.FHWIN_HOME = path.join(short,lab.arm[0]);
    for (let i=1;i<=5;i++) {
        for (const lab of pair) {
            const report = JSON.parse(run(lab,exe(lab.bin),['benchmark','--json']));
            emit({test:'native',arm:lab.arm,i,cases:report.cases});
        }
        pair.reverse();
    }
}
try {
    service.listen(0,'127.0.0.1'); await once(service,'listening');
    if (!process.argv.includes("--native-only")) { await study(32); await study(256); }
    const short = fs.mkdtempSync(path.join(os.tmpdir(),'b'));
    try { native(short); } finally { fs.rmSync(short,{recursive:true,force:true,maxRetries:5}); }
} finally { service.close(); fs.rmSync(root,{recursive:true,force:true,maxRetries:5}); }

function grade(lab) {
    const {arm,bin,cwd,home,size,head} = lab;
    // Replay the actual short exchanges in the existing production-recall adapter.
    // The adapter uses equal-width session aliases, not the original session IDs.
    const sessions = fs.readdirSync(path.join(home,'sessions')).map(id=>{
        const rows = lines(fs.readFileSync(path.join(home,'sessions',id,'log/history.jsonl'),'utf8'));
        assert.equal(rows.length,1);
        return rows;
    }).sort((a,b)=>a[0].task.localeCompare(b[0].task));
    assert.equal(sessions.length,13);
    const queries = sessions.map((s,i)=>({sessions,query:tag(i),notes:[]}));
    for (const n of [0,400,450,500]) queries.push({sessions,query:'policy',
        notes:Array.from({length:4},(_,j)=>({text:`policy note ${j}`.padEnd(n,' '),pin:true})).slice(0,n?4:0)});
    queries.push({sessions,query:'unmatched',notes:[]});
    const controls = JSON.parse(run(lab,path.join(bin,'fh_memory_v2_probe.exe'),[],JSON.stringify(queries)))
        .map(row=>row.arms.A);
    assert.ok(controls.every(c=>c.bytes<=2400));
    assert.deepEqual(controls.pop().rows,[]);
    const pressure = controls.splice(13).map(({bytes,rows})=>({bytes,history:rows.filter(r=>r.session).length}));
    // Remove the implementation and repository *before* opening any evidence.
    if (arm!=='parent') {
        const probe = path.join(current,'fh_workspace_probe.exe');
        run(lab,probe,[],'/undo\nyes\n');
        assert.equal(fs.readFileSync(path.join(cwd,name),'utf8'),policy(value(11)));
    }
    fs.writeFileSync(path.join(cwd,name),policy(1));
    fs.renameSync(path.join(cwd,'.git'),path.join(home,'removed.git'));
    const evidence = (...args) => lines(run(lab,exe(bin),['workspace',...args,'--json']));
    let links=0, exact=0, layers=0;
    const lookup=[];
    for (let i=1;i<=12;i++) {
        const {rows} = controls[i];
        assert.equal(rows.length,1);
        assert.ok(rows[0].snippet.includes(tag(i)));
        assert.ok(!JSON.stringify(rows).includes(policy(value(i)).trim()));
        const ref = rows[0].workspace;
        if (!ref) { assert.equal(arm,'parent'); continue; }
        links++;
        const start = performance.now();
        const diff = evidence('diff',ref.before,ref.after);
        assert.equal(diff.length,1);
        const file = diff[0].path;
        const show = (id,...opts) => evidence('show',id,file,...opts)[0].text;
        const observed = show(ref.after);
        lookup.push(performance.now()-start);
        assert.equal(observed,policy(value(i)));
        assert.equal(show(ref.before),policy(value(i-1)));
        exact++;
        if (arm==='git') {
            assert.equal(ref.commit,head);
            assert.equal(show(ref.after,'--head'),policy(1));
            assert.equal(show(ref.after,'--staged'),policy(2));
            layers++;
        }
    }
    emit({test:'recall',size,arm,matched:12,links,exact,layers,lookup,bytes:controls[1].bytes,pressure});
}

function summarize(data) {
    const arms = ['parent','default','git'];
    const median = xs => {
        const v = [...xs].sort((a,b)=>a-b);
        assert.ok(v.length);
        return +((v[Math.floor((v.length-1)/2)]+v[Math.floor(v.length/2)])/2).toFixed(3);
    };
    for (const size of [32,256]) {
        const group = test => arms.map(arm=>data.filter(r=>r.size===size && r.test===test && r.arm===arm && r.i>0));
        const fields = {};
        for (const key of ['wall','before','after','both','growth','search']) {
            const search = key==='search';
            const series = group(search?'search':'edit').map(rows=>{
                assert.deepEqual(rows.map(r=>r.i),Array.from({length:12},(_,i)=>i+1));
                return rows.map(r=>r[search?'wall':key]);
            });
            const delta = k => median(series[k].map((x,i)=>x-series[k-1][i]));
            const [parent,normal,git] = series.map(median);
            fields[key] = {parent,normal,git,normalMinusParent:delta(1),gitMinusNormal:delta(2)};
        }
        console.log(size,'files; ms except growth (bytes). Last two columns: paired median differences');
        console.table(fields);
        for (const arm of arms) {
            const {bytes,pressure,links,exact,layers,lookup} = data.find(r=>r.test==='recall' && r.size===size && r.arm===arm);
            console.log({arm,bytes,history:pressure.map(r=>r.history),links,exact,layers,lookup_ms:lookup.length?median(lookup):null});
        }
    }
    const native = data.filter(r=>r.test==='native');
    assert.equal(native.length,10);
    console.log('Native, microseconds');
    for (const key of Object.keys(native[0].cases)) {
        const [old,now] = arms.slice(0,2).map(arm=>median(native.filter(r=>r.arm===arm).map(r=>r.cases[key].median_us)));
        console.log(key,old,now,now>old*1.25 && now-old>250?'regression':'ok');
    }
}
