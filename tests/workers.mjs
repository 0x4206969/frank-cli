// Exercise the real coordinator, two independent frank sessions and Git worktrees offline.
import assert from 'node:assert/strict';
import {spawn,execFileSync} from 'node:child_process';
import {once} from 'node:events';
import fs from 'node:fs';
import path from 'node:path';
import http from 'node:http';
import os from 'node:os';
import {fileURLToPath} from 'node:url';
const root = fs.mkdtempSync(path.join(os.tmpdir(),'frank workers '));
const repo = path.join(root,'repo'), home = path.join(root,'data');
fs.mkdirSync(repo); fs.mkdirSync(home);
const git = (...args) => execFileSync('git',args,{cwd:repo,windowsHide:true});
const waiting = [];
let requests = 0;
const answer = (res,item) => {
  const frames = [{type:'response.output_item.done',output_index:0,item},
    {type:'response.completed',response:{status:'completed',usage:{input_tokens:10,output_tokens:2}}}];
  res.writeHead(200,{'Content-Type':'text/event-stream'});
  res.end(frames.map(x=>'data: '+JSON.stringify(x)+'\r\n\r\n').join(''));
};
const server = http.createServer(async (req,res)=>{
  let raw=''; for await (const chunk of req) raw+=chunk;
  assert.equal(req.headers.authorization,undefined);
  requests++;
  if (JSON.parse(raw).input.some(x=>x.type==='function_call_output')) {
    answer(res,{type:'message',role:'assistant',content:[{type:'output_text',text:'done'}]});
  } else {
    waiting.push(res); // Neither worker can finish until both have started.
    if(waiting.length===2) for(const r of waiting) answer(r,{type:'function_call',name:'bash',call_id:'edit',
      arguments:JSON.stringify({command:'echo worker > overlap.txt'})});
  }
});
server.listen(0,'127.0.0.1'); await once(server,'listening');
try {
  git('init','-q'); git('-c','user.name=fixture','-c','user.email=test@example.invalid','-c','commit.gpgSign=false','commit','--allow-empty','-qm','fixture');
  fs.writeFileSync(path.join(home,'settings.json'),JSON.stringify({api_base:`http://127.0.0.1:${server.address().port}/v1`}));
  const env = {...process.env,FHWIN_HOME:home,OPENAI_API_KEY:'',TMP:root,TEMP:root,
    WORKER_SCRIPT:fileURLToPath(new URL('../parallel.ps1',import.meta.url)),TEST_CLI:path.resolve(process.argv[2])};
  delete env.FHWIN_WORKER;
  const child=spawn('powershell.exe',['-NoProfile','-NonInteractive','-ExecutionPolicy','RemoteSigned','-Command',
    `& $env:WORKER_SCRIPT -Frank $env:TEST_CLI -Tasks @('left','right') -AllowHostExec -DeadlineSeconds 35`],{env,cwd:repo,windowsHide:true});
  let log=''; for(const stream of [child.stdout,child.stderr]) stream.on('data',x=>log+=x);
  const [code]=await once(child,'close');
  assert.equal(code,0,log); assert.equal(requests,4);
  assert.match(log,/Overlapping files: 1/);
  assert(!fs.existsSync(path.join(repo,'overlap.txt')));
  const run=fs.readdirSync(root).find(x=>fs.existsSync(path.join(root,x,'summary.json')));
  const report=JSON.parse(fs.readFileSync(path.join(root,run,'summary.json')));
  assert.equal(report.totals.input,40); assert.equal(report.totals.output,8);
  assert.equal(new Set(report.workers.map(w=>w.session)).size,2);
} finally { server.close(); fs.rmSync(root,{recursive:true,force:true,maxRetries:5}); }
