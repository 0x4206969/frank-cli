// Task inputs and external oracles. No reference patches or model traffic here.
import {spawnSync} from 'node:child_process';
import fs from 'node:fs';
import path from 'node:path';
import {pathToFileURL} from 'node:url';
import {isDeepStrictEqual} from 'node:util';

// The relevant transitions are in the middle, outside both ends of a 40k preview.
const heartbeat = 'heartbeat ok\n'.repeat(2500);
export const tasks = {
  pagination: {
    prompt: 'Fix page(items, offset, limit) in page.mjs. Offset and limit are nonnegative integers. Return up to limit items starting at offset, without mutating the input. Change only page.mjs.',
    files: {'page.mjs': 'export function page(items, offset, limit) {\n  return items.slice(offset, limit);\n}\n'},
    target: 'page.mjs', fn: 'page',
    preserve: ['first page', 'zero limit', 'past end'],
    cases: [
      ['first page', [[1,2,3],0,2], [1,2]],
      ['middle', [['a','b','c','d'],1,2], ['b','c']],
      ['short last page', [[1,2,3,4],3,2], [4]],
      ['zero limit', [[1,2],1,0], []],
      ['past end', [[1,2],4,1], []],
    ],
  },
  intervals: {
    prompt: 'Implement merge(ranges) in ranges.mjs. Return sorted inclusive integer ranges [start,end], merging overlapping or adjacent ranges. Inputs may be unsorted; do not mutate them. Change only ranges.mjs.',
    files: {'ranges.mjs': 'export function merge(ranges) { throw new Error("not implemented"); }\n'},
    target: 'ranges.mjs', fn: 'merge',
    cases: [
      ['empty', [[]], []],
      ['disjoint', [[[9,10],[1,2]]], [[1,2],[9,10]]],
      ['adjacent', [[[-3,-1],[0,2]]], [[-3,2]]],
      ['nested', [[[1,9],[3,4],[1,9]]], [[1,9]]],
      ['bridge', [[[8,9],[2,4],[4,7],[12,14]]], [[2,9],[12,14]]],
    ],
  },
  routing: {
    prompt: 'Follow the production manifest in deploy/ to the active routes. Set only the orders retry count to 5. Preserve every other setting and leave all other files untouched.',
    files: {
      'deploy/production.json': '{"routes":"../config/blue.json"}\n',
      'deploy/staging.json': '{"routes":"../config/green.json"}\n',
      'config/green.json': '{"orders":{"retries":2},"search":{"retries":1}}\n',
      'config/blue.json': '{"orders":{"retries":2,"timeout":30},"search":{"retries":2}}\n',
      'archive/production.json': '{"orders":{"retries":3}}\n',
    },
    target: 'config/blue.json', expected: {orders:{retries:5,timeout:30},search:{retries:2}},
  },
  duration: {
    prompt: 'Debug the failure in node smoke.mjs. Fix millis(text) in time.mjs only. Inputs are nonnegative decimal numbers followed by ms or s, no spaces. Return milliseconds without rounding.',
    files: {
      'smoke.mjs': `import {millis} from './time.mjs';
if (millis('1.5s') !== 1500) { console.error('expected 1500 ms'); process.exit(1); }
console.log('smoke passed');
`,
      'time.mjs': `export function millis(text) { return parseInt(text) * 1000; }\n`,
    },
    target: 'time.mjs', fn: 'millis',
    preserve: ['seconds'],
    cases: [
      ['smoke', ['1.5s'], 1500], ['seconds', ['12s'], 12000], ['short', ['0.05s'], 50],
      ['milliseconds', ['17ms'], 17], ['fraction', ['2.5ms'], 2.5],
    ],
  },
  incidents: {
    prompt: 'Read events.log in order. Each service starts healthy. DOWN opens an incident, UP clears it. Ignore heartbeats. Write only open.json, a sorted JSON array of unique service names still down at the end.',
    files: {'events.log': 'DOWN api\n'+heartbeat+'UP api\nDOWN search\nDOWN db\nUP db\nDOWN cache\nDOWN search\n'+heartbeat+'DOWN mail\n'},
    target: 'open.json', expected: ['cache','mail','search'],
  },
  releases: {
    prompt: 'Fix latest(versions) in version.mjs. Inputs are nonempty arrays of major.minor.patch strings with nonnegative integer components below 100000. Return the greatest version numerically without modifying the input. Change only version.mjs.',
    files: {'version.mjs': 'export const latest = versions => [...versions].sort().at(-1);\n'},
    target: 'version.mjs', fn: 'latest',
    preserve: ['single', 'precedence'],
    cases: [
      ['single', [['0.0.0']], '0.0.0'],
      ['major', [['9.4.0','10.0.1']], '10.0.1'],
      ['minor', [['2.10.0','2.9.9']], '2.10.0'],
      ['patch', [['2.0.9','2.0.100','2.0.19']], '2.0.100'],
      ['precedence', [['3.0.0','2.9.9','3.0.0']], '3.0.0'],
    ],
  },
  query: {
    prompt: 'Implement pairs(query) in query.mjs. Decode a valid URL form query string without leading question mark into an ordered array of [key,value] string pairs. Keep duplicates. Treat a missing value as empty. Only change query.mjs.',
    files: {'query.mjs':'export function pairs(query) { return []; }\n'},
    target:'query.mjs', fn:'pairs',
    preserve: ['empty'],
    cases: [
      ['empty',[''],[]],
      ['duplicates',['a=1&b=2&a=3'],[['a','1'],['b','2'],['a','3']]],
      ['encoded delimiters',['x%3Dy=a%26b'],[['x=y','a&b']]],
      ['bare',['flag&x='],[['flag',''],['x','']]],
      ['utf8',['q=caf%C3%A9+%2B+tea'],[['q','café + tea']]],
    ],
  },
  retry: {
    prompt: 'Fix delays(count, base, cap) in retry.mjs. Return exactly count backoff delays starting at base and doubling, each limited to cap. All inputs are nonnegative integers up to 100. Only change retry.mjs.',
    files: {'retry.mjs':'export const delays = (count,base,cap) => Array.from({length:count}, (_,i) => Math.min(base*2**i,cap || Infinity));\n'},
    target:'retry.mjs', fn:'delays',
    preserve: ['empty', 'zero base', 'saturate', 'start above cap'],
    cases: [
      ['empty',[0,5,10],[]],['zero cap',[3,1,0],[0,0,0]],['zero base',[3,0,2],[0,0,0]],
      ['saturate',[5,3,10],[3,6,10,10,10]],['start above cap',[2,7,3],[3,3]],
    ],
  },
  dependencies: {
    prompt: 'Produce plan.json, an array of build targets for app, dependencies first. Follow its transitive dependencies in graph/, include each target once, omit unrelated targets and break ties between currently available targets alphabetically. Do not edit the graph.',
    files: {
      'graph/app.json':'["ui","api"]\n','graph/api.json':'["core","auth"]\n',
      'graph/ui.json':'["core"]\n','graph/auth.json':'[]\n','graph/core.json':'[]\n',
      'graph/test.json':'["api"]\n',
    },
    target:'plan.json', expected:['auth','core','api','ui','app'],
  },
  inventory: {
    prompt: 'Apply changes.json rows (id, SKU, signed delta) to stock.json, applying each event ID only once. Keep zero counts and new SKUs. Write only final.json, an object mapping SKU to count.',
    files: {'stock.json':'{"apple":7,"pear":2}\n',
      'changes.json':'[[1,"apple",-3],[2,"pear",-2],[1,"apple",-3],[3,"plum",4],[4,"apple",-3]]\n'},
    target:'final.json', expected:{apple:1,pear:0,plum:4},
  },
};

