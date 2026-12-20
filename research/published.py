"""Cross-check arXiv 2612.02442 v1/v2's rounded aggregate tables. Not a rerun."""
from collections import defaultdict
from html import unescape
import json
from pathlib import Path
import re
from statistics import mean
import sys


def tables(file):
    source=Path(file).read_text(encoding='utf8')
    for table in re.findall(r'<table [^>]+>.*?</table>',source,re.S):
        rows=re.findall(r'<tr\b[^>]*>.*?</tr>',table,re.S)
        if len(rows)<2: continue # displayed equations
        def text(value):
            value=re.sub(r'<annotation\b.*?</annotation>','',value,flags=re.S)
            return ' '.join(unescape(re.sub('<[^>]+>','',value)).split())
        yield [[text(v) for v in re.findall(r'<t[dh][^>]*>(.*?)</t[dh]>',row,re.S)] for row in rows]


def check(file):
    data=list(tables(file))
    version = re.search(r'arXiv:2612\.02442v([12])\b',Path(file).read_text(encoding='utf8'))
    if not version: raise ValueError('expected FreeHand v1 or v2 arXiv HTML')
    rev = version[1]
    count, detail_idx = {'1':(15,4),'2':(17,5)}[rev]
    if (len(data)!=count or any(len(data[i])!=54 for i in [1,detail_idx]) or
            data[1][0][:3]!=['Benchmark','Model','Harness'] or data[detail_idx][0][-1]!='Per-round official scores'):
        raise ValueError(f'unexpected v{rev} table layout')
    groups=defaultdict(dict); suite=model=None; rounds=0
    for main,detail in zip(data[1][1:],data[detail_idx][1:]):
        if main[0] and not main[0].startswith('('): suite=main[0]
        if main[1]: model=main[1]
        agent=main[2].split(' (')[0]
        metrics=list(map(float, main[3:]))
        scores=[float(v) for v in detail[-1].split(',')]
        if (agent!=detail[2] or abs(metrics[0]-mean(scores))>.11 or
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
    return dict(source=f'arXiv:2612.02442v{rev}, rounded Tables 2 and {detail_idx+1}, not new trials',
                rounds=rounds, comparisons=sum(len(c)-1 for c in groups.values()), settings=len(pairs),
                score_gain_pp=mean(f[0]-b[0] for f,b in pairs),
                cost_reduction_pct=100*(1-mean(f[1] for f,b in pairs)/mean(b[1] for f,b in pairs)))

if __name__=='__main__': print(json.dumps(check(sys.argv[1]),indent=2))
