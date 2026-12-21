"""Appendices Câ€“H. Study design and measurement only, never runs benchmark tasks."""
import argparse
import json
from collections import defaultdict
from math import isclose, isfinite
from pathlib import Path
from statistics import mean, median

ASTRA, OPUS, CARBON = 'gpt-6-astra', 'claude-opus-5-5', 'gemini-4-carbon'
SOL, SONNET, FLASH = 'gpt-6-sol', 'claude-sonnet-5-5', 'deepseek-v4.1-flash'
FIRST = {ASTRA:'codex', OPUS:'claude-code', CARBON:'gemini-cli', SOL:'codex',
         SONNET:'claude-code', FLASH:'deepseek-harness'}
# Uncached, read, write, generation (including reasoning), per million.
RATES = {ASTRA:(10, 1, 10, 50), OPUS:(4, .2, 5, 20), CARBON:(4, .2, 4, 20)}
RATE_CARDS = {'v1':RATES, 'v2':{**RATES, ASTRA:(10, 1, 12.5, 50)}}
DEFAULT_PRICING = 'v2'
# Appendix C, Table 4. A slash means the authors list two versions without
# specifying their assignment to individual trials; it is not one version ID.
# Tasks, independent repetitions, common lockstep sample, Codex, Claude Code, Pi.
SUITES = {
    'tb4':        (63, 5,  4, '0.156.1', '2.1.299', '0.87.1'),
    'science':    (70, 3,  2, '0.162.1', '2.1.299', '0.87.1 / 1.5.2'),
    'ale':       (105, 3,  9, '0.162.1', '2.1.299', '0.87.1 / 1.5.2'),
    'osworld':   (108, 3,  9, '0.153.2', '2.1.170', '1.5.2'),
    'automation':(600, 2, 20, '0.162.1', '2.1.299', '1.5.2'),
}
MINIMAL = ('terminus-2', 'deepseek-harness-minimal')


def arms(suite, model):
    peers = ['freehand', FIRST[model]]
    if model in (ASTRA, OPUS):
        peers += ['opencode', 'pi', 'deepseek-harness']
    if suite == 'tb4' and model == ASTRA:
        peers += ['mini-swe-agent']
    return peers


def plan(pricing=DEFAULT_PRICING, supplement=False):
    if pricing not in RATE_CARDS: raise ValueError('unknown cost pricing')
    if supplement and pricing!='v2':
        raise ValueError('Appendix I is only available for v2')
    for suite, (n, k, sample, codex, claude, pi) in SUITES.items():
        versions = {'codex':codex, 'claude-code':claude, 'opencode':'1.19.0', 'pi':pi,
                    'deepseek-harness':'0.2.2rc2', 'gemini-cli':'0.66.0', 'mini-swe-agent':'2.4.6'}
        for model in ([ASTRA, OPUS, CARBON, SOL, SONNET, FLASH] if suite == 'tb4' else [ASTRA, OPUS]):
            group = 'main' if model in RATES else 'lower'
            for agent in arms(suite, model):
                yield dict(pricing=pricing, group=group, suite=suite, model=model, agent=agent, tasks=n, rounds=k,
                           version=versions.get(agent), reasoning=None if model == FLASH else 'high')
            if model == ASTRA and suite in ('tb4','ale'):
                for agent in ('fixed90','codex-tools'):
                    yield dict(pricing=pricing, group='ablation', suite=suite, model=model, agent=agent, tasks=n, rounds=k,
                               reasoning='high')
                if supplement:
                    # Appendix I reuses the main Freehand and mini-swe-agent trials.
                    for agent in MINIMAL:
                        yield dict(pricing=pricing, group='supplement', suite=suite, model=model, agent=agent,
                                   tasks=n, rounds=k, reasoning='high')
            if model in (ASTRA, OPUS):
                for agent in arms(suite,model)[:5]:
                    yield dict(pricing=pricing, group='lockstep', suite=suite, model=model, agent=agent, tasks=sample,
                               rounds=1, reasoning='high', version=versions.get(agent))


def validate_execution(job, result):
    """Check the reported execution, not just the intended job sent to a driver."""
    if result.get('group',job['group'])!=job['group']:
        raise ValueError('wrong study group')
    if 'reasoning' not in result or result['reasoning']!=job['reasoning']:
        raise ValueError('wrong or missing reasoning effort')
    # Appendix G: ALE and OSWorld allow partial credit; the other verifiers are binary.
    if job['suite'] in ('tb4','science','automation') and result.get('score_pp') not in (0,100):
        raise ValueError('expected binary official score (0 or 100)')
    pin=job.get('version')
    if pin and result.get('version') not in pin.split(' / '):
        raise ValueError(f'expected a single pinned {job["agent"]} version: {pin}')


def bill(model, meta, pricing=DEFAULT_PRICING):
    rates = RATE_CARDS[pricing]
    if not meta.get('cost_known', False):
        return None
    if model == FLASH: return None  # self-hosted; Appendix E has no list price
    if model not in rates:
        return meta.get('cost_usd')
    read, write = meta.get('cached_tokens',0), meta.get('cache_write_tokens',0)
    counts = [meta['input_tokens'] - read - write, read, write, meta['output_tokens']]
    if any(type(x) is not int or x < 0 for x in counts):
        raise ValueError('inconsistent token totals')
    return sum(x*p for x,p in zip(counts, rates[model]))/1e6


