// Independent oracle: pin the upstream bytes, not just a few words or a C++ helper.
import assert from 'node:assert/strict';
import {createHash} from 'node:crypto';
import {readFileSync} from 'node:fs';
import path from 'node:path';

const template = readFileSync(new URL('../src/prompts/prompt.md', import.meta.url), 'utf8');
assert.equal(createHash('sha256').update(template).digest('hex'),
  'aea7a9a804c2c1fa32fc42b90b36dd4cc49cc320afddf1f8ea624766e010802c');
export function expectedPrompt(dir, api = 'responses') {
  const file = path.join(dir,'transcript.json').replaceAll('\\','/');
  const part = {responses:'an input_image part', anthropic:'an image block', chat:'an image_url part'}[api];
  return template.replace('{image_part}', part).replaceAll('{transcript_path}', () => file);
}