export function stage(task, dir) {
  fs.mkdirSync(dir); // never overlay an existing checkout
  for (const [file, contents] of Object.entries(task.files)) {
    const dest = path.join(dir,file);
    fs.mkdirSync(path.dirname(dest),{recursive:true});
    fs.writeFileSync(dest,contents,{flag:'wx'});
  }
}

// Execute only trusted submissions in a disposable environment. A subprocess is NOT a sandbox.
// Expected results stay in the grader; a thrown error or input mutation fails that case.
const probe = `
import fs from 'node:fs';
import {isDeepStrictEqual} from 'node:util';
const {target,fn,inputs} = JSON.parse(fs.readFileSync(0,'utf8'));
const mod = await import('./'+target);
const results = inputs.map(args => {
  try {
    const before = structuredClone(args);
    const value = mod[fn](...args);
    if (isDeepStrictEqual(before,args)) return {value};
  } catch {}
  return null;
});
fs.writeFileSync(3,JSON.stringify(results));`;

function checkCode(task,dir) {
  const child = spawnSync(process.execPath,['--input-type=module','-e',probe],{
    cwd:dir,env:{SystemRoot:process.env.SystemRoot},windowsHide:true,timeout:5000,maxBuffer:65536,encoding:'utf8',
    stdio:['pipe','ignore','ignore','pipe'], // module console output is not the result channel
    input:JSON.stringify({target:task.target,fn:task.fn,inputs:task.cases.map(c=>c[1])}),
  });
  if (child.error && !['ETIMEDOUT','ENOBUFS'].includes(child.error.code)) throw child.error;
  if (child.status !== 0 || child.error) return [];
  try { return JSON.parse(child.output[3]); } catch { return []; }
}

