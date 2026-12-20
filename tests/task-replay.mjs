// Scripted *successful* model actions. Never staged in the task repo or read by the grader.
export const scripts = {
  pagination: [
    {command:'cat page.mjs', includes:['slice(offset, limit)']},
    {command:`sed -i 's/offset, limit);/offset, offset + limit);/' page.mjs; cat page.mjs`, includes:['offset + limit']},
  ],
  intervals: [
    {command:'cat ranges.mjs', includes:['not implemented']},
    {command:`cat > ranges.mjs <<'JS'
export function merge(ranges) {
  const out = [];
  for (const [lo, hi] of [...ranges].sort((a,b) => a[0]-b[0])) {
    const last = out.at(-1);
    if (last && last[1]+1 >= lo) last[1] = Math.max(last[1], hi);
    else out.push([lo,hi]);
  }
  return out;
}
JS
node --check ranges.mjs`},
  ],
  routing: [
    {command:'ls deploy; cat deploy/production.json', includes:['staging.json','../config/blue.json']},
    {command:'cat config/blue.json', includes:['"orders":{"retries":2']},
    {command:`sed -i 's/"orders":{"retries":2/"orders":{"retries":5/' config/blue.json; cat config/blue.json`,
      includes:['"orders":{"retries":5']},
  ],
  duration: [
    {command:'node smoke.mjs', exit:1, includes:['expected 1500 ms']},
    {command:'cat time.mjs', includes:['parseInt']},
    {command:`cat > time.mjs <<'JS'
export function millis(text) {
  return parseFloat(text) * (text.endsWith('ms') ? 1 : 1000);
}
JS
node smoke.mjs`, includes:['smoke passed']},
  ],
  incidents: [
    {command:'cat events.log', includes:['DOWN api','truncated','DOWN mail'], absent:['DOWN cache']},
    {command:`grep -E '^(UP|DOWN) ' events.log`, includes:['UP api','DOWN cache','DOWN search']},
    {command:`node --input-type=module <<'JS'
import fs from 'node:fs';
const open = new Set();
for (const line of fs.readFileSync('events.log','utf8').split('\\n')) {
  const [event, name] = line.split(' ');
  if (event === 'DOWN') open.add(name);
  if (event === 'UP') open.delete(name);
}
fs.writeFileSync('open.json', JSON.stringify([...open].sort()));
JS
cat open.json`, includes:['cache']},
  ],
  releases: [
    {command:'cat version.mjs', includes:['sort()']},
    {command:`cat > version.mjs <<'JS'
export function latest(versions) {
  const parts = v => v.split('.').map(Number);
  return [...versions].sort((a,b) => {
    const x = parts(a), y = parts(b);
    return x[0]-y[0] || x[1]-y[1] || x[2]-y[2];
  }).at(-1);
}
JS
node --check version.mjs`},
  ],
  query: [
    {command:'cat query.mjs', includes:['return []']},
    {command:`echo 'export const pairs = query => [...new URLSearchParams(query)];' > query.mjs; node --check query.mjs`},
  ],
  retry: [
    {command:'cat retry.mjs', includes:['cap || Infinity']},
    {command:`sed -i 's/cap || Infinity/cap/' retry.mjs; cat retry.mjs`, includes:['i,cap)'], absent:['Infinity']},
  ],
  dependencies: [
    {command:'for file in graph/*.json; do echo "$file"; cat "$file"; done', includes:['graph/app.json','"auth"']},
    {command:`echo '["auth","core","api","ui","app"]' > plan.json; cat plan.json`, includes:['"api","ui"']},
  ],
  inventory: [
    {command:'cat stock.json changes.json', includes:['"apple":7','"plum",4']},
    {command:`node --input-type=module <<'JS'
import fs from 'node:fs';
const read = file => JSON.parse(fs.readFileSync(file,'utf8'));
const stock = read('stock.json'), seen = new Set();
for (const [id,sku,delta] of read('changes.json')) {
  if (seen.has(id)) continue;
  seen.add(id);
  stock[sku] = (stock[sku] ?? 0) + delta;
}
fs.writeFileSync('final.json', JSON.stringify(stock));
JS
cat final.json`, includes:['"pear":0']},
  ],
};
