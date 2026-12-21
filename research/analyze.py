"""Task-paired inference (Appendices D through G). No network, shell or model access."""
import argparse
import json
from collections import defaultdict
from math import isfinite
import numpy as np
from scipy import stats
from protocol import ASTRA, OPUS, SOL, SONNET, FLASH, FIRST, MINIMAL, RATE_CARDS, lines, plan, validate_execution, validate_timing

SEED, BOOT, PERM = 20261201, 20_000, 50_000


def interval(x, level=.95):
    p = (1-level)/2
    return np.quantile(x,[p,1-p]).tolist()


def holm(rows, name):
    ordered = sorted(rows,key=lambda x:x['p'])
    prev = 0.
    for i, row in enumerate(ordered):
        prev = row[name] = min(1.,max(prev,(len(ordered)-i)*row['p']))


def flip(null, delta):
    return (1 + int((np.abs(null)>=abs(delta)-1e-12).sum()))/(1+len(null))


def inference(arrays, rng, boot=BOOT, perm=PERM):
    """Two arrays for a pair, four for a paired tier interaction. Shape (tasks, rounds)."""
    n = len(arrays[0])
    weights = [1,-1] if len(arrays)==2 else [1,-1,-1,1]
    if len(arrays)==8: weights = [0.5,-0.5,-0.5,0.5]*2
    if n < 2 or any(a.shape[0]!=n or not np.isfinite(a).all() for a in arrays):
        raise ValueError('need at least two complete paired tasks')
    diffs = sum(w*a.mean(1) for w,a in zip(weights,arrays))
    delta = diffs.mean()
    draws = np.zeros((len(arrays), boot)); null = np.empty(perm)
    # Bound peak memory even for AutomationBench. Hold the task draw fixed
    # across arms, but sample each arm's rounds independently for every copy.
    for offset in range(0,boot,128):
        size = min(128,boot-offset)
        tasks = rng.integers(n,size=(size,n,1))
        for j,a in enumerate(arrays):
            k = a.shape[1]
            rounds = rng.integers(k,size=(size,n,k))
            draws[j,offset:offset+size] = a[tasks,rounds].mean((1,2))
    dist = np.asarray(weights) @ draws
    for offset in range(0,perm,512):
        signs = 2*rng.integers(2,size=(min(512,perm-offset),n),dtype=np.int8)-1
        null[offset:offset+len(signs)] = (signs*diffs).mean(1)
    p_t = stats.ttest_1samp(diffs,0.).pvalue if np.ptp(diffs)>0 else float(delta==0)
    p_w = stats.wilcoxon(diffs,alternative='two-sided',method='asymptotic').pvalue if diffs.any() else 1.
    row = dict(n=n, delta=delta, ci95=interval(dist), ci90=interval(dist,.90),
               p=flip(null,delta), p_t=float(p_t), p_wilcoxon=float(p_w))
    if len(arrays)==2:
        row.update(freehand=arrays[0].mean(),baseline=arrays[1].mean())
    return row, dist, null, draws


def aggregate(collection, weighted):
    suites = sorted({c[0] for c in collection})
    rows = [c[1] for c in collection]
    w = np.array([r['n'] if weighted else 1 for r in rows])
    def avg(a): return np.average(a,weights=w,axis=0)
    delta = avg([r['delta'] for r in rows]); count = len(rows)
    null = avg([c[3] for c in collection]); dist = avg([c[2] for c in collection])
    direction = 1 if rows[0]['metric'] in ('score_pp','partial_credit_pp') else -1
    wins = sum(r['delta']*direction>0 for r in rows)
    nonzero = sum(r['delta']!=0 for r in rows)
    result = dict(settings=count, delta=delta, ci95=interval(dist), p=flip(null,delta),
                  wins=int(wins), sign_p=stats.binomtest(wins,nonzero).pvalue if nonzero else 1.,
                  omit_suite={})
    if rows[0]['metric']=='cost' and all(r['baseline']>0 for r in rows):
        result['cost_reduction'] = 1-avg([r['freehand'] for r in rows])/avg([r['baseline'] for r in rows])
        result['average_reduction'] = avg([1-r['ratio'] for r in rows])
        f,b = avg([c[4] for c in collection]);
        if (b>0).all(): result['reduction_ci95']=interval(1-f/b)
    if len(suites)>1:
        for suite in suites:
            keep = np.array([c[0]!=suite for c in collection])
            def subset(values): return np.average(np.asarray(values)[keep],weights=w[keep],axis=0)
            d = subset([r['delta'] for r in rows])
            result['omit_suite'][suite] = dict(delta=d,ci95=interval(subset([c[2] for c in collection])),
                                               p=flip(subset([c[3] for c in collection]),d))
    return result


