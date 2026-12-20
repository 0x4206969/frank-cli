// Offline, opt-in paired timing. Use only locally trusted fhwin binaries.
// This measures harness behavior with fixed model outputs, NOT model quality.
import assert from 'node:assert/strict';
import {execFile, execFileSync} from 'node:child_process';
import {createHash} from 'node:crypto';
import {once} from 'node:events';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import {promisify} from 'node:util';
import {expectedPrompt} from './prompt.mjs';
import {tasks,stage,grade} from './coding-tasks.mjs';
import {scripts} from './task-replay.mjs';

const run = promisify(execFile);
const args = process.argv.slice(2);
const replay = args[0] === '--tasks';
if (replay) args.shift();
// Same binary, only the opt-in Bash launch path varies.
const direct = replay && args[0] === '--direct-bash';
if (direct) {
  args.shift();
  assert.equal(args.length,1,'--tasks --direct-bash requires exactly one fhwin.exe');
  args.push(args[0]);
}
const upstream = !direct && args[0] === '--upstream';
if (upstream) args.shift();
const binaries = args.map(p => path.resolve(p));
const single = replay && !upstream && binaries.length === 1;
assert.ok(single || binaries.length===2,'node tests/compare-runtime.mjs [--tasks] [--upstream] BASELINE CANDIDATE.exe');
const arms = single ? ['candidate'] : [upstream ? 'microsoft' : 'baseline','candidate'];
const model = upstream ? 'gpt-6-astra' : 'fixture';
const runtime = path.join(binaries[0],'src/freehand/runtime');
const hash = bytes => createHash('sha256').update(bytes).digest('hex');
const builds = binaries.map((exe,index) => {
  if (!index && upstream) {
    const files = fs.readdirSync(runtime).filter(f=>f.endsWith('.py')).sort();
    const sources = Object.fromEntries([...files,'../prompt.md'].map(f=>[f,hash(fs.readFileSync(path.join(runtime,f)))]));
    return {version:execFileSync('py',['-3','--version'],{encoding:'utf8'}).trim(),sources};
  }
  return {version:execFileSync(exe,['--version'],{encoding:'utf8'}).trim(),sha256:hash(fs.readFileSync(exe))};
});
const profiles = upstream || replay ? {paper:['--paper']} : {paper:['--paper'],development:[],noSnapshots:['--no-snapshots']};
const command = `printf 'verified\\n' > result.txt; cat result.txt`;
const smoke = {prompt:'Write verified to result.txt'};
const requests = [];
let steps = [], requestBytes = 0;
const callId = i => replay ? 'test'+i : 'test';
const call = i => ({type:'function_call',name:'bash',call_id:callId(i),
  arguments:JSON.stringify({command:steps[i].command})});
