"""Run pinned Microsoft functions and the native test probe on the same JSON inputs."""
import argparse
import collections
import json
from pathlib import Path
import subprocess
import sys
from types import SimpleNamespace

PIN = '200c7d95865d81901c6dc2d9a33a64de433e7803'
AUDITED = '1c8c647b2e6f6757be612ef440b10697d881e4f9'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('checkout', type=Path)
parser.add_argument('probe', type=Path)
parser.add_argument('--revision', choices=(PIN, AUDITED), default=PIN)
args = parser.parse_args()
root, probe, revision = args.checkout, args.probe, args.revision


def git(*args):
    return subprocess.check_output(['git', '-C', root, *args], text=True).strip()


if git('rev-parse', 'HEAD') != revision or git('status', '--porcelain', '--untracked-files=all', '--', 'src/freehand/runtime', 'src/freehand/prompt.md'):
    raise SystemExit('Use a clean checkout of microsoft/FreeHand at ' + revision)
sys.dont_write_bytecode = True
sys.path.insert(0, str(root.resolve() / 'src/freehand/runtime'))
import agent
import compaction as c
import providers

cases, expected = [], []


def compare(op, value, **args):
    cases.append(dict(op=op, **args))
    expected.append(value)


for enabled in (False, True):
    user = 'the current Git for Windows user'
    compare('tools', agent.tool_specs(user, interactive=enabled), user=user, interactive=enabled)
for limit in [0, 1, 2, 3, 5, 10, 40_000]:
    for path in ['', 'D:/coding/project/log/Ω.txt']:
        for value in ['abcd', 'aβ💬🙂z', '日本語🙂' * 10_001]:
            compare('truncate', agent.truncate_middle(value, limit, path), limit=limit, text=value, path=path)
for status, code, body in [(413, '', ''), (400, 'context_length_exceeded', ''), (429, '', 'rate limit: maximum context'),
                           (400, '', 'prompt too long'), (400, '', 'exceeds the available context size'),
                           (400, '', 'input token count 500 exceeds the maximum'), (422, '', 'unsupported model'),
                           (413, '', 'too many requests'), (400, '', 'context_window limit exceeded')]:
    compare('overflow', c.overflow(SimpleNamespace(body=body, status=status, code=code)), status=status, code=code, body=body)
# No Agent construction: no credentials, subprocesses or provider connections.
a = object.__new__(agent.Agent)
a.cfg = {'model': 'fixture'}
a.meta = dict.fromkeys(('input_tokens', 'cached_tokens', 'output_tokens', 'reasoning_tokens', 'model_calls', 'turn', 'model_latency_s', 'cost_usd', 't0'), 0)
a.journal = lambda *args, **kwargs: None
a._rates = lambda inp: {}
a._req, a._compacting, agent.now = 0, False, lambda: 70
initial = a.meta.copy()
usage = [dict(input_tokens=n, output_tokens=2345, cost_usd=cost, input_tokens_details={'cached_tokens': 100})
         for n, cost in [(1200, 0.00012347), (123456, 0.05432159)]]
for u in usage:
    a.meta['turn'] += 1
    a.account({'usage': u})
compare('account', {'line': a.status_line(), 'cost': a.meta['cost_usd'], 'calls': a.meta['model_calls']}, meta=initial, usage=usage)


# Compare the entire pinned rate card, including gateway prefixes and the
# exact threshold and first extended token, using the real Python meter.
del a._rates
for model, card in agent.PRICING.items():
    boundary = card.get('long_above', agent.LONG_CONTEXT_ABOVE)
    for route, n in [(model, boundary), ('team/gw-' + model.upper() + ':prod@account', boundary + 1)]:
        a.meta = initial.copy()
        a.cfg = {'model': route}
        u = dict(input_tokens=n, output_tokens=2345, input_tokens_details={'cached_tokens': 12345,
                 'cache_write_tokens': 876}, output_tokens_details={'reasoning_tokens': 1200})
        a.account({'usage': u})
        compare('pricing', dict(model=agent.base_model(route), cost=a.meta['cost_usd'], known=True,
                                reasoning=a.meta['reasoning_tokens']), model=route, usage=[u])


def user_message(text):
    return agent.user_message([{'type': 'input_text', 'text': text}])


call = {'type':'function_call', 'call_id':'a', 'name':'bash',
        'arguments': json.dumps({'command': 'echo ok, Ω:🙂\n', 'timeout_s': 5}, ensure_ascii=False)}
