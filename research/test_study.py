import json
from pathlib import Path
import tempfile
import unittest
from protocol import ASTRA, OPUS, SOL, SONNET, FLASH, FIRST, arms, bill, calibration, export, lockstep, plan, times, validate_execution, validate_timing


class Protocol(unittest.TestCase):
    def test_barrier(self):
        from runner import block,execute
        import sys
        with tempfile.TemporaryDirectory() as td:
            fixture=Path(td)/'loop.py'
            fixture.write_text("import json\nj=json.loads(input())\nprint('READY',flush=True)\nassert input()=='START'\n"
                               "print(json.dumps(dict(j,wall_us=3,excluded_us=1,net_us=2,provider_us=1,exec_us=1,status='done',score_pp=100,private='remove')))\n")
            jobs=block('lockstep','tb4',ASTRA,'test',1)
            rows=execute([sys.executable,str(fixture)],jobs,15)
            self.assertEqual(len(rows),5)
            self.assertTrue(all('private' not in r for r in rows))

    def test_rounds(self):
        rows = list(plan())
        self.assertEqual([sum(r['rounds'] for r in rows if r['group']==g) for g in ('main','ablation','lower')],[175,16,30])
        self.assertEqual(sum(r['tasks'] for r in rows if r['group']=='lockstep'),440)
        self.assertEqual(len([r for r in rows if r['group']=='main' and r['agent']!='freehand']),42)

    def test_paper_versions_and_trial_counts(self):
        from runner import block
        rows=list(plan(supplement=True))
        totals={g:sum(r['tasks']*r['rounds'] for r in rows if r['group']==g) for g in {r['group'] for r in rows}}
        self.assertEqual(totals,dict(main=24585,ablation=1260,lower=1890,lockstep=440,supplement=1260))
        self.assertEqual(len(block('supplement','tb4',ASTRA,'fixture',1)),2)
        with self.assertRaises(ValueError): list(plan('v1',supplement=True))
        for group in ('main','lockstep'):
            def pinned(suite,agent):
                return next(j for j in block(group,suite,OPUS,'fixture',1) if j['agent']==agent)
            self.assertEqual(pinned('osworld','claude-code')['version'],'2.1.170')
            for suite in ('osworld','automation'):
                self.assertEqual(pinned(suite,'pi')['version'],'1.5.2')
            for suite in ('ale','science'):
                job=dict(pinned(suite,'pi'),score_pp=100)
                for version in ('0.87.1','1.5.2'): validate_execution(job,dict(job,version=version))
                for version in ('0.87.1 / 1.5.2','2.0',None):
                    with self.assertRaises(ValueError): validate_execution(job,dict(job,version=version))
                with self.assertRaises(ValueError): validate_execution(job,dict(job,reasoning='low'))

    def test_paper_prices(self):
        usage=dict(cost_known=True,input_tokens=1000000,cache_write_tokens=1000000,output_tokens=0)
        self.assertEqual(bill(ASTRA,usage,'v1'),10)
        self.assertEqual(bill(ASTRA,usage),12.5)
        self.assertIsNone(bill(FLASH,dict(usage,cost_usd=1)))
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

    def test_clock_audit(self):
        row=times(100,[dict(action='provider',start_us=20,duration_us=40),
                       dict(action='backoff',start_us=60,duration_us=20,http_status=429)],
                  dict(rho_api=2,median_api=1,rho_exec=4))
        validate_timing(row)
        self.assertEqual(row['aligned_us'],30)
        for k in ('provider_us','exec_us','net_us','excluded_us','wall_us','aligned_us'):
            with self.assertRaises(ValueError): validate_timing(dict(row,**{k:row[k]+1}))
        with self.assertRaises(ValueError): validate_timing(dict(row,calibration=None))
        with self.assertRaises(ValueError): validate_timing(dict(net_us=80))
        with self.assertRaises(ValueError): times(True,[])
        with self.assertRaises(ValueError): calibration([],ASTRA,'r','h',0,0)

    def test_billing_export_and_reject_resumed(self):
        meta=dict(status='done',input_tokens=100,cached_tokens=30,cache_write_tokens=10,output_tokens=5,cost_known=True)
        self.assertAlmostEqual(bill(OPUS,meta),.000396)
        with tempfile.TemporaryDirectory() as d:
            p=Path(d); (p/'log').mkdir(); (p/'.state').mkdir()
            (p/'config.json').write_text(json.dumps(dict(model=OPUS,paper=True,thinking='high',stream=False,prompt_cache_key=False)))
            (p/'.state/meta.json').write_text(json.dumps(meta))
            trace=[dict(type='timing',seq=1,action='input',submission='x',start_us=0,duration_us=1),dict(type='timing',seq=2,action='provider',
                    submission='x',start_us=1,duration_us=5),dict(type='timing_summary',submission='x',
                    provider_us=5,duration_us=10,upstream_backoff_us=0,paper_net_us=10,paper_exec_us=5,status='done')]
            log=p/'log/timeline.jsonl'; log.write_text('\n'.join(map(json.dumps,trace)))
            (p/'.state/meta.json').write_text(json.dumps(dict(meta,cost_usd=.000198)))
            record=export(d,'tb4','a',1,50)
            self.assertEqual(record['exec_us'],5)
            self.assertAlmostEqual(record['runtime_cost_usd'],.000198)
            self.assertAlmostEqual(record['cost'],.000396)
            for broken in (dict(trace[1],start_us=0),dict(trace[1],duration_us=4),dict(trace[1],seq=3)):
                log.write_text('\n'.join(map(json.dumps,[trace[0],broken,trace[-1]])))
                with self.assertRaises(ValueError): export(d,'tb4','a',1,50)
            log.write_text('\n'.join(map(json.dumps,trace+[trace[-1]])))
            with self.assertRaises(ValueError): export(d,'tb4','a',1,50)

    def test_lockstep_intersection(self):
        data=[dict(model=m,suite='tb4',task=t,agent=a,status='done',round=1,net_us=2) for m in (ASTRA,OPUS)
              for a in arms('tb4',m)[:5] for t in ('a','b')]
        data[1]['status']='failed'
        self.assertEqual(lockstep(data)['common'],{'tb4':1})


    def test_lockstep_macro(self):
        # Two science tasks vs. twenty automation tasks: their settings get equal weight.
        rows=[]
        for job in plan():
            if job['group']!='lockstep': continue
            for i in range(job['tasks']):
                slow=job['suite']=='science'
                time=(12 if slow else 1) if job['agent']=='pi' else (4 if slow else 1)
                rows.append(dict(job,task=str(i),round=1,status='done',**times(int(time*60e6),[]),
                                 version=(job.get('version') or '').split(' / ')[0],score_pp=100 if slow else 0))
        result=lockstep(rows,strict=True)
        self.assertEqual(len(result['settings']),10)
        self.assertEqual(result['macro']['pi']['relative'],1.4)  # (3+1+1+1+1)/5, not 16/8
        self.assertEqual(result['macro']['pi']['minutes'],3.2)
        self.assertEqual(result['macro']['first_party']['score_pp'],20)
        self.assertEqual(result['macro']['freehand']['minutes'],1.6)
        with self.assertRaises(ValueError): lockstep(rows[1:],strict=True)
        with self.assertRaises(ValueError): lockstep([dict(rows[0],round=2)])
        with self.assertRaises(ValueError): lockstep(rows+rows[:1])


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
        rows=[dict(a,task=str(t),round=r,status='done',version=(a.get('version') or '').split(' / ')[0],
                   score_pp=100*((t+int(a['agent']=='freehand'))%2),cost=None if a['model']==FLASH else 5,
                   **times(100,[],None if a['model']==FLASH else dict(rho_api=1,median_api=1,rho_exec=.5)))
              for a in plan() if a['group']!='lockstep' for t in range(a['tasks']) for r in range(1,a['rounds']+1)]
        result=analyze(rows,strict=True,boot=12,perm=20)
        scores=[x for x in result['paired'] if x['metric']=='score_pp' and x['family']=='main']
        self.assertEqual(len(scores),42)
        self.assertEqual(sum('p_holm_first_party' in x for x in scores),11)
        self.assertEqual(len(result['aggregates']['first_party/score_pp']['macro']['omit_suite']),5)

        main=[r for r in rows if r['group']=='main']
        result=analyze(main,strict='main',boot=12,perm=20)
        from published import compare
        refs={(r['suite'],r['model']):[50,2,1] for r in main if r['agent']=='freehand'}
        gaps=compare(result,'2',refs)
        self.assertEqual(len(gaps),11)
        self.assertTrue(all(g['cost']==3 for g in gaps))
        with self.assertRaises(ValueError): compare(result,'1',refs)
        with self.assertRaises(ValueError): analyze(main[:-1],strict='main',boot=10,perm=10)
        with self.assertRaisesRegex(ValueError,'binary'):
            validate_execution(main[0],dict(main[0],score_pp=40))
        next(r for r in main if r['agent']=='pi')['version']='wrong'
        with self.assertRaisesRegex(ValueError,'pinned pi'): analyze(main,strict='main',boot=10,perm=10)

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