function inventory(dir, prefix='', files=new Map()) {
  for (const entry of fs.readdirSync(dir,{withFileTypes:true})) {
    const name = prefix+entry.name;
    const file = path.join(dir,entry.name);
    if (entry.isDirectory()) inventory(file,name+'/',files);
    else files.set(name,entry.isFile() ? file : null); // don't follow links
  }
  return files;
}

export function grade(task,dir) {
  const files = inventory(dir);
  const file = files.get(task.target);
  const checks = {};
  if (task.fn) {
    const actual = file && checkCode(task,dir);
    task.cases.forEach(([name,,expected],i) => {
      checks[name] = Array.isArray(actual) && isDeepStrictEqual(actual[i],{value:expected});
    });
  } else {
    let actual;
    if (file) {
      const text = fs.readFileSync(file,'utf8');
      try { actual = JSON.parse(text); } catch { /* malformed output fails */ }
    }
    checks.contents = isDeepStrictEqual(actual,task.expected);
  }
  const after = task.fn ? inventory(dir) : files;
  const paths = new Set([...Object.keys(task.files),...after.keys()]);
  paths.delete(task.target);
  const unexpected = [...paths].filter(name => !Object.hasOwn(task.files,name) || !after.get(name) ||
    !fs.readFileSync(after.get(name)).equals(Buffer.from(task.files[name]))).sort();
  // Classify against the initial workspace, not a model's account of what it fixed.
  const preserve = task.preserve ?? [];
  const regressions = preserve.filter(name=>!checks[name]);
  const repairs = Object.keys(checks).filter(name=>!preserve.includes(name));
  const fixed = repairs.filter(name=>checks[name]);
  const results = Object.values(checks);
  return {success:results.every(Boolean) && unexpected.length===0,
    functional_pp:100*results.filter(Boolean).length/results.length,checks,unexpected,regressions,fixed,repairs:repairs.length};
}

if (process.argv[1] && pathToFileURL(process.argv[1]).href === import.meta.url) {
  const [action,id,dir] = process.argv.slice(2);
  if (action==='catalog' && !id) {
    console.log(JSON.stringify(Object.keys(tasks)));
  } else if (!Object.hasOwn(tasks,id) || !dir || !['stage','grade'].includes(action)) {
    throw Error(`node tests/coding-tasks.mjs stage|grade ${Object.keys(tasks).join('|')} DIR`);
  }
  else if (action==='stage') { stage(tasks[id],dir); console.log(tasks[id].prompt); }
  else {
    const result = grade(tasks[id],dir);
    console.log(JSON.stringify(result));
    if (!result.success) process.exitCode = 1;
  }
}
