// Real CLI, real Git Bash, synthetic Responses service. No external API or credentials.
import {expectedPrompt} from './prompt.mjs';
import {createHash} from 'node:crypto';
import assert from "node:assert/strict";
import {spawn} from "node:child_process";
import {once} from "node:events";
import * as fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import {setTimeout as delay} from "node:timers/promises";

const exe = path.resolve(process.argv[2]);
const root = fs.mkdtempSync(path.join(os.tmpdir(), "frank CLI Ω "));
const project = path.join(root, "test project");
const home = path.join(root, "private data");
fs.mkdirSync(project);
const key = "synthetic-only-do-not-copy";
const requests = [];
const queue = [];
let serverError;

const service = http.createServer(async (req, res) => {
  try {
    let raw = "";
    req.setEncoding("utf8");
    for await (const chunk of req) raw += chunk;
    assert.equal(req.method, "POST");
    assert.equal(req.url, "/v1/responses");
    assert.equal(req.headers.authorization, undefined);
    assert.ok(!raw.includes(key));
    const data = JSON.parse(raw);
    assert.equal(data.store, false);
    assert.match(data.prompt_cache_key,/^[a-f0-9]{32}$/);
    assert.equal(req.headers.session_id,data.prompt_cache_key.replace(
      /^(.{8})(.{4})(.{4})(.{4})(.{12})$/, "$1-$2-$3-$4-$5"));
    if (data.tools.length === 0) {
      assert.deepEqual(data.tools, []);
      // Microsoft runtime/compaction.py SYSTEM, never the main interactive instructions.
      assert.equal(createHash('sha256').update(data.instructions).digest('hex'),
        'c37b545b3a3af957cccc694ee5195b5f3b8e9fbeaabe2ef1edc42ca9a975c5dc');
      assert.equal(data.max_output_tokens, 16384);
      assert.match(data.input[0].content[0].text, /^<conversation>\n[\s\S]*\n<\/conversation>\n\n/);
      assert.match(data.input[0].content[0].text, /Produce a concise checkpoint|Summarize the beginning of this user task/);
    } else {
      assert.deepEqual(data.tools.map(t => t.name), ["bash"]);
      assert.ok(!data.tools[0].strict);
    }
    requests.push(data);
    assert.ok(queue.length, "Unexpected extra model request");
    await queue.shift()(data, res);
  } catch (e) {
    serverError = e;
    if (!res.headersSent) res.writeHead(400);
    res.end();
  }
});
service.listen(0, "127.0.0.1");
await once(service, "listening");
const base = "http://127.0.0.1:" + service.address().port + "/v1";
const flags = ["--api-base", base, "--allow-host-exec"];

function start(args, input = "") {
  const child = spawn(exe, args, {
    cwd: project, windowsHide: true,
    env: {...process.env, FHWIN_HOME: home, OPENAI_API_KEY: key}
  });
  let stdout = "", stderr = "";
  child.stdout.setEncoding("utf8").on("data", data => stdout += data);
  child.stderr.setEncoding("utf8").on("data", data => stderr += data);
  child.stdin.end(input);
  const completed = once(child, "close").then(([code]) => {
    if (serverError) throw serverError;
    return {code, stdout, stderr};
  });
  return {child, completed};
}
async function run(args, expected = 0, input = "") {
  const r = await start(args, input).completed;
  assert.equal(r.code, expected, JSON.stringify(r));
  assert.ok(!r.stdout.includes(key) && !r.stderr.includes(key));
  return r;
}
const call = (id, command) => ({
  type: "function_call", status: "completed", call_id: id, name: "bash",
  arguments: JSON.stringify({command})
});
const reply = text => ({
  type: "message", role: "assistant", content: [{type: "output_text", text, annotations: []}]
});
const usage = {input_tokens: 101, output_tokens: 9, input_tokens_details: {cached_tokens: 50}};
const sse = packet => "data: " + JSON.stringify(packet) + "\r\n\r\n";
function answer(...items) {
  queue.push(async (_, res) => {
    res.writeHead(200, {"Content-Type": "text/event-stream"});
    const frames = items.map((item, output_index) => sse({type: "response.output_item.done", item, output_index}));
    if (items[0]?.call_id === "preview_fail") {
      // Replay one indexed command and stream a public summary in pieces.
      frames.splice(1,0,frames[0]);
      frames.unshift(sse({type:"response.reasoning_summary_part.added"}),
        sse({type:"response.reasoning_summary_text.delta",delta:"**Fixture"}),
        sse({type:"response.reasoning_summary_text.delta",delta:" title**"}),
        sse({type:"response.reasoning_summary_text.done",text:"**Fixture title**\n\nFixture detail"}),
        sse({type:"response.reasoning_summary_part.done"}),
        sse({type:"response.reasoning_summary_part.added"}),
        sse({type:"response.reasoning_summary_text.delta",delta:"Plain text ".repeat(12) + "FULL_END"}),
        sse({type:"response.reasoning_summary_part.done"}));
    }
    if (items[0]?.type === "message")
      frames.unshift(sse({type: "response.output_text.delta", delta: items[0].content[0].text}));
    frames.push(sse({type: "response.completed", response: {status: "completed", usage}}));
    const bytes = Buffer.from(frames.join(""));
    for (let i = 0; i < bytes.length; i += 13) res.write(bytes.subarray(i, i + 13));
    res.end();
  });
}
function lastSession() {
  const files = fs.readdirSync(path.join(home, "sessions"));
  return files.map(id => path.join(home, "sessions", id))
    .sort((a,b) => fs.statSync(path.join(b, "session.json")).mtimeMs - fs.statSync(path.join(a, "session.json")).mtimeMs)[0];
}
function read(file) { return fs.readFileSync(file, "utf8"); }
const lines = data => data.trim().split("\n").map(line => JSON.parse(line));

