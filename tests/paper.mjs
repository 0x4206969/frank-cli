// Real CLI and real Git Bash; every model response is a local fixture.
import {expectedPrompt} from './prompt.mjs';
import assert from 'node:assert/strict';
import {spawn} from 'node:child_process';
import {once} from 'node:events';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
const exe = path.resolve(process.argv[2]);
const cwd = fs.mkdtempSync(path.join(os.tmpdir(), 'paper test '));
const home = path.join(cwd, 'home');
fs.writeFileSync(path.join(cwd, 'AGENTS.md'), 'do not inject');
const pixel = 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAQAAAC1HAwCAAAAC0lEQVR42mNk+A8AAQUBAScY42YAAAAASUVORK5CYII=';
fs.writeFileSync(path.join(cwd,'pixel.png'),Buffer.from(pixel,'base64'));
const url = 'data:image/png;base64,'+pixel;
const requests = [], answers = [];
const server = http.createServer(async(req,res)=>{
  let body=''; for await (const chunk of req) body+=chunk;
  requests.push({url:req.url,headers:req.headers,...JSON.parse(body)});
  const data = answers.shift();
  if (data?.retry) {
    res.writeHead(data.retry, {'Content-Type':'application/json','Retry-After':data.after});
    res.end(JSON.stringify({error:{message:'clock probe'}}));
    return;
  }
  res.writeHead(data?.error ? 400 : data ? 200 : 403, {'Content-Type':'application/json'});
  res.end(JSON.stringify(data || {}));
});
server.listen(0,'127.0.0.1'); await once(server,'listening');
const base='http://127.0.0.1:'+server.address().port+'/v1';
async function run(...args) {
  const proc=spawn(exe,args,{cwd,env:{...process.env,FHWIN_HOME:home},windowsHide:true});
  let out='',err='';proc.stdout.on('data',x=>out+=x);proc.stderr.on('data',x=>err+=x);proc.stdin.end(args[0]==='trust'?'yes\n':'');
  const expected = args.includes('refusal fixture') ? 1 : 0;
  assert.equal((await once(proc,'close'))[0],expected,err+' '+out);
  return out;
}
const usage={input_tokens:100,output_tokens:5,input_tokens_details:{cached_tokens:30,cache_write_tokens:10}};
const msg=text=>({type:'message',role:'assistant',content:[{type:'output_text',text}]});
const fn=(id,command)=>({type:'function_call',name:'bash',call_id:id,arguments:JSON.stringify({command})});
const reply=(...output)=>({status:'completed',output,usage});
const args=['--paper','--api-base',base,'--model','gpt-6-astra','--json','-p','raw fixture'];
const read=(dir,file)=>JSON.parse(fs.readFileSync(path.join(dir,file),'utf8'));
try {
  await run('trust');
  for(const api of ['responses','anthropic','chat']) {
    requests.length=0;
    const image=api==='responses'?{type:'input_image',image_url:url}:api==='chat'?
      {type:'image_url',image_url:{url}}:{type:'image',source:{type:'base64',media_type:'image/png',data:pixel}};
    const edit=[{role:'user',content:[image]}];
    const command=`printf '%s' '${JSON.stringify(edit)}' > "$FREEHAND_SESSION/transcript.json"; echo test`;
    let model;
    if(api==='responses') {
      model='gpt-6-astra';answers.push(reply(fn('a',command),fn('b','echo more')),reply(msg('done')));
    } else if(api==='anthropic') {
      model='claude-opus-5-5';
      const answer=content=>({role:'assistant',content,stop_reason:content.length===1?'end_turn':'tool_use',
        usage:{input_tokens:60,cache_read_input_tokens:30,cache_creation_input_tokens:10,output_tokens:5}});
      answers.push(answer([{type:'thinking',thinking:'fixture',signature:'signed'},
        {type:'tool_use',name:'bash',id:'a',input:{command}}]),answer([{type:'text',text:'done'}]));
    } else {
      model='gemini-4-carbon';
      const answer=message=>({choices:[{message:{role:'assistant',...message},finish_reason:message.tool_calls?'tool_calls':'stop'}],
        usage:{prompt_tokens:100,prompt_tokens_details:{cached_tokens:30},completion_tokens:5}});
      answers.push(answer({content:null,tool_calls:[{type:'function',id:'a',extra_content:{google:{thought_signature:'signed'}},
        function:{name:'bash',arguments:JSON.stringify({command})}}]}),answer({content:'done'}));
    }
    const events=(await run(...args,'--wire',api,'--model',model)).trim().split('\n').map(JSON.parse);
    const dir=events.find(e=>e.type==='session').directory;
    assert.equal(events.at(-1).summary,'done');assert.equal(requests.length,2);
    const [first,second]=requests;
    assert.equal(first.url,'/v1/'+({responses:'responses',anthropic:'messages',chat:'chat/completions'})[api]);
    assert.equal(first.headers.authorization,undefined);
    if (api==='responses') {
      assert.equal(first.stream,false);
      assert.equal(first.parallel_tool_calls,true);
      assert.equal(first.prompt_cache_key,undefined);
      assert.equal(first.headers.session_id,undefined);
    }
    assert.ok(!JSON.stringify(first).includes('do not inject'));
    const firstInput=first.input || first.messages;
    assert.equal(firstInput.at(-1).content[0].text,'raw fixture');
    const prompt=first.instructions || first.system || firstInput[0].content;
    assert.equal(prompt,expectedPrompt(dir,api));
    assert.equal(fs.readFileSync(path.join(dir,'prompt.md'),'utf8'),prompt);
    assert.equal(second.instructions || second.system || second.messages[0].content,prompt);
    assert.equal(first.tools.length,1);
    const tool=first.tools[0].function || first.tools[0];assert.equal(tool.name,'bash');
    const schema=tool.parameters || tool.input_schema;
    assert.deepEqual(schema.required,['command']); assert.deepEqual(schema.properties.timeout_s,{type:'integer',description:'seconds before the command is killed'});
    assert.equal(first.output_config?.effort || first.reasoning_effort || first.reasoning?.effort,'high');
    const text=JSON.stringify(second.input || second.messages);
    assert.ok(text.includes('[harness] turn 1') && text.includes('min elapsed') && text.includes('test'));
    assert.ok(!text.includes('raw fixture'));assert.ok(text.includes(pixel));
    if(api!=='responses') assert.ok(text.includes('signed'));
    if(api==='anthropic') assert.equal(first.headers['anthropic-version'],'2023-06-01');
    const meta=read(dir,'.state/meta.json');assert.equal(meta.input_tokens,200);
    if (api==='anthropic') assert.equal(first.max_tokens,128000);
    const expected={responses:0.00201,anthropic:0.000792,chat:0.000386};
    assert.ok(Math.abs(meta.cost_usd-expected[api])<1e-10,api+' '+meta.cost_usd);
    assert.equal(meta.model_calls,2);
    assert.equal(meta.throttle_wait_s,0);
    assert.ok(Math.abs(meta.elapsed_s-meta.elapsed_ms/1000)<.052);
    for (const step of events.filter(e=>e.action==='bash')) {
      assert.ok(step.process_us>0 && step.process_us<=step.tool_us && step.tool_us<=step.duration_us);
    }
    assert.equal(meta.context_edits,1);assert.ok(Array.isArray(read(dir,'transcript.json')));
    assert.equal(events.filter(e=>e.type==='tool_start').length,api==='responses'?2:1);
  }
  // A refusal is still an accepted, billable API reply. No accompanying call may run.
  for(const [api,fixture] of Object.entries({
    responses:reply(fn('no','echo forbidden'),{type:'refusal'}),
    anthropic:{role:'assistant',content:[{type:'tool_use',id:'no',name:'bash',input:{command:'echo forbidden'}}],
      stop_reason:'refusal',usage:{input_tokens:100,output_tokens:5}},
    chat:{choices:[{message:{role:'assistant',content:null,refusal:'fixture'},finish_reason:'stop'}],
      usage:{prompt_tokens:100,completion_tokens:5}}
  })) {
    answers.push(fixture);
    const events=(await run(...args.slice(0,-2),'--wire',api,'--prices','10,10,20,10','-p','refusal fixture')).trim().split('\n').map(JSON.parse);
    const meta=read(events.find(e=>e.type==='session').directory,'.state/meta.json');
    assert.equal(meta.status,'refusal');assert.equal(meta.model_calls,1);
    assert.equal(meta.input_tokens,100);assert.equal(meta.output_tokens,5);
    assert.ok(Math.abs(meta.cost_usd-.0011)<1e-10);
    assert.ok(!events.some(e=>e.type==='tool_start'));
  }
  // Long prices are applied to a single request, not the cumulative session input.
  for(const [n,expected] of [[272000,2.72],[272001,5.44002]]) {
    answers.push({...reply(msg('done')),usage:{input_tokens:n,output_tokens:0}});
    const events=(await run(...args)).trim().split('\n').map(JSON.parse);
    const meta=read(events.find(e=>e.type==='session').directory,'.state/meta.json');
    assert.ok(Math.abs(meta.cost_usd-expected)<1e-10);
  }
  // Server instructions win in benchmark mode. Only 429/5xx are removed from net time.
  answers.push({retry:408,after:'0.125'},{retry:429,after:'0.25'},reply(msg('recovered')));
  const timed=(await run(...args)).trim().split('\n').map(JSON.parse);
  const waits=timed.filter(e=>e.action==='backoff');
  assert.deepEqual(waits.map(e=>[e.http_status,e.planned_ms]),[[408,125],[429,250]]);
  assert.ok(waits.every(e=>e.duration_us>=e.planned_ms*1000-10000));
  const clock=timed.find(e=>e.type==='timing_summary');
  assert.equal(clock.paper_net_us,clock.duration_us-waits[1].duration_us);
  assert.equal(clock.paper_exec_us,clock.paper_net_us-clock.provider_us);
  assert.equal(clock.provider_us,timed.filter(e=>e.action==='provider').reduce((s,e)=>s+e.duration_us,0));
  const stats=read(timed.find(e=>e.type==='session').directory,'.state/meta.json');
  assert.equal(stats.throttle_waits,1); assert.equal(stats.throttle_wait_s,.25);
  assert.equal(stats.model_calls,1);
  // Explicit Appendix C v1 estimate remains available for historical runs.
  answers.push(reply(msg('legacy')));
  const legacy=(await run(...args,'--prices','10,1,50,10')).trim().split('\n').map(JSON.parse);
  const old=read(legacy.find(e=>e.type==='session').directory,'.state/meta.json');
  assert.equal(old.cache_write_tokens,10);
  assert.ok(Math.abs(old.cost_usd-0.00098)<1e-10);
  requests.length=0;
  answers.push(reply(fn('c',`echo '[]' > "$FREEHAND_SESSION/transcript.json"; echo once >> count`)),
    {error:{code:'context_length_exceeded'}},reply(msg('recovered')));
  await run(...args,'--max-turns','2');
  assert.equal(requests.length,3); assert.ok(JSON.stringify(requests.at(-1)).includes('raw fixture'));
  assert.equal(fs.readFileSync(path.join(cwd,'count'),'utf8').trim(),'once');
  requests.length=0;
  answers.push(reply(fn('d',`echo '[]' > "$FREEHAND_SESSION/transcript.json"; printf '%3000s' data`),
    {type:'function_call',call_id:'i',name:'view_image',arguments:'{"path":"pixel.png"}'}),
    reply(msg('shortened')),reply(msg('control done')));
  const ctrl=(await run(...args,'--control-window','110')).trim().split('\n').map(JSON.parse);
  assert.equal(ctrl.at(-1).summary,'control done'); assert.equal(requests.length,3);
  assert.equal(requests[0].tools.length,2); assert.ok(!requests[0].instructions.includes('transcript.json'));
  assert.equal(requests[0].instructions,fs.readFileSync(new URL('../src/prompts/fixed-control.md', import.meta.url),'utf8'));
  assert.deepEqual(requests[1].tools,[]);
  assert.ok(requests.every(r=>r.stream===false && r.reasoning.effort==='high'));
  const totals=ctrl.filter(e=>e.type==='timing_summary');
  const attempts=ctrl.filter(e=>e.action==='provider');
  assert.equal(totals.length,1);
  assert.deepEqual(attempts.map(e=>e.request),[1,2,3]);
  assert.equal(totals[0].provider_us,attempts.reduce((s,e)=>s+e.duration_us,0));
  assert.equal(read(ctrl.find(e=>e.type==='session').directory,'.state/meta.json').model_calls,3);
  const frozen=JSON.stringify(requests.at(-1).input);
  assert.ok(frozen.includes('shortened')&&frozen.includes('raw fixture')&&!frozen.includes('[harness]'));
  assert.equal(answers.length,0);
  console.log('Paper profile, native images and transcripts, billing, rollback and fixed control passed.');
} finally {server.closeAllConnections();server.close();fs.rmSync(cwd,{recursive:true,force:true,maxRetries:4});}
