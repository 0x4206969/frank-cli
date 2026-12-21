// Launch-to-exit only. Do not mix the deliberate delays in the clock probe with these trials.
import assert from 'node:assert/strict';

export function speedGate(samples, ids, rounds) {
  assert.ok(ids.length && rounds > 0);
  assert.equal(samples.length, 2 * rounds * ids.length);
  const rows = [];
  for (const task of ids) {
    const group = samples.filter(s => s.task === task);
    for (let round = 1; round <= rounds; ++round) {
      const pair = group.filter(s => s.round === round);
      assert.deepEqual(pair.map(s => s.arm).sort(), ['candidate','microsoft']);
      for (const s of pair) {
        assert.ok(s.success && s.exact, `Unverified ${task} round ${round}`);
        assert.ok(Number.isSafeInteger(s.wall_us) && s.wall_us > 0);
      }
      for (const key of ['turns','tool_calls','attempts']) {
        assert.ok(Number.isSafeInteger(pair[0][key]) && pair[0][key] >= 0);
        assert.equal(pair[0][key], pair[1][key], `Unequal ${key}: ${task} round ${round}`);
      }
    }
    rows.push(compare(task, group));
  }
  rows.push(compare('overall', samples));
  return {passed:rows.every(r => r.passed), rows};
}

function compare(task, samples) {
  const median = arm => {
    const times = samples.filter(s => s.arm === arm).map(s => s.wall_us).sort((a,b) => a-b);
    const middle = Math.floor(times.length/2);
    return times.length%2 ? times[middle] : (times[middle-1]+times[middle])/2;
  };
  const microsoft_us = median('microsoft'), windows_us = median('candidate');
  return {task, microsoft_us, windows_us, passed:windows_us <= microsoft_us};
}