def _duration(value):
    return type(value) in (int,float) and isfinite(value) and value>=0


def aligned(api, local, factors):
    if not isinstance(factors,dict): raise ValueError('missing calibration')
    speed, reference, host = (factors.get(k) for k in ('rho_api','median_api','rho_exec'))
    if not all(_duration(x) and x>0 for x in (speed,reference,host)):
        raise ValueError('invalid calibration')
    result=api/speed*reference+local/host
    if not isfinite(result): raise ValueError('invalid aligned time')
    return result


def validate_timing(row):
    """Require an auditable decomposition, not an arbitrary number labelled net/aligned."""
    wall, excluded, net, api, local = (row.get(k) for k in
        ('wall_us','excluded_us','net_us','provider_us','exec_us'))
    if not all(map(_duration,(wall,excluded,net,api,local))) or not net:
        raise ValueError('missing or invalid timing breakdown')
    if wall!=net+excluded or net!=api+local:
        raise ValueError('inconsistent wall, backoff, net or provider time')
    if row.get('aligned_us') is not None:
        expected=aligned(api,local,row.get('calibration'))
        if not _duration(row['aligned_us']) or not isclose(expected,row['aligned_us'],abs_tol=.5,rel_tol=0):
            raise ValueError('aligned time does not match calibration')


def times(wall_us, events, factors=None):
    """Union overlaps (including subagents); a concurrent active request beats a wait."""
    points = defaultdict(lambda: [0,0])
    if not _duration(wall_us):
        raise ValueError('invalid wall time')
    for e in events:
        if e['action']=='provider': kind = 0
        elif e['action']=='backoff' and (e['http_status']==429 or 500 <= e['http_status'] < 600): kind = 1
        else: continue
        if not _duration(e['start_us']) or not _duration(e['duration_us']):
            raise ValueError('invalid timing interval')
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
        result.update(aligned_us=aligned(api,local,factors), calibration=factors)
    return result


def calibration(probes, model, route, host, concurrency, epoch_ms):
    """Measured duration/reference duration. Never silently substitute identity factors."""
    if not route or not host or type(concurrency)!=int or concurrency<1:
        raise ValueError('probes require route, host and positive concurrency')
    api = [p for p in probes if p.get('model')==model and p['kind']=='api']
    hosts = [p for p in probes if p['kind']=='host' and p['host']==host and p['concurrency']==concurrency]
    def multiplier(rows):
        if any(not _duration(p[k]) or not p[k] for p in rows for k in ('duration_us','reference_us')):
            raise ValueError('invalid probe duration')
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


def export(path, suite, task, repetition, score, probes=None, route=None, host=None, concurrency=None, pricing=DEFAULT_PRICING):
    """One *fresh* session per verifier result. Keep task content and credentials out."""
    root = Path(path)
    config = json.loads((root/'config.json').read_text(encoding='utf8'))
    meta = json.loads((root/'.state/meta.json').read_text(encoding='utf8'))
    trace = lines(root/'log/timeline.jsonl')
    if not config.get('paper') or (config['model']!=FLASH and config.get('thinking') != 'high'):
        raise ValueError('expected a --paper session at high effort')
    if config.get('stream') is not False or config.get('prompt_cache_key') is not False:
        raise ValueError('expected nonstreaming benchmark transport without a prompt cache key')
    if not 0 <= score <= 100 or repetition < 1:
        raise ValueError('score must be percentage points; round starts at 1')
    model = config['model']
    summaries = [e for e in trace if e['type']=='timing_summary']
    phases = [e for e in trace if e['type']=='timing']
    if len(summaries)!=1 or not phases or sum(p['action']=='input' for p in phases)!=1:
        raise ValueError('expected one complete task on one clock; rerun legacy nested controls')
    main = summaries[0]
    if trace[-1]!=main or main['status']!=meta['status']:
        raise ValueError('stale or incomplete session')
    # Native phases are sequential. Reject a missing retry or overlapping record even
    # if its provider total happens to agree. External subagents use times() directly.
    end=0
    for seq,e in enumerate(phases,1):
        if (e['submission']!=main['submission'] or e['seq']!=seq or
                e.get('origin_unix_ms')!=main.get('origin_unix_ms') or
                not _duration(e['start_us']) or not _duration(e['duration_us']) or e['start_us']<end):
            raise ValueError('invalid or out-of-order native trace')
        end=e['start_us']+e['duration_us']
    if end>main['duration_us'] or sum(p['action']=='compact_validate' for p in phases)!=meta.get('summary_requests',0):
        raise ValueError('incomplete trial or missing summary request')
    if 'model_calls' in meta and sum(p['action']=='provider' and p['status']=='ok' for p in phases)!=meta['model_calls']:
        raise ValueError('model call count differs from trace')
    factors = calibration(probes, model, route, host, concurrency, main['origin_unix_ms']) if probes is not None else None
    trial = times(main['duration_us'],phases,factors)
    for key,source in [('provider_us','provider_us'),('excluded_us','upstream_backoff_us'),
                       ('net_us','paper_net_us'),('exec_us','paper_exec_us')]:
        if trial[key]!=main.get(source): raise ValueError('trace disagrees with '+source)
    validate_timing(trial)
    return dict(suite=suite, model=model, task=task, round=repetition, score_pp=score, status=meta['status'],
                reasoning=None if model==FLASH else config['thinking'],
                agent='fixed90' if config.get('control_window') else 'freehand',
                pricing=pricing, cost=bill(model,meta,pricing),
                runtime_cost_usd=meta.get('cost_usd') if meta.get('cost_known') else None,
                turns=meta.get('turn',0), edits=meta.get('context_edits',0),
                input_tokens=meta.get('input_tokens',0), cached_tokens=meta.get('cached_tokens',0),
                output_tokens=meta.get('output_tokens',0), cache_write_tokens=meta.get('cache_write_tokens',0),
                **trial)


