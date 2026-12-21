"""Cross-check arXiv 2612.02442 v1/v2's rounded aggregate tables. Not a rerun."""
from collections import defaultdict
from html import unescape
import json
from pathlib import Path
import re
from statistics import mean
import argparse
from protocol import ASTRA, OPUS, CARBON, SOL, SONNET, FLASH, plan


def tables(file):
    source=Path(file).read_text(encoding='utf8')
    for table in re.findall(r'<table [^>]+>.*?</table>',source,re.S):
        rows=re.findall(r'<tr\b[^>]*>.*?</tr>',table,re.S)
        if len(rows)<2: continue # displayed equations
        def text(value):
            value=re.sub(r'<annotation\b.*?</annotation>','',value,flags=re.S)
            return ' '.join(unescape(re.sub('<[^>]+>','',value)).split())
        yield [[text(v) for v in re.findall(r'<t[dh][^>]*>(.*?)</t[dh]>',row,re.S)] for row in rows]


# Published labels, independent of the local suite counts and version pins.
SUITE = {'Terminal-Bench 4':'tb4', 'Terminal-Bench Science':'science', 'TB-Science':'science',
         'Agents’ Last Exam':'ale', 'OSWorld 2.1':'osworld', 'AutomationBench':'automation'}
MODEL = {'GPT-6-astra':ASTRA, 'Claude Opus 5.5':OPUS, 'Gemini 4 Carbon':CARBON,
         'GPT-6 Sol':SOL, 'Claude Sonnet 5.5':SONNET, 'DeepSeek V4.1 Flash':FLASH}
AGENT = {'Freehand':'freehand', 'Claude Code':'claude-code', 'Codex':'codex', 'Pi':'pi',
         'Gemini CLI':'gemini-cli', 'DeepSeek Harness':'deepseek-harness', 'OpenCode':'opencode',
         'mini-swe-agent':'mini-swe-agent', 'Freehand (w/o Self-Management)':'fixed90',
         'Freehand (+Codex Prompt+Tools)':'codex-tools', 'Terminus-2':'terminus-2',
         'DeepSeek Harness Minimal':'deepseek-harness-minimal'}


def verify_design(data, rev, detail_idx, jobs):
    """Consume each planned cell exactly once, using the paper as the expected grid."""
    sizes, versions, pending = {}, {}, {}
    for name,n,k,pins,_ in data[3][1:]:
        suite=SUITE[name]
        sizes[suite]=(int(n),int(k))
        for entry in pins.split('; '):
            if entry=='Freehand': continue
            name,version=entry.rsplit(' ',1)
            versions[suite,AGENT[name]]=version.replace('/', ' / ')
    for job in jobs:
        key=tuple(job[k] for k in ('group','suite','model','agent'))
        if key in pending: raise ValueError(f'duplicate planned cell {key}')
        pending[key]=job
    totals=defaultdict(int)
    def match(group,suite,model,agent,rounds=None,tasks=None):
        key=(group,suite,model,agent)
        job=pending.pop(key,None)
        n,k=sizes[suite]
        if group=='lockstep': n,k=tasks,1
        expected=dict(tasks=n,rounds=k,version=versions.get((suite,agent)),
                      reasoning=None if model==FLASH else 'high',pricing='v'+rev)
        if not job or any(job.get(f)!=v for f,v in expected.items()) or (rounds is not None and rounds!=k):
            raise ValueError(f'paper/plan mismatch {key}: expected {expected}, got {job}')
        totals[group]+=n*k
    for main,detail in zip(data[1][1:],data[detail_idx][1:]):
        if main[0] in SUITE: suite=SUITE[main[0]]
        if main[1]: model=MODEL[main[1]]
        match('main',suite,model,AGENT[detail[2]],len(detail[-1].split(',')))
    for row in data[detail_idx+1][1:]:
        if row[0]: suite={'TB4':'tb4','ALE':'ale'}[row[0].split()[0]]
        if row[1].startswith('Freehand ('):
            match('ablation',suite,ASTRA,AGENT[row[1]],len(row[-1].split(',')))
    for row in data[detail_idx+2][1:]:
        if row[0]: model=MODEL[row[0]]
        match('lower','tb4',model,AGENT[row[1]],len(row[-1].split(',')))
    for name,label,count,*_ in data[detail_idx+10][1:11]:
        model=MODEL[label]
        for agent in ('freehand','codex' if model==ASTRA else 'claude-code','pi','opencode','deepseek-harness'):
            match('lockstep',SUITE[name],model,agent,tasks=int(count))
    if rev=='2':
        for name,agent,*_ in data[16][1:]:
            if name in SUITE: suite=SUITE[name]
            if agent not in ('Freehand (Ours)','mini-swe-agent'):
                match('supplement',suite,ASTRA,AGENT[agent])
    if pending: raise ValueError(f'unexpected planned cells: {list(pending)}')
    return dict(totals)


