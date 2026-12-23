"""Paired frank coding study. Plans are offline; only an explicit isolated driver executes trials."""
import argparse
from collections import Counter
from hashlib import sha256
import json
from math import isfinite
from pathlib import Path
from statistics import mean
import subprocess
import sys

from runner import execute

TASKS = Path(__file__).resolve().parents[1]/'tests'/'coding-tasks.mjs'
ARMS = ('microsoft','candidate')
COUNTS = ('net_us','wall_us','provider_us','exec_us','turns','edits','input_tokens','cached_tokens',
          'output_tokens','cache_write_tokens','tool_calls','unexpected_files','regressions')


def design(ids, rounds):
    if type(rounds)!=int or not 1<=rounds<=100 or not ids or len(set(ids))!=len(ids):
        raise ValueError('expected distinct tasks and 1..100 rounds')
    for r in range(1,rounds+1):
        for i,task in enumerate(ids):
            for agent in (ARMS if (r+i)%2 else ARMS[::-1]):
                yield dict(task=task,round=r,agent=agent)


def plan(args):
    ids=json.loads(subprocess.check_output(['node',str(TASKS),'catalog'],encoding='utf8'))
    jobs=list(design(ids,args.rounds))
    if min(args.timeout,args.max_turns,args.trial_cents)<1: raise ValueError('limits must be positive')
    return dict(suite='frank-coding-v2',suite_sha256=sha256(TASKS.read_bytes()).hexdigest(),
                model=args.model,reasoning='high',rounds=args.rounds,tasks=ids,max_turns=args.max_turns,
                timeout_s=args.timeout,trial_cents=args.trial_cents,max_cents=len(jobs)*args.trial_cents,
                trials=len(jobs),jobs=jobs)


def clean(job, row):
    """Keep only matched identifiers and numeric verifier/telemetry fields."""
    keys=('task','round','agent','model','suite','suite_sha256','reasoning')
    if any(row.get(k)!=job[k] for k in keys) or type(row['round'])!=int:
        raise ValueError('wrong trial identity')
    out={k:job[k] for k in keys}
    if row.get('status') not in ('done','timeout','failed','turn_limit','budget','refused','oom'):
        raise ValueError('unrecognized status; infrastructure errors are not model scores')
    out['status']=row['status']
    for k in (*COUNTS,'score_pp','partial_credit_pp','cost'):
        v=row.get(k)
        if v is not None:
            if k in COUNTS and type(v)!=int: raise ValueError(k)
            if type(v) not in (int,float) or not isfinite(v) or v<0: raise ValueError(k)
        out[k]=v
    if out['score_pp'] not in (0,100) or out['net_us'] is None or out['cost'] is None:
        raise ValueError('expected binary verifier score, net time and measured USD cost')
    if out['partial_credit_pp'] is None or out['partial_credit_pp']>100: raise ValueError('missing/invalid functional score')
    if any(out[k] is None for k in ('unexpected_files','regressions','turns')):
        raise ValueError('missing workspace checks or turn count')
    if out['score_pp']==100 and (out['partial_credit_pp']!=100 or out['unexpected_files'] or out['regressions']):
        raise ValueError('verifier success contradicts grade')
    if out['cost']>job['trial_cents']/100 or out['turns']>job['max_turns']:
        raise ValueError('driver exceeded trial limits; reconcile before continuing')
    if (out['cached_tokens'] or 0)+(out['cache_write_tokens'] or 0)>(out['input_tokens'] or 0):
        raise ValueError('inconsistent input usage')
    return out


def summarize(ids, rounds, rows, mode):
    cells={}
    for row in rows:
        key=(row['task'],row['round'],row['agent'])
        if type(key[1])!=int or key in cells: raise ValueError('invalid or duplicate trial')
        cells[key]=row
    expected={(j['task'],j['round'],j['agent']) for j in design(ids,rounds)}
    if cells.keys()!=expected: raise ValueError('incomplete or mismatched paired grid; no aggregate')
    results={}; by_task={t:{} for t in ids}
    for arm in ARMS:
        data=[r for r in rows if r['agent']==arm]
        wins=[]
        for task in ids:
            attempts=[cells[task,r,arm] for r in range(1,rounds+1)]
            passed=sum(x['score_pp']==100 for x in attempts)
            by_task[task][arm]=passed
            wins.append(passed)
        def total(k):
            return None if any(x.get(k) is None for x in data) else sum(x[k] for x in data)
        cost=total('cost')
        results[arm]=dict(trials=len(data),verified=sum(wins),status=dict(Counter(x['status'] for x in data)),
            success_pp=100*mean(wins)/rounds,any_round_pp=100*mean(w>0 for w in wins),
            all_rounds_pp=100*mean(w==rounds for w in wins),functional_pp=mean(x['partial_credit_pp'] for x in data),
            total_usd=cost,usd_per_success=cost/sum(wins) if cost is not None and sum(wins) else None,
            totals={k:total(k) for k in COUNTS})
    delta=[100*(v['candidate']-v['microsoft'])/rounds for v in by_task.values()]
    return dict(mode=mode,independent_tasks=len(ids),rounds=rounds,arms=results,successes_by_task=by_task,
                paired_delta_pp=mean(delta),wins=sum(d>0 for d in delta),ties=delta.count(0),losses=sum(d<0 for d in delta))