result = {'type':'function_call_output', 'call_id':'a', 'output':'Ω🙂' * 1200}
conversation = [user_message(c.PREFIX + 'previous' + c.SUFFIX), user_message('old request'),
                {'type':'message', 'role':'assistant', 'content':[{'type':'output_text', 'text':'old answer'}]},
                user_message('current task'), {'type':'reasoning', 'encrypted_content':'opaque', 'summary':[]}, call, result,
                dict(call, call_id='b'), dict(result, call_id='b', output='tail' * 32)]
for api, name in [('responses', providers.RESPONSES), ('anthropic', providers.ANTHROPIC), ('chat', providers.CHAT)]:
    provider = providers.get(name)
    for source in [[], [user_message('one')], conversation, conversation[1:], conversation[:6],
                   [user_message('old'), agent.dev_message('[harness] keep'), user_message('new')]]:
        items = providers.convert(source, providers.RESPONSES, name)
        for keep in [0, 1, 40, 100, 650, 20000]:
            part = c.prepare(items, keep)
            target = dict(estimate=c.estimate(items), system=c.SYSTEM, prefix=c.PREFIX, suffix=c.SUFFIX)
            if part:
                target.update(cut=part['cut'], kept=part['kept'])
                if part['history'] or part['previous']:
                    target['history'] = c.prompt(part['history'], provider, part['previous'])
                if part['prefix']:
                    target['task'] = c.prompt(part['prefix'], provider, '', True)
            compare('prepare', target, items=items, api=api, keep=keep)

# Exercise complete Responses JSON, not just individual templates. Fixed synthetic
# IDs, model, tools user and slash-free project paths isolate the wire format.
wire = providers.Responses()
sid = '1234567890abcdef1234567890abcdef'
output = [dict(type='reasoning', id='rs', encrypted_content='opaque', summary=[], status='completed'),
          dict(type='reasoning', id='dropped', summary=[]),
          dict(type='message', id='m1', role='assistant', content=[dict(type='output_text',text='OK')],
               status='completed', extra='drop'),
          dict(call, id='fc', status='completed', extra='drop'),
          dict(type='message', content=[dict(type='output_text', text='no role')]),
          dict(user_message('steered'), id='user', phase='retain')]
kept, _, _ = wire.digest(dict(output=output))
compare('response_history', kept, output=output)
# The pinned digest predates assistant phase preservation. Keep its exact
# comparison above; exercise the reference wire builder with phased history.
items = [user_message('start'), *kept, dict(result, id='result_id'), output[1]]
items = [dict(item, phase='commentary') if item.get('id') == 'm1' else item for item in items]
base = (root / 'src/freehand/prompt.md').read_text(encoding='utf-8').replace(
    '{transcript_path}', sid + '/transcript.json').replace('{image_part}', wire.image_part)
for interactive in (False, True):
    for effort in ('high', 'default', 'none'):
        cfg = dict(model='fixture', reasoning_effort=None if effort == 'default' else effort,
                   reasoning_summary='auto' if interactive else None)
        fixture = SimpleNamespace(cfg=cfg, prompt=base,
                                  items=items, meta=dict(session_id=sid), tools=agent.tool_specs(user,interactive=interactive))
        compare('body', wire.body(fixture, False), session=sid, interactive=interactive, effort=effort, input=items)
        for window, plan in [(0, False), (8192, False), (8192, True)]:
            summary = c.SummaryRequest(fixture)
            content = c.prompt([user_message('earlier work')], wire, '')
            summary.items = [user_message(content)]
            cap = min(16384, window - c.estimate(summary.items) - c.estimate(summary.prompt) - 1024) if window else 16384
            summary.cfg.update(max_output_tokens=cap, parallel_tool_calls=True)
            compare('summary_body', wire.body(summary, plan), session=sid, interactive=interactive, effort=effort,
                    window=window, plan=plan, content=content)

raw = subprocess.check_output([probe], input=json.dumps(cases).encode('utf-8'))
actual = [json.loads(row) for row in raw.splitlines()]
if len(actual) != len(expected):
    raise SystemExit(f'Expected {len(expected)} results; received {len(actual)}')
for i, (got, want) in enumerate(zip(actual, expected)):
    if got != want:
        label = {k: cases[i][k] for k in ('op', 'api', 'keep', 'limit') if k in cases[i]}
        x, y = [json.dumps(v, ensure_ascii=False, sort_keys=True) for v in (got, want)]
        start = max(0, next((j for j, pair in enumerate(zip(x,y)) if pair[0] != pair[1]), min(len(x), len(y))) - 50)
        raise SystemExit(f'Case {i} {label}: native {x[start:start+140]!r}, Microsoft {y[start:start+140]!r}')
print(json.dumps(dict(revision=revision, passed=len(cases), by_function=collections.Counter(case['op'] for case in cases))))
