"""Offline controls: no solver, network, external driver or provider credentials needed."""
from pathlib import Path
from tempfile import TemporaryDirectory
import sys
import unittest
from unittest.mock import patch

import coding


def fixture():
    ids=['a','b']
    return dict(tasks=ids,rounds=2,model='fixture',suite='fake',suite_sha256='pin',reasoning='high',
                trials=8,max_cents=40,trial_cents=5,max_turns=3,timeout_s=2,driver_sha256='dummy',
                jobs=list(coding.design(ids,2)))


DRIVER='''import json
job=json.loads(input())
print('READY',flush=True)
assert input()=='START'
passed=job['agent']=='candidate' and (job['task']=='a' or job['round']==2)
print(json.dumps(dict(job,score_pp=100 if passed else 0,partial_credit_pp=100 if passed else 60,
    cost=.03,net_us=500,turns=2,unexpected_files=0,regressions=0,
    status='done' if passed else 'timeout',private='do not save')))
'''


class Coding(unittest.TestCase):
    def test_order(self):
        jobs=fixture()['jobs']
        self.assertEqual([j['agent'] for j in jobs[::2]],['microsoft','candidate','candidate','microsoft'])
        with self.assertRaises(ValueError): list(coding.design(['a','a'],2))

    def test_dispatch_and_resume(self):
        with TemporaryDirectory() as root:
            path=Path(root); driver=path/'test.py'; folder=path/'study'
            driver.write_text(DRIVER,encoding='utf8')
            spec=fixture()
            cmd=[sys.executable,str(driver)]
            report=coding.study(folder,spec,cmd)
            self.assertEqual(report,coding.study(folder))
            with patch('coding.execute',side_effect=AssertionError('replayed completed job')):
                self.assertEqual(report,coding.study(folder,spec,cmd))
            self.assertFalse(any('do not save' in f.read_text() for f in folder.iterdir()))
            arm=report['arms']['candidate']
            self.assertEqual((arm['success_pp'],arm['any_round_pp'],arm['all_rounds_pp']),(75,100,50))
            self.assertEqual(arm['status']['timeout'],1)
            self.assertEqual(arm['functional_pp'],90)
            self.assertAlmostEqual(arm['usd_per_success'],.04) # includes failed attempt
            self.assertIsNone(report['arms']['microsoft']['usd_per_success'])
            self.assertIsNone(arm['totals']['input_tokens'])
            self.assertEqual(report['paired_delta_pp'],75)
            with self.assertRaisesRegex(ValueError,'changed experiment'):
                coding.study(folder,{**spec,'model':'changed'},cmd)
            (folder/'00007.json').unlink()
            with self.assertRaisesRegex(ValueError,'incomplete'): coding.study(folder)
            with patch('coding.execute',wraps=coding.execute) as execute:
                self.assertEqual(report,coding.study(folder,spec,cmd))
                self.assertEqual(execute.call_count,1)

    def test_uncertain_job(self):
        with TemporaryDirectory() as root:
            folder=Path(root)/'study'
            with patch('coding.execute',side_effect=ValueError('lost driver')) as execute:
                with self.assertRaisesRegex(ValueError,'lost driver'): coding.study(folder,fixture(),['test'])
                with self.assertRaisesRegex(ValueError,'ambiguous'): coding.study(folder,fixture(),['test'])
                self.assertEqual(execute.call_count,1)

    def test_limits_and_types(self):
        spec=fixture(); job={**spec,**spec['jobs'][0]}
        row=dict(job,status='done',net_us=1,turns=1,cost=.05,score_pp=100,partial_credit_pp=100,
                 unexpected_files=0,regressions=0)
        for k,v in [('cost',.051),('cost',float('nan')),('model','different'),('score_pp',50),
                    ('partial_credit_pp',80),('unexpected_files',1),('regressions',1),('turns',4),
                    ('input_tokens',True),('cached_tokens',5),('net_us',None),('round',True)]:
            with self.subTest(k=k), self.assertRaises(ValueError): coding.clean(job,{**row,k:v})

    def test_replay(self):
        ids=[f't{i}' for i in range(10)]
        rows=[dict(task=j['task'],arm=j['agent'],round=j['round'],success=True,exact=True,
                   functional_pp=100,checks={'case':True},unexpected=[],regressions=[],
                   turns=2,tool_calls=1,wall_us=500) for j in coding.design(ids,4)]
        data=dict(suite='coding-replay-v2',mode='scripted',summary=[dict(task=t) for t in ids],
                  fixtures_sha256='fixture',builds=[],samples=rows)
        result=coding.report_replay(data)
        self.assertEqual(result['ties'],10)
        self.assertIsNone(result['arms']['candidate']['total_usd'])
        rows[0]['checks']['case']=False
        with self.assertRaisesRegex(ValueError,'inconsistent replay grade'): coding.report_replay(data)
        rows.pop(0)
        with self.assertRaisesRegex(ValueError,'incomplete'): coding.report_replay(data)

    def test_budget_preflight(self):
        args=['coding.py','run','out/fake','--model','test','--trial-cents','5',
              '--budget-cents','39','--execute-driver','never']
        with patch.object(sys,'argv',args),patch('coding.plan',return_value=fixture()),patch('sys.stderr'),\
                patch('coding.execute') as execute:
            with self.assertRaises(SystemExit): coding.main()
            execute.assert_not_called()

    def test_missing_and_duplicate(self):
        row=dict(task='a',round=1,agent='candidate',score_pp=100,partial_credit_pp=100,status='done')
        for data in [[row],[row,row]]:
            with self.assertRaises(ValueError): coding.summarize(['a'],1,data,'test')


if __name__=='__main__': unittest.main()
