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
import {setTimeout as delay} from 'node:timers/promises';
import {expectedPrompt} from './prompt.mjs';
import {tasks,stage,grade} from './coding-tasks.mjs';
import {scripts} from './task-replay.mjs';
import {speedGate} from './speed-gate.mjs';

const run = promisify(execFile);
const args = process.argv.slice(2);
const checkSpeed = args[0] === '--check-speed';
if (checkSpeed) args.shift();
const checkClocks = args[0] === '--check-clocks';
if (checkClocks) args.shift();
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
if (checkSpeed) assert.ok(replay && upstream,'--check-speed requires --tasks --upstream');
if (checkClocks) assert.ok(upstream && !replay,'--check-clocks requires --upstream only');
const binaries = args.map(p => path.resolve(p));
const single = replay && !upstream && binaries.length === 1;
assert.ok(single || binaries.length===2,'node tests/compare-runtime.mjs [--tasks] [--upstream] BASELINE CANDIDATE.exe');
const arms = single ? ['candidate'] : [upstream ? 'microsoft' : 'baseline','candidate'];
const model = upstream ? 'gpt-6-astra' : 'fixture';
const runtime = path.join(binaries[0],'src/freehand/runtime');
const hash = bytes => createHash('sha256').update(bytes).digest('hex');
// Resolve once, outside the measured interval. The Windows py launcher is not part of Microsoft FreeHand.
const interpreter = upstream ? execFileSync('py',['-3','-I','-c','import sys; print(sys.executable)'],{encoding:'utf8'}).trim() : null;
const builds = binaries.map((exe,index) => {
  if (!index && upstream) {
    const files = fs.readdirSync(runtime).filter(f=>f.endsWith('.py')).sort();
    const sources = Object.fromEntries([...files,'../prompt.md'].map(f=>[f,hash(fs.readFileSync(path.join(runtime,f)))]));
    const revision = fs.existsSync(path.join(exe,'.git')) ?
      execFileSync('git',['-C',exe,'rev-parse','HEAD'],{encoding:'utf8'}).trim() : null;
    assert.equal(revision,'200c7d95865d81901c6dc2d9a33a64de433e7803','Use the pinned Microsoft checkout');
    const changes = execFileSync('git',['-C',exe,'status','--porcelain','--untracked-files=all','--',
      'src/freehand/runtime','src/freehand/prompt.md'],{encoding:'utf8'});
    assert.equal(changes.trim(),'','The upstream runtime or prompt has local changes');
    return {revision,version:execFileSync(interpreter,['--version'],{encoding:'utf8'}).trim(),sources};
  }
  return {version:execFileSync(exe,['--version'],{encoding:'utf8'}).trim(),sha256:hash(fs.readFileSync(exe))};
});
const profiles = upstream || replay ? {paper:['--paper']} : {paper:['--paper'],development:[],noSnapshots:['--no-snapshots']};
const command = `printf 'verified\\n' > result.txt; cat result.txt`;
const smoke = {prompt:'Write verified to result.txt'};
const requests = [];
let steps = [], requestBytes = 0, attempts = 0;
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
  ++attempts;
  if (checkClocks) {
    await delay(180);
    if (attempts === 1) {
      res.writeHead(503,{'content-type':'application/json','retry-after':'1'});
      res.end(JSON.stringify({error:{message:'clock probe: retry'}}));
      return;
    }
  }
  requestBytes += raw.length;
  requests.push(JSON.parse(raw));
  res.writeHead(200,{'content-type':'application/json'});
  res.end(JSON.stringify({status:'completed',output:[requests.length <= steps.length ? call(requests.length-1) : done],
    usage:{input_tokens:100,output_tokens:5}}));
});
server.listen(0,'127.0.0.1'); await once(server,'listening');
const endpoint = `http://127.0.0.1:${server.address().port}/v1`;
// These are different clocks. Neither the process nor the staged local run is a Harbor container.
function recordedClocks(python,home,session,meta,events) {
  const records = (...parts) => fs.readFileSync(path.join(...parts),'utf8').trim().split('\n').map(JSON.parse);
  const responses = python ? records(home,'trace',path.basename(session),'requests.jsonl').filter(e=>e.kind==='response') :
    events.filter(e=>e.action==='provider');
  const tools = python ? records(session,'log','journal.jsonl').filter(e=>e.kind==='tool_result') :
    events.filter(e=>e.action==='bash');
  assert.equal(responses.length,attempts);
  assert.equal(tools.length,steps.length);
  assert.equal(meta.status,'done');
  assert.equal(meta.model_calls,requests.length);
  assert.equal(meta.throttle_waits,checkClocks ? 1 : 0);
  assert.equal(meta.throttle_wait_s,checkClocks ? 1 : 0);
  const latency = responses.map(e=>python ? Math.round(e.latency_s*1e6) : e.duration_us);
  const toolTimes = tools.map(e=>python ? e.duration_s : e.tool_us/1e6);
  assert.ok([...latency,...toolTimes,meta.model_latency_s,meta.elapsed_s].every(n=>Number.isFinite(n) && n>=0));
  const attempt_us = latency.reduce((s,n)=>s+n,0);
  const successful = latency.reduce((s,n,i)=>s+((python ? responses[i].ok : responses[i].status==='ok') ? n : 0),0);
  // Upstream rounds each call to ms in requests.jsonl and the running total to tenths in meta.json.
  assert.ok(Math.abs(meta.model_latency_s-successful/1e6) <= .051*meta.model_calls);
  if (checkClocks) {
    assert.equal(attempts,3);
    assert.ok(latency.every(n=>n>=160000),'delayed attempt missing');
    assert.ok(toolTimes[0]>=.19,'timed shell command missing');
    assert.ok(meta.elapsed_s+.06 >= attempt_us/1e6+meta.throttle_wait_s+.19);
  }
  if (!python) {
    const summary=events.find(e=>e.type==='timing_summary');
    assert.equal(summary.provider_us,attempt_us);
    assert.equal(summary.duration_us,summary.paper_exec_us+attempt_us+summary.upstream_backoff_us);
    assert.ok(summary.upstream_backoff_us >= (checkClocks ? 990000 : 0));
  }
  return {attempts,attempt_us,agent_elapsed_s:meta.elapsed_s,model_latency_s:meta.model_latency_s,
    throttle_wait_s:meta.throttle_wait_s,tool_s:toolTimes.reduce((s,n)=>s+n,0)};
}
async function trial(arm,profile,round,id) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(),'fh-pair-'));
  const cwd = path.join(root,'repo'), home = path.join(root,'home');
  try {
    const task = replay ? tasks[id] : smoke;
    if (replay) stage(task,cwd);
    else fs.mkdirSync(cwd);
    steps = replay ? scripts[id] : [{command:(checkClocks ? 'sleep 0.20; ' : '')+command,includes:['verified']}];
    const turns = steps.length + 1;
    requests.length = requestBytes = attempts = 0;
    const python = upstream && arm===0;
    const sessionDir = path.join(home,'sessions','0'.repeat(32));
    const args = python ? ['-E','-s','-B',path.join(sessionDir,'src','agent.py')] :
      ['--home',home,'--allow-host-exec','--json','--api-base',endpoint,'--model',model,
       '--thinking','high','--max-turns',String(turns),...profiles[profile],'-p',task.prompt];
    if (direct && arm === 1) args.unshift('--direct-bash');
    const env = environment(root,home,sessionDir);
    const stagedStart = process.hrtime.bigint();
    if (python) {
      fs.mkdirSync(sessionDir,{recursive:true});
      fs.cpSync(runtime,path.join(sessionDir,'src'),{recursive:true,filter:f=>path.basename(f)!=='__pycache__'});
      // Git for Windows can convert LF to CRLF. Agent.load_prompt reads raw bytes.
      const template = fs.readFileSync(path.join(runtime,'../prompt.md'),'utf8').replaceAll('\r\n','\n');
      fs.writeFileSync(path.join(sessionDir,'prompt.md'),template);
      fs.writeFileSync(path.join(sessionDir,'task.md'),task.prompt);
      fs.writeFileSync(path.join(sessionDir,'config.json'),JSON.stringify({api_base:endpoint,auth:'api_key',
        stream:false,prompt_cache_key:false,
        model,workdir:cwd,reasoning_effort:'high',max_turns:turns,request_max_retries:checkClocks?1:0,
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
    const {stdout} = await run(python ? interpreter : binaries[arm],args,{cwd,env,windowsHide:true,timeout:30000});
    const wall_us = Number((process.hrtime.bigint()-start)/1000n);
    const events = python ? [] : stdout.trim().split('\n').map(JSON.parse);
    const session = python ? sessionDir : events.find(e=>e.type==='session').directory;
    const meta = upstream ? JSON.parse(fs.readFileSync(path.join(session,'.state','meta.json'),'utf8')) : null;
    const staged_us = Number((process.hrtime.bigint()-stagedStart)/1000n);
    if (!python) assert.equal(events.at(-1).summary,'done');
    assert.equal(requests.length,turns);
    if (!replay) assert.equal(fs.readFileSync(path.join(cwd,'result.txt'),'utf8'),'verified\n');
    const [first] = requests;
    for (const request of requests) {
      assert.equal(first.instructions,request.instructions);
      if (upstream) {
        assert.equal(request.store,false);
        assert.deepEqual(request.include,['reasoning.encrypted_content']);
        assert.equal(request.stream,false);
        assert.equal(request.prompt_cache_key,undefined);
        assert.equal(request.parallel_tool_calls,true);
      }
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
    const clocks = upstream ? {staged_us,...recordedClocks(python,home,session,meta,events)} : {};
    return {arm:arms[arm],profile,round,exact,wall_us,duration_us,local_us,bash_us,...clocks,...result,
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
  const rounds = single || checkClocks ? 1 : replay ? 4 : 6;
  // Paired runs warm each cell once. Alternate launch order within every task.
  for (let round=single || checkClocks ? 1 : 0; round<=rounds; ++round) {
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
    if (upstream) metrics.push('staged_us','agent_elapsed_s','attempts','attempt_us','model_latency_s','throttle_wait_s','tool_s');
    if (replay) metrics.push('request_bytes','tool_calls','functional_pp');
    summary.push({profile,arm,task:id,exact:rows.filter(r=>r.exact).length,n:rows.length,
      verified:replay ? rows.filter(r=>r.success).length : undefined,
      ...Object.fromEntries(metrics.map(k=>[k,median(rows,k)]))});
  }
  const suite = checkClocks ? 'microsoft-clock-check-v1' : replay ? 'coding-replay-v2' : upstream ? 'microsoft-loopback-v2' : 'loopback-v1';
  const metadata = replay ? {mode:'scripted',model,effort:'high',node:process.version,
    fixtures_sha256:hash(JSON.stringify({tasks,scripts})),cost_usd:null,input_tokens:null,output_tokens:null} : {};
  if (direct) {
    assert.deepEqual(builds[0],builds[1]);
    metadata.bash_launch = {baseline:'wrapper',candidate:'direct'};
    for (const sample of samples) assert.ok(sample.bash_us > 0);
  }
  if (checkSpeed && samples.every(s=>s.success)) {
    const verdict = speedGate(samples, ids, rounds);
    metadata.speed_gate = verdict;
    if (!verdict.passed) {
      console.error('Slower than Microsoft:', verdict.rows.filter(r=>!r.passed));
      process.exitCode = 3;
    }
  }
  console.log(JSON.stringify({suite,...metadata,builds,summary,samples},null,2));
  if (replay && samples.some(s=>!s.success)) process.exitCode = 1;
} finally { server.closeAllConnections(); server.close(); }
