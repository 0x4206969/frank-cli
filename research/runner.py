"""One block of a benchmark, via an operator-provided isolated environment driver.

The trusted driver is an executable, NOT a command read from task data. Each worker
gets a job as JSON and returns READY only after isolation and setup. START is a
barrier release; timestamps reported by the driver must omit setup and grading.
"""
import argparse
import concurrent.futures as futures
import json
from pathlib import Path
import subprocess
import sys
import threading
from protocol import DEFAULT_PRICING, RATE_CARDS, plan, validate_execution, validate_timing


def block(group,suite,model,task,round_id,pricing=DEFAULT_PRICING):
    jobs = [dict(p,task=task,round=round_id) for p in plan(pricing,supplement=group=='supplement')
            if p['group']==group and p['suite']==suite and p['model']==model and 1<=round_id<=p['rounds']]
    if not jobs: raise ValueError('unknown study block')
    return jobs


def execute(driver,jobs,timeout):
    gate = threading.Barrier(len(jobs))
    def run(job):
        proc=None; timer=None
        try:
            proc=subprocess.Popen(driver,stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True,encoding='utf8')
            timer=threading.Timer(timeout,proc.kill); timer.start()
            proc.stdin.write(json.dumps(job)+'\n'); proc.stdin.flush()
            if proc.stdout.readline().strip()!='READY': raise ValueError('isolated driver not ready')
            gate.wait(timeout)
            proc.stdin.write('START\n'); proc.stdin.flush()
            raw=proc.stdout.read()
            if proc.wait()!=0: raise ValueError('driver error')
            data=json.loads(raw)
            identity=('agent','suite','task','model','round')
            if 'suite_sha256' in job: identity+=('suite_sha256','reasoning')
            if 'pricing' in job:
                identity+=('pricing',)
                validate_execution(job,data)
                validate_timing(data)
            for k in identity:
                if k not in data or job[k]!=data[k]: raise ValueError(f'wrong {k} returned by benchmark driver')
            if not 0 <= data['score_pp'] <= 100 or not 0 <= data['net_us'] < float('inf') or not data['status']:
                raise ValueError('invalid official score or timing')
            # Keep credentials, raw prompts and private transcripts out of the result set.
            fields=('group','suite','model','task','round','agent','version','status','score_pp','partial_credit_pp',
                    'net_us','aligned_us','cost','pricing','turns','edits','input_tokens','output_tokens','cached_tokens',
                    'tool_calls','unexpected_files','regressions','suite_sha256','reasoning',
                    'cache_write_tokens','exec_us','provider_us','wall_us','excluded_us')
            result={k:v for k,v in {**job,**data}.items() if k in fields}
            if 'pricing' in job and data.get('aligned_us') is not None:
                c=data['calibration']
                result['calibration']={k:c[k] for k in ('rho_api','median_api','rho_exec')}
                if c.get('window_minutes') in (15,60,180,1440):
                    result['calibration']['window_minutes']=c['window_minutes']
            return result
        except BaseException:
            gate.abort()
            raise
        finally:
            if timer: timer.cancel()
            if proc:
                if proc.poll() is None: proc.kill()
                proc.wait(); proc.stdout.close(); proc.stdin.close()
    with futures.ThreadPoolExecutor(len(jobs)) as workers:
        return list(workers.map(run,jobs))


if __name__=='__main__':
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument('group',choices=['main','lower','ablation','lockstep','supplement'])
    parser.add_argument('--pricing',choices=RATE_CARDS,default=DEFAULT_PRICING)
    parser.add_argument('suite');parser.add_argument('model');parser.add_argument('task')
    parser.add_argument('--round',type=int,default=1);parser.add_argument('--timeout',type=int,default=7200)
    parser.add_argument('--execute-driver',type=Path,help='Trusted absolute executable path; otherwise print jobs only')
    args=parser.parse_args()
    jobs=block(args.group,args.suite,args.model,args.task,args.round,args.pricing)
    if args.execute_driver:
        if not args.execute_driver.is_absolute() or args.timeout<1: parser.error('use absolute driver and positive timeout')
        exe=str(args.execute_driver.resolve(strict=True))
        cmd=[sys.executable,exe] if exe.endswith('.py') else [exe]
        if args.group=='lockstep':
            jobs=execute(cmd,jobs,args.timeout)
        else:
            jobs=[execute(cmd,[job],args.timeout)[0] for job in jobs]
    for row in jobs: print(json.dumps(row,allow_nan=False))
