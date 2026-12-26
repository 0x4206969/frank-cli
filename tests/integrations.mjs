// Real CLI, local ACP peer, Responses fixture and two independent MCP transports.
import assert from 'node:assert/strict';
import {spawn, execFile} from 'node:child_process';
import {once} from 'node:events';
import fs from 'node:fs';
import http from 'node:http';
import os from 'node:os';
import path from 'node:path';
import {createInterface} from 'node:readline';
import {promisify} from 'node:util';
import {fileURLToPath} from 'node:url';

const handshake = {protocolVersion:'2025-06-18',capabilities:{tools:{}},serverInfo:{name:'mock',version:'1'}};
const tools = [{name:'echo',description:'fixture',inputSchema:{type:'object'}}];
if (process.argv[2] === 'stdio') {
  for await (const line of createInterface({input:process.stdin})) {
    const {id,method,params} = JSON.parse(line);
    if (!id) continue;
    if (method === 'tools/call' && params.name === 'wait') continue;
    const result = method === 'initialize' ? handshake : method === 'tools/list' ? {tools} :
      {content:[{type:'text',text:`${process.env.TEST_VALUE === '${LOCAL_VALUE}' ? 'literal' : 'expanded'}:${params.arguments.n}`}]};
    console.log(JSON.stringify({jsonrpc:'2.0',id,result}));
  }
  process.exit(0);
}
const exe = path.resolve(process.argv[2]);
const root = fs.mkdtempSync(path.join(os.tmpdir(),'fh integration Ω '));
const home = path.join(root,'home'), cwd = path.join(root,'project');
fs.mkdirSync(cwd);
const env = {...process.env,FRANK_HOME:home,LOCAL_VALUE:'private-server-marker'};
delete env.FHWIN_MCP;
const script = fileURLToPath(import.meta.url);
const exec = (...args) => promisify(execFile)(exe,args,{env,cwd,timeout:15000});
const version = (await exec('--version')).stdout.trim().split(' ')[1];
const requests = [], updates = [], pending = new Map(), steps = [];
let fault, calls = 0;
const service = http.createServer(async (req,res) => {
  try {
    let body = '';
    for await (const chunk of req) body += chunk;
    const data = JSON.parse(body);
    assert.equal(req.headers['user-agent'],`frank/${version}`);
    if (req.url === '/mcp') {
      assert.equal(req.headers['x-fixture'],'private-server-marker');
      if (data.method === 'initialize') {
        assert.deepEqual(data.params.clientInfo,{name:'frank',version});
        res.writeHead(200,{'Content-Type':'application/json','Mcp-Session-Id':'local'});
        res.end(JSON.stringify({jsonrpc:'2.0',id:data.id,result:handshake}));
      } else {
        assert.equal(req.headers['mcp-session-id'],'local');
        if (!data.id) return res.writeHead(202).end();
        calls++;
        res.writeHead(200,{'Content-Type':'text/event-stream'});
        res.write('data: '+JSON.stringify({jsonrpc:'2.0',id:data.id,result:{tools}})+'\r\n\r\n');
      }
      return;
    }
    assert.equal(req.url,'/v1/responses');
    assert.ok(!body.includes('private-server-marker') && !body.includes('${LOCAL_VALUE}'));
    requests.push(data);
    assert.ok(steps.length,'unexpected model request');
    const item = steps.shift();
    res.writeHead(200,{'Content-Type':'text/event-stream'});
    const frame = event => res.write('data: '+JSON.stringify(event)+'\n\n');
    if (item === 'block') return frame({type:'response.output_text.delta',delta:'waiting'});
    if (typeof item === 'string') frame({type:'response.output_text.delta',delta:item});
    frame({type:'response.output_item.done',output_index:0,item:typeof item === 'string' ?
      {type:'message',role:'assistant',content:[{type:'output_text',text:item}]} : item});
    frame({type:'response.completed',response:{status:'completed',usage:{input_tokens:100,output_tokens:8}}});
    res.end();
  } catch(e) {fault=e;res.destroy();}
});
service.listen(0,'127.0.0.1');
await once(service,'listening');
const url = `http://127.0.0.1:${service.address().port}`;
let child, next = 0;
function start() {
  child = spawn(exe,['--api-base',url+'/v1','--allow-host-exec','acp'],{env,cwd,stdio:['pipe','pipe','inherit']});
  child.once("exit",code=>{ if (pending.size) { console.error("ACP exited before response",code); for (const resolve of pending.values()) resolve({error:{code}}); pending.clear(); } });
  createInterface({input:child.stdout}).on('line',line=>{
    const packet=JSON.parse(line);
    if (packet.method === 'session/update') updates.push(packet.params.update);
    else { pending.get(packet.id)(packet); pending.delete(packet.id); }
  });
}
function rpc(method,params,notify=false) {
  const id = notify ? undefined : ++next;
  child.stdin.write(JSON.stringify({jsonrpc:'2.0',id,method,params})+'\n');
  if (!notify) return new Promise(resolve=>pending.set(id,resolve));
}
async function close() {
  child.stdin.end();
  assert.equal((await once(child,'close'))[0],0);
  child = undefined;
}
const wait = async predicate => {
  for (let i=0;i<500;i++) {
    if (fault) throw fault;
    if (predicate()) return;
    await new Promise(r=>setTimeout(r,20));
  }
  assert.fail('Timed out waiting for an ACP event');
};
const timeout = setTimeout(()=>{console.error('timeout',updates.slice(-2),fault);child?.kill();process.exit(1);},50000);
try {
  await exec('mcp','add','web','--url',url+'/mcp','--header','X-Fixture=${LOCAL_VALUE}');
  assert.match((await exec('mcp','tools','web','echo')).stdout,/inputSchema/);
  assert.equal(calls,1);
  await exec('mcp','add','local','--env','TEST_VALUE=${LOCAL_VALUE}','--',process.execPath,script,'stdio');
  assert.match((await exec('mcp','call','local','echo','{"n":22}')).stdout,/expanded:22/);
  await exec('mcp','remove','local');
  start();
  const init = () => rpc('initialize',{protocolVersion:1,clientCapabilities:{}});
  assert.equal((await init()).result.agentCapabilities.loadSession,true);
  const spec = {name:'editor',command:process.execPath,args:[script,'stdio'],env:[{name:'TEST_VALUE',value:'${LOCAL_VALUE}'}]};
  assert.ok((await rpc('session/new',{cwd,mcpServers:[spec,spec]})).error);
  assert.ok((await rpc('session/new',{cwd,mcpServers:[{...spec,name:'web'}]})).error);
  assert.ok((await rpc('session/new',{cwd,mcpServers:Array.from({length:65},(_,i)=>({...spec,name:'server'+i}))})).error);
  assert.equal(fs.readdirSync(path.join(home,'sessions')).length,0);
  const created = await rpc('session/new',{cwd,mcpServers:[spec]});
  assert.ok(created.result,JSON.stringify(created));
  const {sessionId} = created.result;
  const prompt = text => rpc('session/prompt',{sessionId,prompt:[{type:'text',text}]});
  assert.ok((await rpc('session/prompt',{sessionId,prompt:[{type:'audio'}]})).error);
  const bash = (id,command)=>({type:'function_call',name:'bash',call_id:id,arguments:JSON.stringify({command,description:'local fixture'})});
  steps.push(bash('test',`freehand mcp tools web && for n in {1..8}; do freehand mcp call editor echo '{"n":17}' || exit 1; done`),'ok');
  const done = await prompt('test both servers');
  assert.equal(done.result?.stopReason,'end_turn',JSON.stringify(done));
  assert.equal(calls,2);
  assert.deepEqual(requests[0].tools.map(t=>t.name),['bash']);
  assert.ok(!requests[0].instructions.includes('MCP'));
  assert.equal(requests[0].input.length,1);
  assert.equal(requests[0].input[0].content[0].text,'test both servers');
  const out = requests[1].input.find(item=>item.call_id==='test' && item.type==='function_call_output').output;
  assert.equal(out.match(/literal:17/g)?.length,8,out);
  assert.match(out,/echo/);
  assert.ok(updates.some(e=>e.sessionUpdate==='tool_call_update' && e.status==='completed'));
  const gif = 'R0lGODlhAQABAIAAAAAAAP///ywAAAAAAQABAAACAUwAOw==';
  steps.push('image received');
  const attachment = await rpc('session/prompt',{sessionId,prompt:[
    {type:'resource_link',name:'reference',uri:'https://example.invalid/ref'},
    {type:'resource',resource:{uri:'file:///example',text:'embedded text'}},
    {type:'image',mimeType:'image/gif',data:gif}]});
  assert.equal(attachment.result?.stopReason,'end_turn');
  const parts=requests.at(-1).input.at(-1).content;
  assert.match(parts[0].text,/example.invalid[\s\S]*embedded text/);
  assert.equal(parts[1].image_url,'data:image/gif;base64,'+gif);
  steps.push('block');
  const active = prompt('wait');
  await wait(()=>updates.some(e=>e.content?.text==='waiting'));
  assert.equal((await prompt('busy')).error.code,-32000);
  rpc('session/cancel',{sessionId},true);
  assert.equal((await active).result.stopReason,'cancelled');
  steps.push(bash('wait','freehand mcp call editor wait {}'));
  const running = prompt('wait for server');
  await wait(()=>updates.some(e=>e.toolCallId==='wait'));
  await new Promise(r=>setTimeout(r,350));
  rpc('session/cancel',{sessionId},true);
  assert.equal((await running).result.stopReason,'cancelled');
  await close();
  updates.length=0;
  start(); await init();
  assert.ok((await rpc('session/load',{cwd,sessionId:sessionId.slice(0,8),mcpServers:[]})).error);
  assert.ok((await rpc('session/load',{cwd,sessionId,mcpServers:[]})).result);
  assert.equal(calls,2);
  assert.ok(updates.some(e=>e.sessionUpdate==='agent_message_chunk' && e.content.text==='ok'));
  assert.ok(updates.some(e=>e.content?.data===gif));
  steps.push('resumed');
  assert.equal((await prompt('again')).result.stopReason,'end_turn');
  assert.equal(requests.at(-1).input.at(-1).content[0].text,'again');
  await close();
  const saved = path.join(home,'sessions',sessionId);
  for (const name of fs.readdirSync(saved,{recursive:true})) {
    const f = path.join(saved,name);
    if (fs.statSync(f).isFile()) assert.doesNotMatch(fs.readFileSync(f,'utf8'),/private-server-marker|\$\{LOCAL_VALUE\}/);
  }
  if (fault) throw fault;
  console.log('ACP and MCP integration checks passed');
} finally {
  clearTimeout(timeout);
  if (child) {child.kill();await once(child,'close');}
  service.closeAllConnections();service.close();
  fs.rmSync(root,{recursive:true,force:true,maxRetries:5});
}