try {
  assert.ok(JSON.parse((await run(["doctor", "--json"])).stdout).bash.endsWith("/bin/bash.exe"));
  assert.equal(JSON.parse((await run(["/status", "--json"])).stdout).mode, "environment");
  await run(["/login", "openai"], 2, key);
  await run([...flags, "-p", "  /login " + key], 2);
  assert.equal(fs.readdirSync(path.join(home, "sessions")).length, 0);
  await run(["--api-base", base, "-p", "denied"], 2);
  assert.equal(requests.length, 0);
  fs.writeFileSync(path.join(project, "AGENTS.md"), "PRIVATE_PROJECT_INSTRUCTIONS");
  answer(reply("OLD_MARKER"));
  const seed = lines((await run([...flags, "--json", "-p", "seed"])).stdout);
  const firstMeter = seed.find(e => e.type === "meter");
  assert.ok(Number.isInteger(firstMeter.round_ms) && firstMeter.round_ms >= 0);
  assert.equal(firstMeter.task_ms, firstMeter.round_ms);
  assert.equal(firstMeter.session_ms, undefined);
  assert.match(firstMeter.message, /s task \| \d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2} UTC$/);
  assert.ok(!seed.some(e => ["snapshot", "workspace"].includes(e.type) || e.action?.startsWith("workspace_")));
  assert.ok(!fs.existsSync(path.join(home,"workspaces")), "text alone must not open the project snapshot store");
  const dir = lastSession();
  const id = path.basename(dir);
  const file = path.join(dir, "transcript.json");
  assert.equal(requests[0].input[0].content[0].text,"seed");

  assert.equal(requests[0].instructions,expectedPrompt(dir));
  assert.deepEqual(requests[0].reasoning,{effort:'high'});
  assert.equal(requests[0].prompt_cache_key,id);
  assert.equal(requests[0].parallel_tool_calls,true);
  assert.equal(read(path.join(dir,"prompt.md")),expectedPrompt(dir));
  assert.match(requests[0].tools[0].description,/Git for Windows/);
  assert.deepEqual(requests[0].tools[0].parameters.required,["command"]);
  // Frozen prompts, even custom content with placeholder lookalikes, must survive resume.
  const custom = "saved instructions {transcript_path} {image_part} Ω\n";
  fs.writeFileSync(path.join(dir,"prompt.md"),custom);

  // The host exports a prefix. Bash edits it while the new model output is in flight.
  answer(call("call_1", [
    "test -z \"$OPENAI_API_KEY\" || exit 17",
    "echo one >> count.txt",
    "sed -i 's/OLD_MARKER/NEW_MARKER/g' \"$FREEHAND_SESSION/transcript.json\""
  ].join("\n")));
  answer(reply("done Ω"));
  const edited = await run([...flags, "-c", "-p", "-"], 0, "edit me Ω");
  assert.equal(edited.stdout, "done Ω\n");
  assert.equal(requests.at(-1).instructions,custom);
  assert.equal(requests.at(-1).prompt_cache_key,id);
  assert.equal(read(path.join(dir,"prompt.md")),custom);
  let items = requests.at(-1).input;
  const messages = items.filter(i => i.type === "message");
  assert.ok(JSON.stringify(messages).includes("NEW_MARKER"));
  assert.ok(!JSON.stringify(messages).includes("OLD_MARKER"));
  assert.equal(items.filter(i => JSON.stringify(i).includes("edit me Ω")).length, 1);
  assert.equal(items.filter(i => i.type === "function_call" && i.call_id === "call_1").length, 1);
  assert.match(items.find(i => i.type === "function_call_output" && i.call_id === "call_1").output, /exit 0/);
  assert.equal(items.filter(i => JSON.stringify(i).includes("[harness] turn 2 ")).length, 1);
  assert.equal(read(path.join(project, "count.txt")).trim(), "one");

  answer(call("call_2", "cat count.txt"), call("call_3", "printf second"));
  answer(reply("one line Ω"));
  const again = await run([...flags, "--resume", id.slice(0, 10), "--json", "-p", "Read the count"]);
  const events = lines(again.stdout);
  const rounds = events.filter(e => e.type === "meter");
  assert.equal(rounds.length, 2);
  assert.equal(rounds[0].task_ms, rounds[0].round_ms);
  assert.equal(rounds[1].task_ms, rounds[0].round_ms + rounds[1].round_ms);
  assert.equal(events.at(-1).summary, "one line Ω");
  assert.equal(events.filter(e => e.type === "result").length, 1);
  assert.deepEqual(events.filter(e => e.type === "tool_start").map(e => e.call_id), ["call_2", "call_3"]);
  assert.match(events.find(e => e.type === "tool_end").result, /^one/);
  assert.equal(events.find(e => e.type === "workspace").files, 0);
  assert.ok(events.find(e => e.type === "snapshot").id);
  const actions = events.filter(e => e.type === "timing");
  const summary = events.find(e => e.type === "timing_summary");
  assert.equal(actions.filter(e => e.action === "workspace_before").length, 1);
  const checkpoint = actions.findIndex(e => e.action === "workspace_before");
  assert.ok(actions.findIndex(e => e.action === "provider") < checkpoint);
  assert.ok(checkpoint < actions.findIndex(e => e.action === "bash"));
  assert.equal(actions.at(-1).action, "workspace_after");
  const dashboard = JSON.parse((await run(["performance", "--resume", id, "--json"])).stdout);
  assert.equal(dashboard.submissions, 3);
  assert.equal(dashboard.actions.find(a => a.action === "bash").count, 3);
  assert.equal(dashboard.cached_tokens, 250);
  assert.equal(dashboard.slowest.length, 5);
  assert.equal(summary.status, "done");
  let end = 0;
  for (const [i, step] of actions.entries()) {
    assert.equal(step.seq, i + 1);
    assert.equal(step.submission, summary.submission);
    assert.ok(step.start_us >= end && step.duration_us >= 0);
    end = step.start_us + step.duration_us;
  }
  assert.ok(end <= summary.duration_us);
  assert.equal(summary.duration_us, summary.provider_us + summary.backoff_us + summary.bash_us + summary.local_us);
  assert.equal(summary.slowest_us, Math.max(...actions.map(e => e.duration_us)));
  assert.deepEqual(actions.filter(e => e.action === "bash").map(e => e.call_id), ["call_2", "call_3"]);
  for (const step of actions.filter(e => e.action === "bash")) {
    assert.equal(step.exit_code, 0);
    assert.ok(step.process_us > 0 && step.process_us <= step.duration_us);
    assert.ok(step.first_output_us <= step.duration_us);
  }
  const model = actions.filter(e => e.action === "provider");
  assert.equal(model.length, 2);
  assert.ok(model[1].first_byte_us <= model[1].first_text_us && model[1].first_text_us <= model[1].duration_us);
  assert.equal(model[1].first_text_us + model[1].after_first_text_us, model[1].duration_us);
  assert.ok(!("first_text_us" in model[0]));
  const stats = JSON.parse((await run(["context", "--resume", id, "--json"])).stdout);
  assert.equal(stats.session, id);
  assert.equal(stats.categories["tool outputs"].items, 3);
  assert.equal(stats.paired, true);
  assert.equal(stats.edits, 1);
  assert.ok(stats.item_bytes > 0);
  assert.equal(stats.trim_candidates, 0);
  assert.equal(stats.trim_prefix_items, stats.items);
  assert.equal(stats.trim_prefix_bytes, stats.item_bytes);
  const trace = read(path.join(dir, "log/timeline.jsonl"));
  assert.ok(!trace.includes("cat count.txt") && !trace.includes("one line Ω") && !trace.includes("Read the count"));
  const replay = await run(["timeline", "--resume", id.slice(0, 8), "--json"]);
  assert.deepEqual(lines(replay.stdout), lines(trace));
  assert.equal(lines(trace).filter(e => e.type === "timing_summary").length, 3);
  const report = await run(["timeline"]);
  assert.match(report.stdout, /Slowest: /);
  assert.match(report.stdout, /first text/);
  assert.match(report.stdout, /bash t004_c2.txt/);
  assert.equal(JSON.parse(read(path.join(dir, ".state/meta.json"))).turn, 5);
  assert.equal(JSON.parse(read(path.join(dir, ".state/meta.json"))).cost_known, false);
  assert.equal((await run(["sessions"])).stdout.trim(), id);
  await run(["--allow-host-exec", "--resume", id, "-p", "mismatched provider"], 2);

  fs.writeFileSync(file, "malformed");
  answer(reply("history recovered"));
  await run([...flags, "-c", "-p", "recover"]);
  assert.ok(read(file).includes("NEW_MARKER"));

  const saved = lines((await run(["history", "--resume", id, "--json"])).stdout);
  assert.deepEqual(saved.map(r => r.task), ["seed", "edit me Ω", "Read the count", "recover"]);
  assert.equal(saved[0].reply, "OLD_MARKER"); // independent of transcript edits
  assert.equal(saved[2].reply, "one line Ω");
  assert.equal(saved[2].workspace.before,events.find(e=>e.type==="snapshot").id);
  assert.equal(saved[2].workspace.after,events.find(e=>e.type==="workspace").after);
  assert.equal(saved[2].workspace.changed_files,0);
  assert.ok(!JSON.stringify(saved).includes("Working directory:"));
  const hits = lines((await run(["history", "search", "one line Ω", "--json"])).stdout);
  assert.equal(hits[0].session, id);
  assert.equal(hits[0].exchange, 3);
  assert.deepEqual(hits[0].workspace,saved[2].workspace);
  assert.match(hits[0].snippet, /one line Ω/);
  assert.equal((await run(["history", "search", '" OR "', "--json"])).stdout, "");
  const change = JSON.parse(read(file));
  change.items[0].content[0].text = "REJECT_ME";
  fs.writeFileSync(file, JSON.stringify(change));
  queue.push((_, res) => {
    res.writeHead(400, {"Content-Type": "application/json"});
    res.end(JSON.stringify({error: {type: "invalid_request_error", param: "input[0].content",
      message: "Invalid input[0].content"}}));
  });
  answer(reply("reverted"));
  await run([...flags, "-c", "-p", "reject this edit"]);
  assert.ok(!read(file).includes("REJECT_ME"));
  assert.equal(requests.at(-1).input.filter(i => JSON.stringify(i).includes("reject this edit")).length, 1);

  // A dropped stream must not run even a completely delivered function_call.
  queue.push((_, res) => {
    res.writeHead(200, {"Content-Type": "text/event-stream"});
    res.end(sse({type:"response.reasoning_summary_text.delta",delta:"INTERRUPTED_PREVIEW"}) +
      sse({type:"response.reasoning_summary_part.done"}) +
      sse({type: "response.output_item.done", output_index: 0, item: call("lost", "touch must-not-exist")}));
  });
  answer(reply("Recovered after EOF"));
  const dropped = await run([...flags, "-c", "-p", "simulate drop"]);
  assert.equal(dropped.stdout, "Recovered after EOF\n");
  assert.deepEqual(requests.at(-2),requests.at(-1));
  assert.ok(!read(path.join(dir,"log/journal.jsonl")).includes("INTERRUPTED_PREVIEW"));
  const failureTrace = lines(read(path.join(dir, "log/timeline.jsonl")));
  assert.equal(failureTrace.at(-1).status, "done");
  assert.deepEqual(failureTrace.filter(e => e.action === "provider").slice(-2).map(e=>e.status),["retry","ok"]);
  assert.equal(fs.existsSync(path.join(project, "must-not-exist")), false);

  // Kill our own test client after its command takes effect. No replay on resume.
  answer(call("in_flight", "echo once >> crash.txt; sleep 40"));
  const running = start([...flags, "-c", "-p", "test interruption"]);
  try {
    for (let n = 0; n < 300 && !fs.existsSync(path.join(project, "crash.txt")); ++n) await delay(50);
    assert.ok(fs.existsSync(path.join(project, "crash.txt")));
    const busy = await run([...flags, "--resume", id, "-p", "busy"], 2);
    assert.match(busy.stderr, /busy/);
  } finally {
    running.child.kill();
    await running.completed;
  }
  answer(reply("safe resume"));
  await run([...flags, "-c", "-p", "recover after crash"]);
  const repaired = requests.at(-1).input.find(i => i.type === "function_call_output" && i.call_id === "in_flight");
  assert.match(repaired.output, /interrupted/);
  assert.equal(read(path.join(project, "crash.txt")).trim(), "once");

  await run(["trust"], 0, "yes\n");
  // Parents only up to the nearest Git root, per-folder CLAUDE fallback,
  // personal instructions first. Never modify the actual system prompt.
  fs.mkdirSync(path.join(root,".git"));
  fs.writeFileSync(path.join(home,"AGENTS.md"),"PERSONAL_MARKER");
  fs.writeFileSync(path.join(root,"CLAUDE.md"),"ROOT_MARKER");
  fs.writeFileSync(path.join(project,"CLAUDE.md"),"SHADOWED_MARKER");
  // Neither trust nor a configured MCP server may change a user's prompt.
  await run(["mcp","add","fixture","--",process.execPath]);
  for (const [extra,task] of [[[],"trusted task"],[["-c"],"resumed task"]]) {
    answer(reply("trusted"));
    await run(["--api-base",base,...extra,"-p",task]);
    const request = requests.at(-1);
    assert.equal(request.instructions,expectedPrompt(lastSession()));
    assert.equal(request.input.at(-1).content[0].text,task);
    assert.doesNotMatch(JSON.stringify(request.input),/PERSONAL_MARKER|ROOT_MARKER|PRIVATE_PROJECT_INSTRUCTIONS|MCP servers:|Working directory:/);
  }
  await run(["mcp","remove","fixture"]);
  answer(reply("explicit project context"));
  await run(["--api-base", base, "--project-context", "-p", "trusted task"]);
  const trusted = requests.at(-1).input[0].content[0].text;
  assert.match(trusted,/PERSONAL_MARKER[\s\S]*ROOT_MARKER[\s\S]*PRIVATE_PROJECT_INSTRUCTIONS[\s\S]*trusted task/);
  assert.doesNotMatch(trusted,/SHADOWED_MARKER/);
  assert.equal(requests.at(-1).instructions,expectedPrompt(lastSession()));
  answer(reply("no project context"));
  await run(["--api-base",base,"--no-project-context","-p","raw task"]);
  assert.equal(requests.at(-1).input[0].content[0].text,"raw task");
  assert.equal(requests.at(-1).instructions,expectedPrompt(lastSession()));
  fs.rmdirSync(path.join(root,".git"));
  fs.unlinkSync(path.join(home,"AGENTS.md"));
  fs.unlinkSync(path.join(root,"CLAUDE.md"));
  fs.unlinkSync(path.join(project,"CLAUDE.md"));

  // On resume, use a measured request plus its new suffix. The per-model
  // override wins and the summary is a tool-free call, not a new task.
  const settings = path.join(home,"settings.json");
  fs.writeFileSync(settings,JSON.stringify({compaction:{enabled:true,threshold_tokens:50000,
    model_overrides:{"openai-responses/gpt-5.4":{threshold_tokens:120,keep_recent_tokens:1}}}}));
  answer(reply("old result "+"x".repeat(5000)));
  await run([...flags,"-p","start context test"]);
  answer(reply("saved summary")); answer(reply("after shrink"));
  await run([...flags,"-c","-p","keep this"]);
  assert.equal(requests.at(-2).tools.length,0);
  assert.match(requests.at(-1).input[0].content[0].text,/saved summary/);
  assert.equal(requests.at(-1).input.at(-1).content[0].text,"keep this");
  fs.writeFileSync(settings,JSON.stringify({compaction:{enabled:"yes"}}));
  await run([...flags,"-p","bad policy"],2);
  fs.unlinkSync(settings);
  await run(["untrust"]);
  await run(["--api-base", base, "-p", "denied again"], 2);

  // An unrelated interrupted session cannot prevent selecting a healthy session.
  const damaged = path.join(home, "sessions", "0".repeat(32));
  fs.mkdirSync(damaged);
  fs.writeFileSync(path.join(damaged, "session.json"), "{truncated");
  assert.ok((await run(["sessions"])).stdout.includes(id));

  // Transient errors may retry before issuing tools. Never log server diagnostics.
  queue.push((_, res) => {
    res.writeHead(429, {"Content-Type": "application/json", "Retry-After": "0"});
    res.end(JSON.stringify({error: {message: key}}));
  });
  queue.push((_, res) => {
    res.writeHead(200, {"Content-Type": "application/json"});
    res.end(JSON.stringify({status:"completed", output:[reply("recovered")], usage}));
  });
  const retry = await run([...flags, "--json", "--prices", "10,1,20", "-p", "test retry"]);
  const retryEvents = lines(retry.stdout);
  assert.equal(retryEvents.at(-1).summary, "recovered");
  const wait = retryEvents.find(e => e.action === "backoff");
  const retried = retryEvents.filter(e => e.action === "provider");
  assert.deepEqual(retried.map(e => e.status), ["retry", "ok"]);
  assert.deepEqual(retried.map(e => e.attempt), [1, 2]);
  assert.equal(wait.planned_ms, 0, "honor an explicit Retry-After of zero");
  const total = retryEvents.find(e => e.type === "timing_summary");
  assert.equal(total.net_us, total.duration_us - wait.duration_us);
  assert.equal(wait.http_status,429);
  assert.equal(total.paper_net_us, total.duration_us - wait.duration_us);
  assert.equal(total.paper_exec_us, total.paper_net_us - total.provider_us);
  assert.equal(total.provider_us, retried[0].duration_us + retried[1].duration_us);
  assert.equal(retryEvents.filter(e => e.type === "retry").length, 1);
  assert.ok(retryEvents.find(e => e.type === "meter").message.includes("$0.00 | "));
  const retrySession = retryEvents.find(e => e.type === 'session').directory;
  assert.equal(JSON.parse(read(path.join(retrySession,'.state/meta.json'))).cost_usd, 0.000740);

  // A 200 stream can fail before its first text, even after proposing a call.
  const failStream = (error, prefix="") => queue.push((_,res) => {
    res.writeHead(200,{"Content-Type":"text/event-stream"});
    res.end(prefix + sse({type:"response.failed",response:{status:"failed",error}}));
  });
  failStream({message:key},sse({type:"response.output_item.done",output_index:0,
    item:call("discard","echo failed > must-not-exist")}));
  queue.push((_,res)=>{
    res.writeHead(503,{"Content-Type":"application/json","Retry-After":"0"});
    res.end(JSON.stringify({error:{code:"server_error",message:key}}));
  });
  failStream({code:"server_error",message:key,retry_after_ms:1});
  answer(reply("stream recovered"));
  const reconnect = lines((await run([...flags,"--json","-p","recover failed stream"])).stdout);
  assert.equal(reconnect.at(-1).summary,"stream recovered");
  assert.deepEqual(reconnect.filter(e=>e.type==="retry").map(e=>[e.layer,e.attempt]),
    [["stream",1],["request",1],["stream",2]]);
  for (const body of requests.slice(-4)) assert.deepEqual(body,requests.at(-1));
  assert.equal(fs.existsSync(path.join(project,"must-not-exist")),false);
  for (const code of ["invalid_request_error","insufficient_quota","server_overloaded"]) {
    const before=requests.length;
    failStream({code,message:key});
    await run([...flags,"-p","permanent failure"],1);
    assert.equal(requests.length,before+1);
  }
  failStream({code:"server_error",message:key},sse({type:"response.output_text.delta",delta:"partial"}));
  const partial=await run([...flags,"-p","partial reply"],1);
  assert.match(partial.stderr,/Not retried after partial assistant text/);
  for(let n=0;n<6;n++) failStream({code:"server_error",message:key,retry_after_ms:0});
  const exhausted=lines((await run([...flags,"--json","-p","stop after five"],1)).stdout);
  assert.equal(exhausted.filter(e=>e.type==="retry").length,5);
  assert.match(exhausted.at(-1).summary,/Stopped after 5 stream retries/);
  await run([...flags, "--thinking", "invalid", "-p", "rejected"], 2);
  answer(reply("selected"));
  await run([...flags, "--thinking", "high", "--model", "demo", "-p", "test settings"]);
  assert.deepEqual(requests.at(-1).reasoning, {effort: "high"});
  assert.equal(requests.at(-1).model, "demo");
  answer(reply("resumed"));
  await run([...flags, "-c", "-p", "remember effort"]);
  assert.deepEqual(requests.at(-1).reasoning, {effort: "high"});
  answer(reply("automatic"));
  await run([...flags, "-c", "--thinking", "default", "-p", "reset effort"]);
  assert.deepEqual(requests.at(-1).reasoning,{effort:"medium"});

  answer(call("failed_command", "echo test; exit 7"), {...call("timeout", ""),
    arguments: JSON.stringify({command: "sleep 4", timeout_s: 1})});
  answer(reply("checked failure paths"));
  const outcomes = lines((await run([...flags, "--json", "-p", "test tool timing statuses"])).stdout)
    .filter(e => e.action === "bash");
  assert.deepEqual(outcomes.map(e => e.status), ["nonzero", "timeout"]);
  assert.equal(outcomes[0].exit_code, 7);
  assert.ok(outcomes[1].duration_us >= 950000);

  const badBash = await run(["doctor", "--bash", "bash.exe"], 2);
  assert.match(badBash.stderr, /Git for Windows/);

  if (process.argv[3]) {
    answer(call("break", "echo ready > ctrl-marker; sleep 40"));
    const driver = spawn(path.resolve(process.argv[3]), [exe, base], {
      cwd: project, windowsHide: true, stdio: "inherit",
      env: {...process.env, FHWIN_HOME: home, OPENAI_API_KEY: key}
    });
    const [exit] = await once(driver, "close");
    assert.equal(exit, 0, "Console interrupt test failed");
    const interrupted = lastSession();
    assert.equal(JSON.parse(read(path.join(interrupted, ".state/meta.json"))).status, "interrupted");
    const aborted = lines(read(path.join(interrupted, "log/timeline.jsonl")));
    assert.equal(aborted.find(e => e.action === "bash").status, "interrupted");
    assert.equal(aborted.at(-1).status, "interrupted");
    const transcript = JSON.parse(read(path.join(interrupted, "transcript.json")));
    assert.equal(transcript.items.filter(i => i.type === "function_call_output" && i.call_id === "break").length, 1);
  }

  if (process.argv[4]) {
    const beforeConsole = requests.length;
    answer(call("preview_fail", "exit 1"), call("preview_edit", "echo PREVIEW_RESULT; echo test >preview.txt"));
    answer(reply("**STREAM_SUCCESS** " + "old detail ".repeat(90)));
    answer(reply("RESUME_SUCCESS"));
    answer(reply("THIRD_SUCCESS"));
    answer(reply("SYNTHETIC_HANDOFF"));
    answer(reply("AFTER_SUCCESS"));
    queue.push(async (_, res) => {
      res.writeHead(200, {"Content-Type": "text/event-stream"});
      res.write(sse({type: "response.output_text.delta", delta: "WAITING_STREAM\n"}));
      // The client must close this stream on Ctrl+C without a completed frame.
    });
    answer(call("interactive_stop", "echo ready > working-marker; sleep 40"));
    answer(call("interactive_finish", "echo LIVE_PREVIEW; echo ready > finishing-marker; until test -f finish-turn; do sleep 0.1; done"));
    answer(reply("RECOVERED"));
    answer(reply("FIRST_ANSWER"));
    answer(reply("SECOND_ANSWER"));
    const driver = spawn(path.resolve(process.argv[4]), [exe, base], {
      cwd: project, windowsHide: true, stdio: "inherit"
    });
    const [exit] = await once(driver, "close");
    assert.equal(exit, 0, "Interactive preference test failed");
    assert.equal(requests.length - beforeConsole, 12, "Only submitted prompts should trigger requests");
    const consoleTurns = requests.slice(beforeConsole, beforeConsole + 6);
    assert.equal(consoleTurns[1].input.filter(i => i.type === "function_call_output" && i.call_id === "preview_fail").length,1);
    assert.ok(!JSON.stringify(consoleTurns[1].input).includes("Fixture detail"));
    const recovered = requests.at(-3).input;
    for (const [offset, priorReply, prompt] of [[-2, "RECOVERED", "queued one"], [-1, "FIRST_ANSWER", "queued\ntwo"]]) {
      const input = requests.at(offset).input.filter(item => ["assistant", "user"].includes(item.role));
      assert.equal(input.at(-2).role, "assistant");
      assert.equal(input.at(-2).content[0].text, priorReply);
      assert.equal(input.at(-1).role, "user");
      assert.equal(input.at(-1).content[0].text, prompt);
    }
    assert.deepEqual(recovered.filter(item => item.role === "user").slice(-4).map(item => item.content[0].text),
      ["stall", "draft\ntest!", "next", "steer now"]);
    assert.equal(recovered.filter(item => item.type === "function_call_output" &&
      item.call_id === "interactive_stop" && item.output.includes("interrupted")).length, 1);
    const first = consoleTurns.at(-6), resumed = consoleTurns.at(-4);
    assert.ok(first.input.some(item => item.content?.[0]?.text?.includes("line one\nline two\n\n/quit\n\tlast line")));
    assert.deepEqual(first.tools[0].parameters.required,["command","description"]);
    assert.equal(resumed.instructions,"saved console fixture");
    assert.equal(consoleTurns.at(-3).instructions,first.instructions);
    // The test driver creates a private session. Only its path varies in the pinned base prompt.
    const session = first.instructions.match(/Your editable context is stored in (.+)\/transcript\.json\./);
    assert.ok(session);
    assert.equal(first.instructions, expectedPrompt(session[1]));
    assert.equal(consoleTurns[1].instructions,first.instructions);
    const compacted = consoleTurns.at(-1);
    assert.equal(first.instructions,compacted.instructions);
    assert.ok(compacted.input[0].content[0].text.includes("SYNTHETIC_HANDOFF"));
    assert.ok(!JSON.stringify(compacted.input).includes("old detail"));
    assert.ok(JSON.stringify(compacted.input).includes("RESUME_SUCCESS"));
    assert.ok(JSON.stringify(compacted.input).includes("THIRD_SUCCESS"));
    assert.deepEqual(consoleTurns.at(-2).tools, []);
    const last = consoleTurns.at(-4);
    assert.equal(last.model, "fixture");
    assert.deepEqual(first.reasoning,{effort:'high',summary:'detailed'});
    assert.deepEqual(last.reasoning,{effort:'high',summary:'detailed'});
    assert.ok(last.input.some(item => item.content?.[0]?.text?.includes("line one\nline two")));
    assert.ok(last.input.some(item => item.content?.[0]?.text?.includes("STREAM_SUCCESS")));
  }
  const previous = read(file);
  const fork = JSON.parse((await run(["branch", "--resume", id, "--json"])).stdout);
  assert.equal(fork.parent, id);
  assert.notEqual(fork.session, id);
  const forkDir = path.join(home, "sessions", fork.session);
  assert.equal(read(path.join(forkDir,"prompt.md")),expectedPrompt(forkDir));
  assert.equal(read(path.join(dir,"prompt.md")),custom);
  assert.deepEqual(JSON.parse(read(path.join(forkDir,"transcript.json"))), JSON.parse(previous));
  answer(reply("isolated reply"));
  await run([...flags,"--resume",fork.session,"-p","branch only question"]);
  assert.equal(read(file), previous);
  const results = lines((await run(["history", "search", "isolated reply", "--json"])).stdout);
  assert.deepEqual(results.map(e => e.session), [fork.session]);
  fs.unlinkSync(path.join(forkDir,"session.json"));
  assert.equal((await run(["history", "search", "isolated reply", "--json"])).stdout, "");
  // Junctions are not included even if an outside path contains a regular file.
  const outside = path.join(root, "outside");
  fs.mkdirSync(outside);
  fs.writeFileSync(path.join(outside,"not-a-project-file"), key);
  fs.symlinkSync(outside, path.join(project,"alias"), "junction");
  answer(call("snapshot_probe", "true"));
  answer(reply("snapshot test"));
  await run([...flags,"-p","ignore junction"]);
  for (const name of fs.readdirSync(home, {recursive: true})) {
    const f = path.join(home, name);
    if (fs.statSync(f).isFile()) assert.ok(!read(f).includes(key), name);
  }
  // The writer holds the lock throughout tool execution. Bash must be able to
  // read the published before checkpoint, never a partial after checkpoint.
  answer(call("ws_probe", "fh-history snapshots --session current --json && printf evidence > observed.txt"));
  answer(reply("workspace probe verified"));
  const probe = lines((await run([...flags,"--json","-p","workspace probe"])).stdout);
  const before = probe.find(e=>e.type==="snapshot").id;
  const output = probe.find(e=>e.type==="tool_end").result;
  assert.ok(output.includes(before), output);
  const observed = probe.find(e=>e.type==="workspace");
  assert.equal(observed.files,1);
  const hit = lines((await run(["history","search","workspace probe verified","--json"])).stdout)[0];
  assert.equal(hit.workspace.after,observed.after);
  assert.equal(JSON.parse((await run(["workspace","show",observed.after,"observed.txt","--json"])).stdout).text,"evidence");
  assert.equal(JSON.parse((await run(["workspace","changes","--session",hit.session,"--json"])).stdout).path,"observed.txt");
  assert.equal(queue.length, 0);
  console.log("CLI end-to-end passed (" + requests.length + " loopback requests).");
} finally {
  service.closeAllConnections();
  service.close();
  fs.rmSync(root, {recursive: true, force: true, maxRetries: 5});
}
