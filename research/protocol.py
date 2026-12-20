"""Appendices C–H. Study design and measurement only, never runs benchmark tasks."""
import argparse
import json
from collections import defaultdict
from math import isfinite
from pathlib import Path
from statistics import mean, median

ASTRA, OPUS, CARBON = 'gpt-6-astra', 'claude-opus-5-5', 'gemini-4-carbon'
SOL, SONNET, FLASH = 'gpt-6-sol', 'claude-sonnet-5-5', 'deepseek-v4.1-flash'
FIRST = {ASTRA:'codex', OPUS:'claude-code', CARBON:'gemini-cli', SOL:'codex',
         SONNET:'claude-code', FLASH:'deepseek-harness'}
# Uncached, read, write, generation (including reasoning), per million.
RATES = {ASTRA:(10, 1, 10, 50), OPUS:(4, .2, 5, 20), CARBON:(4, .2, 4, 20)}
RATE_CARDS = {'v1':RATES, 'v2':{**RATES, ASTRA:(10, 1, 12.5, 50)}}
# Tasks, independent repetitions, common lockstep sample, Codex version, Pi version.
SUITES = {'tb4':(63,5,4,'0.156.1','0.87.1'), 'science':(70,3,2,'0.162.1','0.87.1 / 1.5.2'),
          'ale':(105,3,9,'0.162.1','0.87.1'), 'osworld':(108,3,9,'0.153.2','0.87.1'),
          'automation':(600,2,20,'0.162.1','0.87.1')}


def arms(suite, model):
    peers = ['freehand', FIRST[model]]
    if model in (ASTRA, OPUS):
        peers += ['opencode', 'pi', 'deepseek-harness']
    if suite == 'tb4' and model == ASTRA:
        peers += ['mini-swe-agent']
    return peers


def plan():
    for suite, (n, k, sample, codex, pi) in SUITES.items():
        versions = {'codex':codex, 'claude-code':'2.1.299', 'opencode':'1.19.0', 'pi':pi,
                    'deepseek-harness':'0.2.2rc2', 'gemini-cli':'0.66.0', 'mini-swe-agent':'2.4.6'}
        for model in ([ASTRA, OPUS, CARBON, SOL, SONNET, FLASH] if suite == 'tb4' else [ASTRA, OPUS]):
            group = 'main' if model in RATES else 'lower'
            for agent in arms(suite, model):
                yield dict(group=group, suite=suite, model=model, agent=agent, tasks=n, rounds=k,
                           version=versions.get(agent), reasoning=None if model == FLASH else 'high')
            if model == ASTRA and suite in ('tb4','ale'):
                for agent in ('fixed90','codex-tools'):
                    yield dict(group='ablation', suite=suite, model=model, agent=agent, tasks=n, rounds=k,
                               reasoning='high')
            if model in (ASTRA, OPUS):
                for agent in arms(suite,model)[:5]:
                    yield dict(group='lockstep', suite=suite, model=model, agent=agent, tasks=sample,
                               rounds=1, reasoning='high', version=versions.get(agent))


def bill(model, meta, pricing='v1'):
    rates = RATE_CARDS[pricing]
    if not meta.get('cost_known', False):
        return None
    if model not in rates:
        return meta.get('cost_usd')
    read, write = meta.get('cached_tokens',0), meta.get('cache_write_tokens',0)
    counts = [meta['input_tokens'] - read - write, read, write, meta['output_tokens']]
    if any(type(x) is not int or x < 0 for x in counts):
        raise ValueError('inconsistent token totals')
    return sum(x*p for x,p in zip(counts, rates[model]))/1e6


def times(wall_us, events, factors=None):
    """Union overlaps (including subagents); a concurrent active request beats a wait."""
    points = defaultdict(lambda: [0,0])
    if not isfinite(wall_us) or wall_us < 0:
        raise ValueError('invalid wall time')
    for e in events:
        if e['action']=='provider': kind = 0
        elif e['action']=='backoff' and (e['http_status']==429 or 500 <= e['http_status'] < 600): kind = 1
        else: continue
        start, end = e['start_us'], e['start_us']+e['duration_us']
        if not 0 <= start <= end <= wall_us:
            raise ValueError('timing interval outside trial')
        points[start][kind] += 1
        points[end][kind] -= 1
    api = wait = active = paused = last = 0
    for at, (da,dp) in sorted(points.items()):
        if active: api += at-last
        elif paused: wait += at-last
        active, paused, last = active+da, paused+dp, at
    local = wall_us - wait - api
    result = dict(wall_us=wall_us, net_us=wall_us-wait, provider_us=api, exec_us=local, excluded_us=wait)
    if factors is not None:
        speed, reference, host = (factors[k] for k in ('rho_api','median_api','rho_exec'))
        if not all(isfinite(x) and x>0 for x in (speed,reference,host)):
            raise ValueError('invalid calibration')
        result.update(aligned_us=api/speed*reference+local/host, calibration=factors)
    return result