const done = {type:'message',role:'assistant',content:[{type:'output_text',text:'done'}]};
// Supply a disposable environment, not the operator's provider, shell or Python settings.
function environment(root,home,session) {
  const env = Object.fromEntries(Object.entries(process.env).filter(([key])=>
    /^(SystemRoot|windir|SystemDrive|ComSpec|ProgramFiles.*|ProgramData|PATHEXT|Path|TEMP|TMP)$/i.test(key)));
  return {...env,HOME:root,USERPROFILE:root,APPDATA:root,LOCALAPPDATA:root,FREEHAND_HOME:home,
    FHWIN_HOME:home,FREEHAND_SESSION:session,CHERE_INVOKING:'1',NO_PROXY:'*'};
}
const server = http.createServer(async (req,res) => {
  const chunks = [];
  for await (const chunk of req) chunks.push(chunk);
  const raw = Buffer.concat(chunks);
  if (req.url !== '/v1/responses' || req.headers.authorization || requests.length > steps.length) {
    res.writeHead(400); res.end(); return;
  }
  requestBytes += raw.length;
  requests.push(JSON.parse(raw));
  res.writeHead(200,{'content-type':'application/json'});
  res.end(JSON.stringify({status:'completed',output:[requests.length <= steps.length ? call(requests.length-1) : done],
    usage:{input_tokens:100,output_tokens:5}}));
});
server.listen(0,'127.0.0.1'); await once(server,'listening');
const endpoint = `http://127.0.0.1:${server.address().port}/v1`;
async function trial(arm,profile,round,id) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(),'fh-pair-'));
  const cwd = path.join(root,'repo'), home = path.join(root,'home');
  try {
    const task = replay ? tasks[id] : smoke;
    if (replay) stage(task,cwd);
    else fs.mkdirSync(cwd);
    steps = replay ? scripts[id] : [{command,includes:['verified']}];
    const turns = steps.length + 1;
    requests.length = requestBytes = 0;
    const python = upstream && arm===0;
    const sessionDir = path.join(home,'sessions','0'.repeat(32));
    const args = python ? ['-3','-E','-s','-B',path.join(runtime,'agent.py')] :
      ['--home',home,'--allow-host-exec','--json','--api-base',endpoint,'--model',model,
       '--thinking','high','--max-turns',String(turns),...profiles[profile],'-p',task.prompt];
    if (direct && arm === 1) args.unshift('--direct-bash');
    const env = environment(root,home,sessionDir);
    if (python) {
      fs.mkdirSync(sessionDir,{recursive:true});
      fs.copyFileSync(path.join(runtime,'../prompt.md'),path.join(sessionDir,'prompt.md'));
      fs.writeFileSync(path.join(sessionDir,'task.md'),task.prompt);
      fs.writeFileSync(path.join(sessionDir,'config.json'),JSON.stringify({api_base:endpoint,auth:'none',
        model,workdir:cwd,reasoning_effort:'high',max_turns:turns,request_max_retries:0,
        stream_max_retries:0,unbounded_connection_retries:false,bash_timeout_s:120}));
    }
    if (upstream) {
      const bash = path.join(process.env.ProgramFiles,'Git/bin/bash.exe');
      assert.ok(fs.existsSync(bash),'Install Git for Windows in Program Files');
      const key = Object.keys(env).find(k=>k.toLowerCase()==='path');
      env[key] = path.dirname(bash)+';'+env[key];
      if (!python) args.unshift('--bash',bash);
    }
    const start = process.hrtime.bigint();
    const {stdout} = await run(python ? 'py' : binaries[arm],args,{cwd,env,windowsHide:true,timeout:30000});
    const wall_us = Number((process.hrtime.bigint()-start)/1000n);
    const events = python ? [] : stdout.trim().split('\n').map(JSON.parse);
    if (!python) assert.equal(events.at(-1).summary,'done');
    assert.equal(requests.length,turns);
    if (!replay) assert.equal(fs.readFileSync(path.join(cwd,'result.txt'),'utf8'),'verified\n');
    const [first] = requests;
    for (const request of requests) {
      assert.equal(first.instructions,request.instructions);
      assert.deepEqual(request.tools.map(t=>t.name),['bash']);
      assert.equal(request.reasoning.effort,'high');
      assert.equal(request.model,model);
    }
    for (const [i,step] of steps.entries()) {
      const outputs = requests[i+1].input.filter(item=>item.type==='function_call_output' && item.call_id===callId(i));
      const label = arms[arm]+' '+(id ?? profile)+' step '+(i+1);
      assert.equal(outputs.length,1,label);
      const text = outputs[0].output;
      for (const needle of step.includes ?? []) assert.ok(text.includes(needle),label+' missing '+needle);
      for (const needle of step.absent ?? []) assert.ok(!text.includes(needle),label+' unexpected '+needle);
      if (replay) assert.ok(text.includes('[exit '+(step.exit ?? 0)+','),label+' unexpected exit: '+text.slice(-180));
    }
    const session = python ? sessionDir : events.find(e=>e.type==='session').directory;
    const expected = expectedPrompt(session);
    const exact = first.instructions === (python ? expected.replaceAll(session.replaceAll('\\','/')+'/transcript.json',
      () => path.join(session,'transcript.json')) : expected);
    if (upstream || replay) {
      assert.ok(exact,`Prompt mismatch for ${arms[arm]}`);
      assert.equal(first.input.length,1);
      assert.equal(typeof first.input[0].content === 'string' ? first.input[0].content : first.input[0].content[0].text,task.prompt);
    }
    if (arms[arm] === 'candidate') assert.ok(exact,`Candidate prompt drift in ${profile}`);
    const {duration_us,local_us,bash_us} = events.find(e=>e.type==='timing_summary') ?? {};
    const result = replay ? {task:id,turns,tool_calls:steps.length,request_bytes:requestBytes,...grade(task,cwd)} : {};
    return {arm:arms[arm],profile,round,exact,wall_us,duration_us,local_us,bash_us,...result,
      prompt_bytes:Buffer.byteLength(first.instructions),tools_bytes:Buffer.byteLength(JSON.stringify(first.tools))};
  } finally { fs.rmSync(root,{recursive:true,force:true,maxRetries:4}); }
}
function median(rows,key) {
  if (rows.some(r=>r[key]===undefined)) return null;
  const values = rows.map(r=>r[key]).sort((a,b)=>a-b);
  const i = Math.floor(values.length/2);
  return values.length%2 ? values[i] : (values[i-1]+values[i])/2;
}
const samples = [];
try {
  const ids = replay ? Object.keys(tasks) : [undefined];
  const rounds = single ? 1 : replay ? 4 : 6;
  // Paired runs warm each cell once. Alternate launch order within every task.
  for (let round=single ? 1 : 0; round<=rounds; ++round) {
    for (const profile of Object.keys(profiles)) for (const id of ids) {
      for (const arm of single ? [0] : round%2 ? [0,1] : [1,0]) {
        const sample = await trial(arm,profile,round,id);
        if (round) samples.push(sample);
        else if (replay) assert.ok(sample.success,JSON.stringify(sample));
      }
    }
  }
  const summary = [];
  for (const profile of Object.keys(profiles)) for (const id of ids) for (const arm of arms) {
    const rows = samples.filter(r=>r.profile===profile && r.arm===arm && r.task===id);
    const metrics = ['wall_us','duration_us','local_us','bash_us','prompt_bytes','tools_bytes'];
    if (replay) metrics.push('request_bytes','tool_calls','functional_pp');
    summary.push({profile,arm,task:id,exact:rows.filter(r=>r.exact).length,n:rows.length,
      verified:replay ? rows.filter(r=>r.success).length : undefined,
      ...Object.fromEntries(metrics.map(k=>[k,median(rows,k)]))});
  }
  const suite = replay ? 'coding-replay-v2' : upstream ? 'microsoft-loopback-v1' : 'loopback-v1';
  const metadata = replay ? {mode:'scripted',model,effort:'high',node:process.version,
    fixtures_sha256:hash(JSON.stringify({tasks,scripts})),cost_usd:null,input_tokens:null,output_tokens:null} : {};
  if (direct) {
    assert.deepEqual(builds[0],builds[1]);
    metadata.bash_launch = {baseline:'wrapper',candidate:'direct'};
    for (const sample of samples) assert.ok(sample.bash_us > 0);
  }
  console.log(JSON.stringify({suite,...metadata,builds,summary,samples},null,2));
  if (replay && samples.some(s=>!s.success)) process.exitCode = 1;
} finally { server.closeAllConnections(); server.close(); }
