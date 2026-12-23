"""Run selected Microsoft CI tests and replay their observed inputs through a trusted native build.

Test-only. Uses the pinned test sources directly, not translated assertions. See compare-runtime.md.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import tempfile
import time
import zipfile

import pytest

PIN = '200c7d95865d81901c6dc2d9a33a64de433e7803'
AUDITED = '1c8c647b2e6f6757be612ef440b10697d881e4f9'
HELLO = 'tests/test_runtime.py::test_loop_runs_bash_then_finishes_and_carries_reasoning'
CASES = [
    'tests/test_pricing_display.py::test_gpt_6_1_sol_bills_reads_writes_and_plain_input_separately',
    'tests/test_pricing_display.py::test_requests_above_272k_input_use_the_long_context_rates',
    'tests/test_pricing_display.py::test_a_flat_price_without_cache_write_bills_writes_as_plain_input',
    'tests/test_compaction.py::test_split_keeps_tool_pairs_and_native_reasoning',
    'tests/test_compaction.py::test_parallel_tool_calls_cannot_be_cut_between_results',
    'tests/test_retry.py::test_terminal_errors_do_not_retry_even_with_server_advice',
    'tests/test_retry.py::test_http_retries_end_without_spending_the_stream_budget',
    'tests/test_harbor_pricing.py',
    HELLO,
    'tests/test_runtime.py::test_prompt_names_the_real_transcript_path',
    'tests/test_runtime.py::test_gateway_model_names_get_the_builtin_price',
    'tests/test_runtime.py::test_a_reply_without_a_tool_call_ends_a_headless_run',
    'tests/test_runtime.py::test_a_reply_cut_off_by_the_output_limit_does_not_end_the_run',
    'tests/test_context_window.py::test_benchmark_sessions_without_a_window_keep_the_old_status_line',
    'tests/test_tool_descriptions.py::test_headless_runs_omit_description_even_with_progress_updates[openai-responses]',
    *[f'tests/test_empty_replies.py::test_empty_reply_after_a_tool_retries_the_same_context_and_keeps_usage[responses-{kind}]'
      for kind in ('empty', 'space')],
    *[f'tests/test_empty_replies.py::test_three_empty_replies_fail_instead_of_reporting_success[responses-{kind}-False]'
      for kind in ('empty', 'space')],
]
USAGE = ('input_tokens', 'cached_tokens', 'cache_write_tokens', 'output_tokens', 'reasoning_tokens', 'cost_known')


def numbers(meta, pricing):
    data = {key: meta.get(key) for key in USAGE}
    data['cost_usd'] = meta['cost_usd'] if meta.get('cost_known') else None
    if not pricing:
        data.update({key: meta[key] for key in ('status', 'turn', 'model_calls')})
    return data


class Capture:
    """Observe the test helpers; keep the original assertions and fake servers in the reference run."""
    def __init__(self):
        self.inputs = {}
        self.compaction = {}
        self.retries = {}
        self.passed = set()

    def pytest_runtest_logreport(self, report):
        if report.when == 'call' and report.passed:
            self.passed.add(report.nodeid)

    @pytest.fixture(autouse=True)
    def capture(self, request, tmp_path, monkeypatch, isolated_home):
        import fakes
        module, name = request.module, request.node.nodeid
        if module.__name__ == 'test_compaction':
            c, providers = module.c, module.providers
            name_api = request.node.callspec.params['provider']
            api = {providers.RESPONSES: 'responses', providers.CHAT: 'chat', providers.ANTHROPIC: 'anthropic'}[name_api]
            provider = providers.get(name_api)
            original = c.prepare

            def prepare(items, keep):
                plan = original(items, keep)
                target = dict(estimate=c.estimate(items), system=c.SYSTEM, prefix=c.PREFIX, suffix=c.SUFFIX,
                              cut=plan['cut'], kept=plan['kept'])
                if plan['history'] or plan['previous']:
                    target['history'] = c.prompt(plan['history'], provider, plan['previous'])
                if plan['prefix']:
                    target['task'] = c.prompt(plan['prefix'], provider, '', True)
                self.compaction[name] = (dict(op='prepare', items=items, keep=keep, api=api), target)
                return plan

            monkeypatch.setattr(c, 'prepare', prepare)
            yield
            return

        if module.__name__ == 'test_retry':
            mod, _, waits, _, sends, _ = request.getfixturevalue('runner')
            errors = []
            original = mod._providers.HTTPStatusError.__init__

            def observe_error(exc, *args, **kwargs):
                original(exc, *args, **kwargs)
                errors.append((exc.status, json.loads(exc.body), exc.retry_after))

            monkeypatch.setattr(mod._providers.HTTPStatusError, '__init__', observe_error)
            yield
            [error] = errors  # upstream repeats a single HTTPStatusError instance
            self.retries[name] = (error, dict(requests=len(sends), waits=len(waits), failed=True))
            return

        if module.__name__ == 'test_pricing_display':
            original = module.charge

            def charge(tmp_path, model, usage, pricing=None):
                meta = original(tmp_path, model, usage, pricing)
                body = dict(status='completed', output=[fakes.say('done')], usage=usage)
                cfg = dict(model=model, pricing_per_token=pricing)
                self.inputs[name] = (cfg, 'Pricing fixture', [body], numbers(meta, True), False)
                return meta

            monkeypatch.setattr(module, 'charge', charge)
            yield
            return

        if module.__name__ == 'test_harbor_pricing':
            # auth.home() enforces POSIX permissions with os.getuid(). Only for the
            # three absent-catalog fixtures, point the lookup at pytest's empty home.
            shim = not hasattr(os, 'getuid') and 'test_unpriced_model' in name
            if shim:
                from freehand.runtime import agent
                monkeypatch.setattr(agent._auth, 'home', lambda: isolated_home)
            original = module.report

            def report(adapter, usage):
                ctx = original(adapter, usage)
                body = dict(status='completed', output=[fakes.say('done')], usage=usage)
                self.inputs[name] = (adapter._config(), 'Pricing fixture', [body], numbers(ctx.metadata, True), shim)
                return ctx

            monkeypatch.setattr(module, 'report', report)
            yield
            return

        responses = []

        def observe(source, handler, body_index):
            original = getattr(source, handler)

            def record(*args, **kwargs):
                responses.append(args[body_index])
                return original(*args, **kwargs)

            monkeypatch.setattr(source, handler, record)

        observe(fakes, 'stream_events', 0)
        observe(fakes, 'send_json', 2)
        if module.__name__ == 'test_runtime':
            observe(module, 'reply', 2)
        yield
        session = tmp_path / 'session'
        meta = fakes.meta(session)
        expected = numbers(meta, False)
        expected.update(bash_calls=meta['bash_calls'], summary=meta['finish_summary'], requests=len(responses))
        if module.__name__ == 'test_empty_replies':
            expected['retry_context_unchanged'] = True
        if module.__name__ == 'test_tool_descriptions':
            expected['headless_schema'] = True
        if name == HELLO:
            expected.update(reasoning_replayed=True, tool_output=True, stateless_replay=True)
            expected['hello.txt'] = (tmp_path / 'work/hello.txt').read_text()
        cfg = json.loads((session / 'config.json').read_text())
        self.inputs[name] = (cfg, (session / 'task.md').read_text().strip(), responses, expected, False)


def replay(exe, folder, cfg, task, responses, expected, *, reference=None, error=None):
    from fake_providers import _Server
    from fakes import send_json

    def reply(handler, index, request):
        if handler.path != '/v1/responses' or 'Authorization' in handler.headers:
            return send_json(handler, 400, {'error': {'message': 'unexpected request'}})
        if error:
            status, body, advice = error
            headers = {} if advice is None else {'Retry-After': str(advice)}
            return send_json(handler, status, body, headers)
        if index >= len(responses):
            return send_json(handler, 400, {'error': {'message': 'unexpected extra request'}})
        send_json(handler, 200, responses[index])

    bash = Path(os.environ['ProgramFiles']) / 'Git/bin/bash.exe'
    work = folder / 'work'
    work.mkdir(parents=True)
    home = folder / 'home'
    server = _Server(reply)
    try:
        env = dict(os.environ, HOME=str(folder), USERPROFILE=str(folder), APPDATA=str(folder),
                   LOCALAPPDATA=str(folder), FREEHAND_HOME=str(home), FHWIN_HOME=str(home))
        address = server.url + '/v1'
        if reference:
            session = home / 'sessions' / ('0' * 32)
            shutil.copytree(reference / 'runtime', session / 'src')
            shutil.copyfile(reference / 'prompt.md', session / 'prompt.md')
            config = dict(cfg, workdir=str(work), api_base=address, auth='api_key', stream=False,
                          prompt_cache_key=False, reasoning_effort='high', max_turns=10, unbounded_connection_retries=False)
            (session / 'config.json').write_text(json.dumps(config), encoding='utf-8')
            (session / 'task.md').write_text(task, encoding='utf-8')
            env['FREEHAND_SESSION'] = str(session)
            cmd = [sys.executable, '-E', '-s', '-B', session / 'src/agent.py']
        else:
            cmd = [exe, '--bash', bash, '--home', home, '--paper', '--json', '--allow-host-exec', '--api-base', address,
                   '--model', cfg['model'], '--thinking', 'high', '--max-turns', '10', '-p', task]
            if rates := cfg.get('pricing_per_token'):
                keys = ['input', 'cached_input', 'output']
                if 'cache_write' in rates:
                    keys.append('cache_write')
                cmd += ['--prices', ','.join(str(rates[k] * 1_000_000) for k in keys)]
        start = time.perf_counter_ns()
        run = subprocess.run(cmd, cwd=work, capture_output=True, timeout=30, env=env)
        wall_us = (time.perf_counter_ns() - start) // 1000
    finally:
        server.close()
    if not server.requests or server.paths != ['/v1/responses'] * len(server.requests) or any(
            'authorization' in headers for headers in server.headers):
        raise RuntimeError('Expected only anonymous loopback Responses requests.')
    if reference:
        meta = json.loads((session / '.state/meta.json').read_bytes())
        if run.returncode or meta['status'] != 'done':
            raise RuntimeError('Reference trial failed: ' + run.stderr.decode(errors='replace')[-300:])
        summary, bash_calls = meta['finish_summary'], meta['bash_calls']
    else:
        events = [json.loads(line) for line in run.stdout.splitlines()]
        session = Path(next(e['directory'] for e in events if e['type'] == 'session'))
        meta = json.loads((session / '.state/meta.json').read_bytes())
        result = next(e for e in events if e['type'] == 'result')
        if (run.returncode == 0) != (result['status'] == 'done') or meta['status'] != result['status']:
            raise RuntimeError('Native exit code and session status disagree')
        bash_calls = sum(e['type'] == 'tool_start' for e in events)
        if error:
            return dict(requests=len(server.requests), waits=sum(e.get('action') == 'backoff' for e in events),
                        failed=run.returncode == 1 and meta['status'] == 'error' and not bash_calls), wall_us
        summary = result['summary']
    pricing = 'requests' not in expected
    actual = numbers(meta, pricing)
    if pricing:
        if meta['status'] != 'done' or len(server.requests) != 1:
            raise RuntimeError('Pricing replay did not complete in one call')
    else:
        actual.update(bash_calls=bash_calls, summary=summary, requests=len(server.requests))
        if 'retry_context_unchanged' in expected:
            retries = server.requests[1:]
            actual['retry_context_unchanged'] = len(retries) >= 2 and all(
                r['input'] == retries[0]['input'] for r in retries[1:])
        if 'headless_schema' in expected:
            actual['headless_schema'] = all(
                [t['name'] for t in r['tools']] == ['bash'] and
                set(r['tools'][0]['parameters']['properties']) == {'command', 'timeout_s'} and
                r['tools'][0]['parameters']['required'] == ['command'] for r in server.requests)
        if 'hello.txt' in expected:
            if any(r.get('stream') is not False or r.get('prompt_cache_key') is not None or
                   r['model'] != cfg['model'] or r['reasoning']['effort'] != 'high' for r in server.requests):
                raise RuntimeError('Mismatched execution profiles')
            items = server.requests[1]['input']
            actual['reasoning_replayed'] = any(i.get('encrypted_content') == 'enc0' for i in items)
            actual['tool_output'] = any(i.get('type') == 'function_call_output' and 'hello' in i['output']
                                        and '[exit 0' in i['output'] for i in items)
            actual['stateless_replay'] = not any('id' in i for i in items) and all(
                r['store'] is False for r in server.requests)
            file = work / 'hello.txt'
            actual['hello.txt'] = file.read_text() if file.exists() else None
    return actual, wall_us


def time_hello(exe, root, fixture):
    cfg, task, responses, expected, _ = fixture
    samples = []
    for i in range(13):   # paired warmup, then alternate which runtime goes first
        pair = {}
        for arm in (('windows', 'microsoft') if i % 2 else ('microsoft', 'windows')):
            source = root / 'ms/src/freehand' if arm == 'microsoft' else None
            got, elapsed = replay(exe, root / f'time{i}' / arm, cfg, task, responses, expected, reference=source)
            if got != expected:
                raise RuntimeError(f'Invalid timed {arm} run: {got} vs {expected}')
            pair[arm] = elapsed
        if i:
            samples.append(pair)
    med = {arm: statistics.median(row[arm] for row in samples) for arm in ('microsoft', 'windows')}
    return dict(test=HELLO, python=sys.version, median_us=med, pairs_us=samples,
                passed=med['windows'] <= med['microsoft'])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('checkout', type=Path)
    parser.add_argument('exe', type=Path)
    parser.add_argument('report', type=Path)
    parser.add_argument('--revision', choices=(PIN, AUDITED), default=PIN)
    parser.add_argument('--check-speed', action='store_true', help='Require a non-slower hello-file median')
    args = parser.parse_args()
    exe, report = args.exe.resolve(strict=True), args.report.resolve()
    with tempfile.TemporaryDirectory(prefix='fh-ci-') as name:
        root = Path(name)
        # Read Git objects, not a possibly edited checkout or its CRLF substitutions.
        archive = root / 'ms.zip'
        subprocess.run(['git', '--no-replace-objects', '-C', args.checkout, '-c', 'core.autocrlf=false', 'archive',
                        '--format=zip', '-o', archive, args.revision, 'src/freehand', 'tests', 'pyproject.toml', 'LICENSE'], check=True)
        with zipfile.ZipFile(archive) as source:
            source.extractall(root / 'ms')
        keep = {'systemroot', 'systemdrive', 'comspec', 'programfiles', 'programdata', 'pathext', 'path', 'temp', 'tmp', 'windir'}
        for key in list(os.environ):
            if key.lower() not in keep:
                del os.environ[key]
        os.environ.update(HOME=name, USERPROFILE=name, LOCALAPPDATA=name, APPDATA=name, NO_PROXY='*',
                          PYTEST_DISABLE_PLUGIN_AUTOLOAD='1', CHERE_INVOKING='1', FREEHAND_HOME=str(root / 'empty'))
        bash = Path(os.environ['ProgramFiles']) / 'Git/bin/bash.exe'
        if not bash.is_file():
            raise RuntimeError('Install Git for Windows in Program Files')
        os.environ['PATH'] = str(bash.parent) + os.pathsep + os.environ['PATH']
        captured = Capture()
        previous = Path.cwd()
        try:
            os.chdir(root / 'ms')
            code = pytest.main(['-q', '-p', 'no:cacheprovider', '--suite=core', '--tb=short', *CASES], plugins=[captured])
        finally:
            os.chdir(previous)
        if code or len(captured.passed) != 32 or captured.passed != (
                captured.inputs.keys() | captured.compaction.keys() | captured.retries.keys()):
            print('Reference run incomplete; no valid comparison.')
            return 2
        rows = []

        def record(case, expected, got, **extra):
            diff = sorted(k for k in expected.keys() | got.keys()
                          if k not in got or k not in expected or got[k] != expected[k])
            print(case, ', '.join(diff) if diff else 'MATCH')
            rows.append(dict(test=case, microsoft=expected, windows=got, differences=diff, **extra))

        for i, (case, (cfg, task, responses, expected, shim)) in enumerate(captured.inputs.items()):
            got, _ = replay(exe, root / str(i), cfg, task, responses, expected)
            record(case, expected, got, model=cfg['model'], empty_catalog_shim=shim, usage=[r['usage'] for r in responses])
        for i, (case, (error, expected)) in enumerate(captured.retries.items()):
            got, _ = replay(exe, root / f'retry{i}', {'model': 'gpt-6-astra'}, 'Retry fixture', [], expected, error=error)
            record(case, expected, got, http_error=error)
        probe = exe.with_name('fh_runtime_probe.exe')
        for case, (fixture, expected) in captured.compaction.items():
            got = json.loads(subprocess.check_output([probe], input=json.dumps([fixture]).encode(), timeout=10))
            record(case, expected, got)
        passed = sum(not r['differences'] for r in rows)
        data = dict(revision=args.revision, executable_sha256=hashlib.sha256(exe.read_bytes()).hexdigest(),
                    matched=passed, total=len(rows), cases=rows)
        data['probe_sha256'] = hashlib.sha256(probe.read_bytes()).hexdigest()
        if args.check_speed and passed == len(rows):
            data['timing'] = time_hello(exe, root, captured.inputs[HELLO])
            print('Hello median (us):', data['timing']['median_us'])
        report.parent.mkdir(parents=True, exist_ok=True)
        report.write_text(json.dumps(data, indent=2) + '\n', encoding='utf-8')
        print(f'{passed}/{len(rows)} matched: {report}')
        if passed != len(rows):
            return 1
        if args.check_speed and not data['timing']['passed']:
            print('FAIL: Windows had a slower median than Microsoft.')
            return 3
        return 0


if __name__ == '__main__':
    raise SystemExit(main())
