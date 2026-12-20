import json
from pathlib import Path
import tempfile
import unittest
from protocol import ASTRA, OPUS, SOL, SONNET, FIRST, arms, bill, calibration, export, lockstep, plan, times


class Protocol(unittest.TestCase):
    def test_barrier(self):
        from runner import block,execute
        import sys
        with tempfile.TemporaryDirectory() as td:
            fixture=Path(td)/'loop.py'
            fixture.write_text("import json\nj=json.loads(input())\nprint('READY',flush=True)\nassert input()=='START'\n"
                               "print(json.dumps(dict(j,net_us=2,status='done',score_pp=100,private='remove')))\n")
            jobs=block('lockstep','tb4',ASTRA,'test',1)
            rows=execute([sys.executable,str(fixture)],jobs,15)
            self.assertEqual(len(rows),5)
            self.assertTrue(all('private' not in r for r in rows))

    def test_rounds(self):
        rows = list(plan())
        self.assertEqual([sum(r['rounds'] for r in rows if r['group']==g) for g in ('main','ablation','lower')],[175,16,30])
        self.assertEqual(sum(r['tasks'] for r in rows if r['group']=='lockstep'),440)
        self.assertEqual(len([r for r in rows if r['group']=='main' and r['agent']!='freehand']),42)

    def test_paper_prices(self):
        usage=dict(cost_known=True,input_tokens=1000000,cache_write_tokens=1000000,output_tokens=0)
        self.assertEqual(bill(ASTRA,usage),10)
        self.assertEqual(bill(ASTRA,usage,'v2'),12.5)
        self.assertEqual(bill(OPUS,usage,'v2'),bill(OPUS,usage))
        self.assertIsNone(bill(ASTRA,{},'v2'))

    def test_api_union(self):
        def step(start,end,status=None):
            return dict(action='provider' if status is None else 'backoff',start_us=start,duration_us=end-start,http_status=status)
        trace = [step(1,10),step(7,15),step(14,17,429),step(16,18,503),step(20,25,408)]
        p = [dict(kind='api',model=ASTRA,route='r',epoch_ms=0,duration_us=200,reference_us=100),
             dict(kind='api',model=ASTRA,route='b',epoch_ms=0,duration_us=100,reference_us=100),
             dict(kind='host',host='a',concurrency=2,duration_us=200,reference_us=100)]
        factors=calibration(p,ASTRA,'r','a',2,1000000)
        self.assertEqual(factors['window_minutes'],60)
        result=times(30,trace,factors)
        self.assertEqual([result[k] for k in ('provider_us','net_us','exec_us','aligned_us')],[14,27,13,17])
        with self.assertRaises(ValueError): times(2,trace)

    def test_billing_export_and_reject_resumed(self):
        meta=dict(status='done',input_tokens=100,cached_tokens=30,cache_write_tokens=10,output_tokens=5,cost_known=True)
        self.assertAlmostEqual(bill(OPUS,meta),.000396)
        with tempfile.TemporaryDirectory() as d:
            p=Path(d); (p/'log').mkdir(); (p/'.state').mkdir()
            (p/'config.json').write_text(json.dumps(dict(model=OPUS,paper=True,thinking='high')))
            (p/'.state/meta.json').write_text(json.dumps(meta))
            trace=[dict(type='timing',seq=1,action='input',submission='x'),dict(type='timing',seq=2,action='provider',
                    submission='x',start_us=1,duration_us=5),dict(type='timing_summary',submission='x',
                    provider_us=5,duration_us=10,status='done')]
            log=p/'log/timeline.jsonl'; log.write_text('\n'.join(map(json.dumps,trace)))
            self.assertEqual(export(d,'tb4','a',1,50)['exec_us'],5)
            log.write_text(log.read_text()+'\n'+json.dumps(trace[-1]))
            with self.assertRaises(ValueError): export(d,'tb4','a',1,50)

    def test_lockstep_intersection(self):
        data=[dict(model=m,suite='tb4',task=t,agent=a,status='done',round=1,net_us=2) for m in (ASTRA,OPUS)
              for a in arms('tb4',m)[:5] for t in ('a','b')]
        data[1]['status']='failed'
        self.assertEqual(lockstep(data)['common'],{'tb4':1})


class Inference(unittest.TestCase):
    @staticmethod
    def trials():
        for model in (ASTRA,OPUS,SOL,SONNET):
            for agent in ('freehand',FIRST[model]):
                change = (10 if model in (ASTRA,OPUS) else -10) if agent=='freehand' else 0
                for task in ('one','two','three'):
                    for r in range(1,3):
                        yield dict(suite='tb4',task=task,round=r,agent=agent,model=model,score_pp=40+r+change,
                                   net_us=200,cost=1 if change else 2,edits=int(task=='two'))

    def test_inference(self):
        from analyze import analyze
        rows=list(self.trials())
        a=analyze(rows,boot=300,perm=300)
        self.assertEqual(a,analyze(list(reversed(rows)),boot=300,perm=300))
        json.dumps(a,allow_nan=False)
        self.assertEqual([r['delta'] for r in a['interactions']],[20,20,20])
        self.assertEqual(a['aggregates']['first_party/cost']['macro']['cost_reduction'],.5)
        self.assertTrue(all(r['p_holm']>=r['p'] for r in a['paired']))
        with self.assertRaises(ValueError): analyze(rows[:-1],boot=10,perm=10)
        with self.assertRaises(ValueError): analyze(rows+rows)
        with self.assertRaises(ValueError): analyze(rows,strict=True)

    def test_mixed_price_cards(self):
        from analyze import analyze
        rows=list(self.trials())
        rows[-1]['pricing']='v2'
        with self.assertRaisesRegex(ValueError,'mixed cost pricing'): analyze(rows)

    def test_full_design(self):
        from analyze import analyze
        rows=[dict(suite=a['suite'],model=a['model'],agent=a['agent'],task=str(t),round=r,
                   score_pp=40+t%10+int(a['agent']=='freehand'),net_us=100,aligned_us=200,cost=5)
              for a in plan() if a['group']!='lockstep' for t in range(a['tasks']) for r in range(1,a['rounds']+1)]
        result=analyze(rows,strict=True,boot=12,perm=20)
        scores=[x for x in result['paired'] if x['metric']=='score_pp' and x['family']=='main']
        self.assertEqual(len(scores),42)
        self.assertEqual(sum('p_holm_first_party' in x for x in scores),11)
        self.assertEqual(len(result['aggregates']['first_party/score_pp']['macro']['omit_suite']),5)

    def test_paper_resample_counts(self):
        from analyze import analyze
        rows=[dict(r,score_pp=50) for r in self.trials() if r['model']==ASTRA]
        for r in rows:
            if r['agent']!='freehand': r['agent']='fixed90'
        report=analyze(rows)
        self.assertEqual(report['bootstrap'],20000);self.assertEqual(report['permutations'],50000)
        score=next(r for r in report['paired'] if r['metric']=='score_pp')
        self.assertTrue(score['equivalent_3pp']);self.assertEqual(score['p'],1)

if __name__=='__main__': unittest.main()