def read(file):
    return json.loads(file.read_text(encoding='utf-8-sig'))


def report_replay(data):
    if data['suite']!='coding-replay-v2' or data['mode']!='scripted': raise ValueError('not a v2 replay')
    ids=list(dict.fromkeys(x['task'] for x in data['summary']))
    if len(ids)!=10: raise ValueError('expected ten tasks in coding-replay-v2')
    rows=[]
    for s in data['samples']:
        checks=list(s['checks'].values())
        if (not checks or not all(type(c)==bool for c in checks) or
                s['functional_pp']!=100*sum(checks)/len(checks) or
                type(s['success'])!=bool or s['exact'] is not True or
                not all(type(s[k])==int and s[k]>=0 for k in ('wall_us','turns','tool_calls')) or
                s['success']!=(s['functional_pp']==100 and not s['unexpected'] and not s['regressions'])):
            raise ValueError('inconsistent replay grade')
        rows.append(dict(task=s['task'],agent=s['arm'],
                         round=s['round'],score_pp=100*int(s['success']),partial_credit_pp=s['functional_pp'],
                         status='done',wall_us=s['wall_us'],turns=s['turns'],tool_calls=s['tool_calls'],
                         unexpected_files=len(s['unexpected']),regressions=len(s['regressions'])))
    return dict(suite=data['suite'],fixtures_sha256=data['fixtures_sha256'],builds=data['builds'],
                **summarize(ids,4,rows,'scripted'))


def study(folder, spec=None, driver=None):
    """A durable intent marker prevents an ambiguous trial being silently run twice."""
    marker=folder/'pending.json'
    manifest=folder/'manifest.json'
    if driver:
        folder.mkdir(exist_ok=True)
        if not manifest.exists():
            if any(folder.iterdir()): raise ValueError('expected an empty study directory')
            with manifest.open('x',encoding='utf8') as f: json.dump(spec,f,indent=2)
        if spec!=read(manifest): raise ValueError('changed experiment or driver; use a new directory')
    else:
        spec=read(manifest)
    if marker.exists(): raise ValueError('ambiguous or running trial; reconcile pending.json before resuming')
    rows=[]
    if (spec['jobs']!=list(design(spec['tasks'],spec['rounds'])) or
            spec['trials']!=len(spec['jobs']) or spec['max_cents']!=spec['trials']*spec['trial_cents']):
        raise ValueError('damaged job grid')
    for index,cell in enumerate(spec['jobs']):
        job={k:v for k,v in spec.items() if k not in ('jobs','tasks')}
        job.update(cell)
        dest=folder/f'{index:05}.json'
        if not dest.exists():
            if not driver: raise ValueError(f'incomplete study; missing {dest.name}')
            with marker.open('x',encoding='utf8') as f: json.dump(cell,f)
            # Another invocation may have completed this slot between the existence test and claim.
            if not dest.exists():
                result,=execute(driver,[job],spec['timeout_s']+60)
                data=clean(job,result)
                temp=dest.with_suffix('.tmp')
                with temp.open('x',encoding='utf8') as f: json.dump(data,f,allow_nan=False)
                temp.replace(dest)
            marker.unlink()
        rows.append(clean(job,read(dest)))
    return dict(model=spec['model'],suite=spec['suite'],suite_sha256=spec['suite_sha256'],
                driver_sha256=spec['driver_sha256'],**summarize(spec['tasks'],spec['rounds'],rows,'external-driver'))


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    actions=parser.add_subparsers(dest='action',required=True)
    for action in ('plan','run'):
        sub=actions.add_parser(action)
        sub.add_argument('--model',required=True)
        sub.add_argument('--rounds',type=int,default=2)
        sub.add_argument('--trial-cents',type=int,required=True)
        sub.add_argument('--max-turns',type=int,default=50)
        sub.add_argument('--timeout',type=int,default=600)
        if action=='run':
            sub.add_argument('folder',type=Path)
            sub.add_argument('--budget-cents',type=int,required=True)
            sub.add_argument('--execute-driver',type=Path,required=True)
    actions.add_parser('report').add_argument('path',type=Path)
    args=parser.parse_args()
    if args.action=='report':
        return study(args.path) if args.path.is_dir() else report_replay(read(args.path))
    spec=plan(args)
    if args.action=='plan': return spec
    if args.budget_cents<spec['max_cents']: parser.error('budget cannot cover every planned trial at its cap')
    if not args.execute_driver.is_absolute(): parser.error('use an absolute trusted driver path')
    driver=args.execute_driver.resolve(strict=True)
    spec['driver_sha256']=sha256(driver.read_bytes()).hexdigest()
    command=[sys.executable,str(driver)] if driver.suffix=='.py' else [str(driver)]
    return study(args.folder,spec,command)


if __name__=='__main__':
    print(json.dumps(main(),indent=2,allow_nan=False))