def calibration(probes, model, route, host, concurrency, epoch_ms):
    """Measured duration/reference duration. Never silently substitute identity factors."""
    api = [p for p in probes if p.get('model')==model and p['kind']=='api']
    hosts = [p for p in probes if p['kind']=='host' and p['host']==host and p['concurrency']==concurrency]
    def multiplier(rows):
        return median(p['duration_us']/p['reference_us'] for p in rows)
    for minutes in (15,60,180,1440):
        bucket = minutes*60000
        local = [p for p in api if p['route']==route and p['epoch_ms']//bucket == epoch_ms//bucket]
        if local and hosts:
            return dict(rho_api=multiplier(local), median_api=multiplier(api), rho_exec=multiplier(hosts),
                        window_minutes=minutes)
    raise ValueError('no matching probe data')


def lines(path):
    return [json.loads(x) for x in Path(path).read_text(encoding='utf-8-sig').splitlines() if x.strip()]


def export(path, suite, task, repetition, score, probes=None, route=None, host=None, concurrency=None, pricing='v1'):
    """One *fresh* session per verifier result. Keep task content and credentials out."""
    root = Path(path)
    config = json.loads((root/'config.json').read_text(encoding='utf8'))
    meta = json.loads((root/'.state/meta.json').read_text(encoding='utf8'))
    trace = lines(root/'log/timeline.jsonl')
    if not config.get('paper') or config.get('thinking') != 'high':
        raise ValueError('expected a --paper session at high effort')
    if not 0 <= score <= 100 or repetition < 1:
        raise ValueError('score must be percentage points; round starts at 1')
    model = config['model']
    summaries = [e for e in trace if e['type']=='timing_summary']
    # A nested summary call has its own trace but runs within control_summary.
    phases = [e for e in trace if e['type']=='timing']
    main, = [e for e in summaries if any(p['submission']==e['submission'] and p['action']=='input' for p in phases)]
    if main['status'] != meta['status']:
        raise ValueError('stale or incomplete session')
    events = []
    for record in summaries:
        steps = [e for e in phases if e['submission']==record['submission']]
        if [e['seq'] for e in steps] != list(range(1, len(steps)+1)) or not steps:
            raise ValueError('missing or out-of-order trace events')
        if sum(e['duration_us'] for e in steps if e['action']=='provider') != record['provider_us']:
            raise ValueError('incomplete provider interval data')
        # Align sub-traces inside their enclosing phase on the parent's monotonic clock.
        if record!=main:
            parent = next(e for e in phases if e['submission']==main['submission'] and
                          e['action']=='control_summary' and not e.get('mapped'))
            parent['mapped'] = True
            for e in steps: e['start_us'] += parent['start_us']
        events.extend(steps)
    if len(events)!=len(phases) or len(summaries)!=1+meta.get('summary_requests',0):
        raise ValueError('expected one complete task, not a resumed conversation')
    factors = calibration(probes, model, route, host, concurrency, main['origin_unix_ms']) if probes else None
    trial = times(main['duration_us'],events,factors)
    return dict(suite=suite, model=model, task=task, round=repetition, score_pp=score, status=meta['status'],
                agent='fixed90' if config.get('control_window') else 'freehand',
                pricing=pricing, cost=bill(model,meta,pricing), turns=meta.get('turn',0), edits=meta.get('context_edits',0),
                input_tokens=meta.get('input_tokens',0), cached_tokens=meta.get('cached_tokens',0),
                output_tokens=meta.get('output_tokens',0), cache_write_tokens=meta.get('cache_write_tokens',0),
                **trial)


def lockstep(rows):
    # Exclude an incomplete block for every harness and both models together.
    groups = defaultdict(dict)
    for row in rows:
        key = (row['suite'],row['task'],row['round'])
        cell = (row['model'],row['agent'])
        if cell in groups[key]: raise ValueError('duplicate lockstep result')
        groups[key][cell] = row
    totals = defaultdict(list)
    common = defaultdict(int)
    for (suite, task, _), cells in groups.items():
        expected = {(m,h) for m in (ASTRA,OPUS) for h in arms(suite,m)[:5]}
        if cells.keys()!=expected or any(v['status']!='done' for v in cells.values()): continue
        common[suite] += 1
        for (model,agent),row in cells.items():
            totals[model,agent].append(row['net_us']/60e6)
    return dict(common=dict(common), dropped=len(groups)-sum(common.values()),
                minutes={f'{m}/{h}':mean(t) for (m,h),t in totals.items()})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    cmd = parser.add_subparsers(dest='command',required=True)
    cmd.add_parser('plan')
    cmd.add_parser('lockstep').add_argument('file')
    trial = cmd.add_parser('export')
    trial.add_argument('path'); trial.add_argument('suite'); trial.add_argument('task')
    trial.add_argument('repetition',type=int); trial.add_argument('score',type=float)
    trial.add_argument('--pricing',choices=RATE_CARDS,default='v1',help='Appendix C single-model list prices')
    trial.add_argument('--probes',type=lines); trial.add_argument('--route'); trial.add_argument('--host')
    trial.add_argument('--concurrency',type=int)
    args = vars(parser.parse_args()); action = args.pop('command')
    if action=='plan':
        for row in plan(): print(json.dumps(row))
    else:
        print(json.dumps(lockstep(lines(args['file'])) if action=='lockstep' else export(**args),allow_nan=False))
