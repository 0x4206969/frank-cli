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
  res.writeHead(data?.error ? 400 : data ? 200 : 403, {'Content-Type':'application/json'});
  res.end(JSON.stringify(data || {}));
});
server.listen(0,'127.0.0.1'); await once(server,'listening');
const base='http://127.0.0.1:'+server.address().port+'/v1';
async function run(...args) {
  const proc=spawn(exe,args,{cwd,env:{...process.env,FHWIN_HOME:home},windowsHide:true});
  let out='',err='';proc.stdout.on('data',x=>out+=x);proc.stderr.on('data',x=>err+=x);proc.stdin.end(args[0]==='trust'?'yes\n':'');
  assert.equal((await once(proc,'close'))[0],0,err+' '+out);
  return out;
}
const usage={input_tokens:100,output_tokens:5,input_tokens_details:{cached_tokens:30}};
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
    assert.deepEqual(schema.required,['command']); assert.equal(schema.properties.timeout_s.maximum,86400);
    assert.equal(first.output_config?.effort || first.reasoning_effort || first.reasoning?.effort,'high');
    const text=JSON.stringify(second.input || second.messages);
    assert.ok(text.includes('[harness] turn 1') && text.includes('min elapsed') && text.includes('test'));
    assert.ok(!text.includes('raw fixture'));assert.ok(text.includes(pixel));
    if(api!=='responses') assert.ok(text.includes('signed'));
    if(api==='anthropic') assert.equal(first.headers['anthropic-version'],'2023-06-01');
    const meta=read(dir,'.state/meta.json');assert.equal(meta.input_tokens,200);
    const expected={responses:0.00196,anthropic:0.000792,chat:0.000772};
    assert.ok(Math.abs(meta.cost_usd-expected[api])<1e-10,api+' '+meta.cost_usd);
    assert.equal(meta.context_edits,1);assert.ok(Array.isArray(read(dir,'transcript.json')));
    assert.equal(events.filter(e=>e.type==='tool_start').length,api==='responses'?2:1);
  }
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
  const frozen=JSON.stringify(requests.at(-1).input);
  assert.ok(frozen.includes('shortened')&&frozen.includes('raw fixture')&&!frozen.includes('[harness]'));
  assert.equal(answers.length,0);
  console.log('Paper profile, native images and transcripts, billing, rollback and fixed control passed.');
} finally {server.closeAllConnections();server.close();fs.rmSync(cwd,{recursive:true,force:true,maxRetries:4});}