def compare(report, rev, references):
    """Descriptive differences only. Require a complete matching study, not sample/demo runs."""
    if report.get('strict') not in (True,'main') or report.get('pricing')!='v'+rev:
        raise ValueError('need strict analysis from the same paper rate card')
    remaining=references.copy()
    deltas=[]
    for row in report['rounds']:
        if row['agent']!='freehand' or row['model'] not in (ASTRA,OPUS,CARBON): continue
        key=(row['suite'],row['model'])
        if key not in remaining: raise ValueError(f'unexpected or duplicate setting {key}')
        ref=remaining.pop(key)
        metrics=('score_pp','cost','aligned_minutes')
        deltas.append(dict(suite=key[0],model=key[1],**{m:row[m]['mean']-v for m,v in zip(metrics,ref)}))
    if remaining: raise ValueError('missing Freehand settings')
    return deltas


def check(file, report=None):
    data=list(tables(file))
    version = re.search(r'arXiv:2612\.02442v([12])\b',Path(file).read_text(encoding='utf8'))
    if not version: raise ValueError('expected FreeHand v1 or v2 arXiv HTML')
    rev = version[1]
    count, detail_idx = {'1':(15,4),'2':(17,5)}[rev]
    if (len(data)!=count or any(len(data[i])!=54 for i in [1,detail_idx]) or
            data[1][0][:3]!=['Benchmark','Model','Harness'] or data[detail_idx][0][-1]!='Per-round official scores'):
        raise ValueError(f'unexpected v{rev} table layout')
    counts=verify_design(data,rev,detail_idx,plan('v'+rev,supplement=rev=='2'))
    groups=defaultdict(dict); suite=model=None; rounds=0
    for main,detail in zip(data[1][1:],data[detail_idx][1:]):
        if main[0] and not main[0].startswith('('): suite=main[0]
        if main[1]: model=main[1]
        agent=main[2].split(' (')[0]
        metrics=list(map(float, main[3:]))
        scores=[float(v) for v in detail[-1].split(',')]
        if (agent!=detail[2] or abs(metrics[0]-mean(scores))>.11 or
                abs(metrics[2]-float(detail[5].split()[0]))>.11 or
                abs(metrics[1]-float(detail[4].split()[0]))>.011):
            raise ValueError(f'Tables 2 and {detail_idx+1} disagree: {suite}/{model}/{agent}')
        rounds+=len(scores)
        if agent in groups[suite,model]: raise ValueError('duplicate harness in table')
        groups[suite,model][agent]=metrics
    pairs=[]
    for (suite,model),cell in groups.items():
        first,=[name for name in ('Codex','Claude Code','Gemini CLI') if name in cell]
        pairs.append((cell['Freehand'],cell[first]))
    if len(pairs)!=11 or rounds!=175: raise ValueError('unexpected study grid')
    refs={(SUITE[s],MODEL[m]):cell['Freehand'] for (s,m),cell in groups.items()}
    headline=[v for (_,model),v in refs.items() if model!=CARBON]
    result=dict(planned_trials=counts,
                published_freehand_10_settings=dict(zip(('score_pp','cost','aligned_minutes'),map(mean,zip(*headline)))),
                source=f'arXiv:2612.02442v{rev}, rounded Tables 2 and {detail_idx+1}, not new trials',
                rounds=rounds, comparisons=sum(len(c)-1 for c in groups.values()), settings=len(pairs),
                score_gain_pp=mean(f[0]-b[0] for f,b in pairs),
                cost_reduction_pct=100*(1-mean(f[1] for f,b in pairs)/mean(b[1] for f,b in pairs)))

    if report is not None: result['local_minus_published']=compare(report,rev,refs)
    return result


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('paper',type=Path)
    parser.add_argument('--compare',type=Path,help='JSON report from analyze.py --strict-main or --strict')
    args=parser.parse_args()
    report=json.loads(args.compare.read_text(encoding='utf-8-sig')) if args.compare else None
    print(json.dumps(check(args.paper,report),indent=2,allow_nan=False))