def analyze(records, strict=False, boot=BOOT, perm=PERM, seed=SEED):
    cells = defaultdict(dict); rng = np.random.default_rng(seed)
    price_cards = set()
    for row in records:
        if row.get('group')=='lockstep':
            raise ValueError('analyze lockstep trials separately with protocol.py lockstep')
        if row.get('cost') is not None:
            price_cards.add(row.get('pricing','v1'))  # pre-versioned exports used v1
            if not price_cards.issubset(RATE_CARDS): raise ValueError('unknown cost pricing')
            if len(price_cards)>1: raise ValueError('mixed cost pricing; re-export on a single rate card')
        key = (row['suite'],row['model'],row['agent']); trial = (row['task'],row['round'])
        if not all(isinstance(s,str) and s for s in (*key,row['task'])) or type(row['round'])!=int or row['round']<1:
            raise ValueError('invalid trial identity')
        if trial in cells[key]: raise ValueError(f'duplicate {key} {trial}')
        for metric in ('score_pp','partial_credit_pp','cost','net_us','aligned_us','turns','edits','input_tokens'):
            x = row.get(metric)
            if x is not None and (type(x) not in (int,float) or not isfinite(x) or x<0 or (metric.endswith('_pp') and x>100)):
                raise ValueError('invalid '+metric)
        if row.get('score_pp') is None: raise ValueError('missing verifier score')
        cells[key][trial] = row
    if not cells: raise ValueError('empty trial file')
    if strict:
        for suite in {key[0] for key in cells}:
            if len({frozenset(t for t,r in group) for key,group in cells.items() if key[0]==suite})!=1:
                raise ValueError('models on different task sets')
        expected = {(r['suite'],r['model'],r['agent']):r for r in plan() if r['group']!='lockstep'}
        if strict=='main': expected={k:v for k,v in expected.items() if v['group']=='main'}
        if cells.keys()!=expected.keys(): raise ValueError('expected complete study matrix')
        for key,cell in cells.items():
            planned=expected[key]
            for record in cell.values():
                if not record.get('status') or record.get('net_us') is None:
                    raise ValueError('missing trial status or net time')
                validate_execution(planned,record)
                validate_timing(record)
    paired, cohorts, report, checks = [],defaultdict(list),[],{}
    for key in sorted(cells):
        suite,model,agent=key; cell=cells[key]
        tasks=sorted({t for t,k in cell}); rounds=sorted({k for t,k in cell})
        if len(cell)!=len(tasks)*len(rounds) or rounds!=list(range(1,len(rounds)+1)):
            raise ValueError(f'incomplete trial grid: {key}')
        if strict and (len(tasks),len(rounds))!=(expected[key]['tasks'],expected[key]['rounds']):
            raise ValueError(f'unexpected trial grid: {key}')
        def matrix(data, metric):
            if not all(row.get(metric) is not None for row in data.values()): return None
            scale = 60e6 if metric.endswith('_us') else 1
            return np.array([[data[t,r][metric]/scale for r in rounds] for t in tasks])
        summary=dict(suite=suite,model=model,agent=agent,n=len(tasks),rounds=len(rounds))
        if not strict and agent=='freehand' and not any(k[:2]==key[:2] and k[2]!='freehand' for k in cells):
            raise ValueError('a comparison arm is required')
        ref = cells.get((suite,model,'freehand'))
        if not ref or ref.keys()!=cell.keys(): raise ValueError(f'unmatched tasks/rounds: {key}')
        for metric in ('score_pp','partial_credit_pp','cost','net_us','aligned_us','input_tokens','turns','edits'):
            name = metric.replace('_us','_minutes')
            base,fh=matrix(cell,metric),matrix(ref,metric)
            if base is None or fh is None:
                if strict and model!=FLASH and metric in ('aligned_us','cost'):
                    raise ValueError(f'missing {metric} in {key}')
                continue
            means=base.mean(0)
            summary[name]=dict(mean=means.mean(),per_round=means.tolist(),sd=float(means.std(ddof=1)) if len(rounds)>1 else None)
            if metric=='edits':
                # Table 8 reports one complete round, not cherry-picked successful tasks.
                first=base[:,0]; edited=first[first>0]
                summary['round_one_edits']=dict(fraction=len(edited)/len(first),all=first.mean(),
                                                edited=edited.mean() if len(edited) else None)
            if agent=='freehand' or metric in ('turns','edits','input_tokens'): continue
            row,dist,null,draws=inference([fh,base],rng,boot,perm)
            family='ablation' if agent in ('fixed90','codex-tools') else 'lower' if model in (SOL,SONNET,FLASH) else 'main'
            if agent in MINIMAL: family='supplement'
            row.update(suite=suite,model=model,agent=agent,metric=name,family=family)
            if metric=='cost' and base.mean()>0:
                row['ratio']=fh.mean()/base.mean()
                if (draws[1]>0).all(): row['ratio_ci95']=interval(draws[0]/draws[1])
            if metric=='score_pp' and agent=='fixed90':
                lo,hi=row['ci90'];row['equivalent_3pp']=lo>-3 and hi<3
            paired.append(row)
            if (family=='main' and agent==FIRST.get(model)) or family=='ablation':
                label = 'first_party' if family=='main' else agent
                cohorts[label,name].append((suite,row,dist,null,draws))
            if metric=='score_pp' and suite=='tb4':
                checks[model,agent]=tasks,fh,base
        report.append(summary)
    for family in ('main','ablation','lower','supplement'):
        for metric in sorted({r['metric'] for r in paired}):
            group=[r for r in paired if r['family']==family and r['metric']==metric]
            holm(group,'p_holm')
            if family=='main': holm([r for r in group if r['agent']==FIRST.get(r['model'])],'p_holm_first_party')
    aggregates={}
    for (label,metric),collection in cohorts.items():
        aggregates[label+'/'+metric]={k:aggregate(collection,k=='micro') for k in ('macro','micro')}
    interactions=[]; pooled=[]
    for high,low,agent in ((ASTRA,SOL,'codex'),(OPUS,SONNET,'claude-code')):
        if (high,agent) not in checks or (low,agent) not in checks: continue
        hi,lo=checks[high,agent],checks[low,agent]
        if hi[0]!=lo[0]: raise ValueError('unmatched capability-reversal task IDs')
        row,*_=inference([*hi[1:],*lo[1:]],rng,boot,perm)
        pooled.extend([*hi[1:],*lo[1:]])
        row.update(high=high,low=low,agent=agent);interactions.append(row)
    holm(interactions,'p_holm')
    if len(pooled)==8:
        if checks[ASTRA,'codex'][0]!=checks[OPUS,'claude-code'][0]: raise ValueError('unmatched families')
        row,*_=inference(pooled,rng,boot,perm)
        row.update(agent='pooled');interactions.append(row)
    return dict(seed=seed,bootstrap=boot,permutations=perm,strict=strict,pricing=next(iter(price_cards),None),rounds=report,
                paired=paired,aggregates=aggregates,interactions=interactions)


if __name__=='__main__':
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('trials')
    mode=p.add_mutually_exclusive_group()
    mode.add_argument('--strict',action='store_true')
    mode.add_argument('--strict-main',action='store_const',const='main',dest='strict',
                      help='require only the full Table 2 study, without lower-tier or ablation runs')
    args=p.parse_args()
    print(json.dumps(analyze(lines(args.trials),args.strict),allow_nan=False,indent=2))