def lockstep(rows, strict=False):
    """Appendix H: intersect tasks across both models, then average the cells equally."""
    groups = defaultdict(dict)
    expected = {(r['suite'],r['model'],r['agent']):r for r in plan() if r['group']=='lockstep'}
    for row in rows:
        suite, task = row['suite'], row['task']
        model, agent = cell = (row['model'], row['agent'])
        if ((suite,model,agent) not in expected
                or row.get('group','lockstep')!='lockstep' or type(row['round'])!=int or row['round']!=1
                or not isinstance(task,str) or not task):
            raise ValueError('unexpected lockstep trial')
        if strict:
            validate_execution(expected[suite,model,agent],row)
            validate_timing(row)
        block = groups[suite,task]
        if cell in block: raise ValueError('duplicate lockstep result')
        block[cell] = row
    common = defaultdict(int)
    samples, per_model = defaultdict(list), defaultdict(list)
    for (suite, task), block in groups.items():
        if len(block)!=10 or any(v['status']!='done' for v in block.values()): continue
        common[suite] += 1
        for (model,agent),row in block.items():
            time, score = row['net_us'], row.get('score_pp')
            if type(time) not in (int,float) or not isfinite(time) or time<=0:
                raise ValueError('invalid lockstep runtime')
            if (strict or score is not None) and (type(score) not in (int,float) or not 0<=score<=100):
                raise ValueError('missing or invalid lockstep score')
            label = 'first_party' if agent==FIRST[model] else agent
            samples[suite,model,label].append((time/60e6,score))
            per_model[f'{model}/{agent}'].append(time/60e6)
    if strict and common!={s:v[2] for s,v in SUITES.items()}:
        raise ValueError('expected Appendix H common task counts across both models')
    # The paper reports the mean of within-setting ratios, NOT a ratio of means.
    means = {k:mean(t for t,_ in observations) for k,observations in samples.items()}
    settings, by_agent = {}, defaultdict(list)
    for (suite,model,agent), minutes in sorted(means.items()):
        scores = [s for _,s in samples[suite,model,agent]]
        metrics = dict(minutes=minutes, relative=minutes/means[suite,model,'freehand'],
                       score_pp=mean(scores) if None not in scores else None)
        settings.setdefault(f'{suite}/{model}',{})[agent] = metrics
        by_agent[agent].append(metrics)
    macro = {a:{k:mean(r[k] for r in cells) if all(r[k] is not None for r in cells) else None
                for k in ('minutes','relative','score_pp')} for a,cells in by_agent.items()}
    # Keep the legacy per-model, task-weighted minutes for existing consumers.
    return dict(common=dict(common), dropped=len(groups)-sum(common.values()), settings=settings, macro=macro,
                minutes={k:mean(v) for k,v in per_model.items()})


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    cmd = parser.add_subparsers(dest='command',required=True)
    design = cmd.add_parser('plan')
    design.add_argument('--pricing',choices=RATE_CARDS,default=DEFAULT_PRICING)
    design.add_argument('--supplement',action='store_true',help='include v2 Appendix I')
    validation = cmd.add_parser('lockstep')
    validation.add_argument('file')
    validation.add_argument('--strict',action='store_true',help='require all 44 common tasks and scores')
    trial = cmd.add_parser('export')
    trial.add_argument('path'); trial.add_argument('suite'); trial.add_argument('task')
    trial.add_argument('repetition',type=int); trial.add_argument('score',type=float)
    trial.add_argument('--pricing',choices=RATE_CARDS,default=DEFAULT_PRICING,help='Appendix C single-model list prices')
    trial.add_argument('--probes',type=lines); trial.add_argument('--route'); trial.add_argument('--host')
    trial.add_argument('--concurrency',type=int)
    args = vars(parser.parse_args()); action = args.pop('command')
    if action=='plan':
        for row in plan(**args): print(json.dumps(row))
    else:
        print(json.dumps(lockstep(lines(args['file']),args['strict']) if action=='lockstep' else export(**args),allow_nan=False))
