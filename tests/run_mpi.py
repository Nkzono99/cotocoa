"""MPI tests; run once inside a Slurm allocation of eight ranks (never on a login node).

    python tests/run_mpi.py [GROUP ...]     default: every group

Each case starts its own srun step. The controller is not launched via srun.
"""
from __future__ import annotations

import itertools
import json
import os
from pathlib import Path
import signal
import subprocess
import sys
import time

import yaml

from cotocoa.cli import _launch_command
from cotocoa.config import commands, load_config
import export_cases
import export_logic
import input_order
import input_selection
from inputs import CONNECTIONS

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get('COTOCOA_BUILD', ROOT/'build')).resolve()
OUTPUT = BUILD/f'mpi-{os.environ.get("SLURM_JOB_ID", "none")}'
LANGUAGES = ('c', 'fortran', 'python')
TYPES = ('float64', 'float32', 'int32')
passed = 0


def program(test, language, *arguments):
    base = [sys.executable, str(ROOT/f'tests/{test}.py')] if language == 'python' else [str(BUILD/f'tests/{test}_{language}')]
    return [*base, *arguments]


def execute(label, command, env=(), failure=None, timeout=90):
    """failure: the text of the expected error."""
    global passed
    environment = {k: v for k, v in os.environ.items() if not k.startswith(('COTOCOA_TEST', 'COTOCOA_PLAN', 'COTOCOA_RUN'))}
    environment.update(env)
    log = OUTPUT/f'{label}.log'
    started = time.monotonic()
    with log.open('w') as stream:
        process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT, env=environment, start_new_session=True)
        try:
            rc = process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            os.killpg(process.pid, signal.SIGTERM)
            process.wait()
            raise AssertionError(f'{label}: no end after {timeout} s; see {log}')
    text = log.read_text(errors='replace')
    if failure:
        assert rc != 0 and failure in text, f'{label}: exit {rc}\n{text[-2500:]}'
    else:
        assert rc == 0 and 'PASS' in text, f'{label}: exit {rc}\n{text[-2500:]}'
    passed += 1
    print(f'PASS {label} ({time.monotonic()-started:.1f} s)', flush=True)
    return text


def couple(label, programs, connections, env=(), failure=None, seconds=70, action='run', extra=()):
    """programs: name -> (command, ranks[, group_size])."""
    config = {'runtime': {'timeout_seconds': seconds}, 'connections': connections, 'programs': {
        name: dict(zip(('command', 'ranks', 'group_size'), p)) for name, p in programs.items()}}
    path, directory = OUTPUT/f'{label}.yaml', OUTPUT/f'{label}-run'
    path.write_text(yaml.safe_dump(config))
    text = execute(label, [sys.executable, '-m', 'cotocoa', action, str(path), '--launcher', 'slurm',
                           '--run-dir', str(directory), *extra], env, failure)
    # The abort of another rank can come before the first record of a rank is written.
    records = [p.read_text() for p in sorted(directory.glob('rank-*.json'))]
    assert failure or all(records), 'a rank without a record'
    return text, [json.loads(record) for record in records if record]


def pair(test, source, target, ranks=(2, 2)):
    return {'producer': (program(test, source, 'producer'), ranks[0]), 'consumer': (program(test, target, 'consumer'), ranks[1])}


def link(port='field', target=None, **settings):
    return {'from': f'producer.{port}', 'to': target or f'consumer.{port}', **settings}


def coupling():
    for source, target in itertools.product(LANGUAGES, repeat=2):
        connection = link(axes=['x', 'y', 'z'], units='V', time_unit='s', name='p'*63)
        label = f'coupling-{source}-{target}'
        couple(label, pair('coupling', source, target), [connection])
        if source == target == 'c':
            couple('coupling-no-messages', pair('coupling', source, target), [connection], {'COTOCOA_TEST_STEPS': '0'})
            couple('coupling-mpi-of-the-program', pair('coupling', source, target), [connection], {'COTOCOA_TEST_BORROWED': '1'})
            couple('coupling-messages', pair('coupling', source, target), [connection], {'COTOCOA_TEST_NO_SHARED_MEMORY': '1'})
        if (source, target) == ('c', 'python'):
            couple('coupling-exception', pair('coupling', source, target), [connection], {'COTOCOA_TEST_FAIL': '1'},
                   failure='raise RuntimeError("injected consumer failure")')  # the traceback
    couple('shapes', pair('shapes', 'python', 'python'), [link(), link('text')])


def typed(loans=range(3)):
    """Every type and rank with send, borrow and submitted borrow; the arrays have strides."""
    for loan, (s, source), (code, dtype), ndim in itertools.product(
            loans, enumerate(LANGUAGES), enumerate(TYPES, 1), (1, 2, 3)):
        target = LANGUAGES[(s+code+ndim) % 3]
        assemble = {'COTOCOA_TEST_ASSEMBLE': '1'} if loan == 0 else {}
        couple(f'typed-{"send borrow task".split()[loan]}-{source}-{target}-{dtype}-{ndim}', pair('typed', source, target),
               [link(axes=['x', 'y', 'z'][:ndim], kind='task' if loan == 2 else 'stream')],
               {'COTOCOA_TEST_DTYPE': str(code), 'COTOCOA_TEST_NDIM': str(ndim), 'COTOCOA_TEST_LOAN': str(loan), **assemble})


def multiplex():
    cases = [(f'{kind}-{source}-{target}', source, target, kind, {'producer': 2}, {'consumer': 2})
             for kind in ('stream', 'task') for source, target in itertools.product(LANGUAGES, repeat=2)]
    cases += [('fanout-c-fortran', 'c', 'fortran', 'stream', {'producer': 2}, {'consumer': 1, 'other': 1}),
              ('two-producers-python-c', 'python', 'c', 'stream', {'producer': 1, 'producer2': 1}, {'consumer': 2})]
    for label, source, target, kind, producers, consumers in cases:
        programs = {name: (program('multiplex', source, name), n) for name, n in producers.items()}
        programs.update({name: (program('multiplex', target, name), n, 1 if kind == 'task' else n) for name, n in consumers.items()})
        connections = [{'from': f'{p}.field_{code}_{ndim}', 'to': f'{c}.field_{code}_{ndim}', 'kind': kind}
                       for p, c, code, ndim in itertools.product(producers, consumers, (1, 2, 3), (1, 2, 3))]
        text, _ = couple(f'multiplex-{label}', programs, connections, {'COTOCOA_TEST_TASK': '1'} if kind == 'task' else {})
        done = [line.split()[1:] for line in text.splitlines() if line.startswith('DONE')]
        expected = {(c, p, rank, code, ndim, step) for p, c, code, ndim, step in
                    itertools.product(producers, consumers, (1, 2, 3), (1, 2, 3), range(1, 9)) for rank in range(producers[p])}
        got = [(d[0], d[1], *map(int, d[2:6])) for d in done]
        assert len(got) == len(expected) and set(got) == expected, (label, len(got), len(expected))
        assert kind == 'stream' or len({d[6] for d in done}) == 2, (label, 'both groups of workers must take tasks')


def latest():
    for source, target in itertools.product(LANGUAGES, repeat=2):
        couple(f'latest-{source}-{target}', pair('latest', source, target), [link(delivery='latest')])


def borrow():
    couple('borrow-overlap', pair('borrow_overlap', 'python', 'python'), [link(buffer_slots=3)])
    _, ranks = couple('borrow-latest', pair('borrow_latest', 'python', 'python'), [link(delivery='latest')])
    assert sum(r['dropped'] for r in ranks) > 0
    programs = pair('borrow_lifetime', 'python', 'python', (2, 1))
    programs['other'] = (program('borrow_lifetime', 'python', 'other'), 1)
    couple('borrow-lifetime-fanout', programs, [link(), link(target='other.field')], extra=('--probe-first',))
    for source, target in (('c', 'fortran'), ('fortran', 'c')):
        programs = pair('typed', source, target, (2, 1))
        programs['other'] = (program('typed', 'python', 'other'), 1)
        couple(f'borrow-fanout-{source}', programs, [link(axes=['x']), link(target='other.field', axes=['x'])],
               {'COTOCOA_TEST_DTYPE': '1', 'COTOCOA_TEST_NDIM': '1', 'COTOCOA_TEST_LOAN': '1'})


def export():
    for source, viewers in (('python', 1), ('c', 2), ('fortran', 1)):
        text, states = couple(f'export-{source}', {
            'sim': (program('export', source, 'sim'), export_cases.RANKS),
            'viewer': (program('export', 'python', 'viewer'), viewers)}, [*export_cases.connections(), {'from': 'sim.typo', 'to': 'viewer.typo'}])
        assert text.count("program sim has never sent 'typo'") == 1, text
        assert all(state['step'] == export_cases.STEPS-1 for state in states), states
    messages = {'COTOCOA_TEST_NO_SHARED_MEMORY': '1'}   # as between nodes
    couple('export-messages', {'sim': (program('export', 'c', 'sim'), 5), 'viewer': (program('export', 'python', 'viewer'), 1)},
           export_cases.connections(), messages)
    # One slot, so that every frame waits for the one before; a trigger needs two.
    tight = [dict(c, buffer_slots=2 if 'trigger' in c else 1) for c in export_cases.connections()]
    couple('export-one-slot', {'sim': (program('export', 'c', 'sim'), 5), 'viewer': (program('export', 'python', 'viewer'), 1)}, tight)
    sim = lambda test, *arguments, viewers=1: {
        'sim': (program(test, 'python', 'sim', *arguments), 4), 'viewer': (program(test, 'python', 'viewer', *arguments), viewers)}
    peak = 'max(field) > 100'
    couple('export-latest', sim('export_latest'), [
        {'from': 'sim.field', 'to': 'viewer.newest', 'delivery': 'latest'},
        {'from': 'sim.field', 'to': 'viewer.peaks', 'delivery': 'latest', 'every': 3, 'trigger': peak},
        {'from': 'sim.field', 'to': 'viewer.never', 'trigger': 'max(field) > 1.0e+30'}])
    couple('export-progress', sim('export_progress'), [
        {'from': 'sim.field', 'to': 'viewer.whole'}, {'from': 'sim.field', 'to': 'viewer.small', 'selection': {'x': 3}},
        {'from': 'sim.field', 'to': 'viewer.reduced', 'reduce': {'op': 'mean', 'over': ['x']}},
        {'from': 'sim.note', 'to': 'viewer.note'}])
    # What must not stop for ever: ranks that wait for each other in different calls.
    first, others = 'max(a) > 0', [{'from': f'sim.{p}', 'to': f'viewer.{p}'} for p in 'bc']
    for way, environment in (('', {}), ('-messages', messages)):
        couple(f'export-order-flush{way}', sim('export_order', 'flush'), [{'from': 'sim.a', 'to': 'viewer.a', 'trigger': first}, *others], environment, seconds=20)
        for case, viewers in (('late', 1), ('together', 1), ('together', 3)):
            couple(f'export-order-{case}-{viewers}{way}', sim('export_order', case, viewers=viewers), [{'from': f'sim.{p}', 'to': f'viewer.{p}'} for p in ('note', 'a')], environment, seconds=20)
        couple(f'export-order-latest{way}', sim('export_order', 'latest'), [
            {'from': 'sim.a', 'to': 'viewer.a', 'trigger': first}, others[0], {'from': 'sim.c', 'to': 'viewer.c', 'delivery': 'latest'}], environment, seconds=20)
        # A condition that holds at two steps while the receiver is busy with the first: there is room for the second.
        couple(f'export-order-event{way}', sim('export_order', 'event'), [
            {'from': f'sim.{p}', 'to': f'viewer.{p}', 'delivery': 'latest', 'trigger': f'max({p}) > 0'} for p in 'ab'], environment, seconds=20)
    # NaN, whole numbers that a double cannot hold, and calls in the wrong order.
    couple('export-values', sim('export_values'), [
        *({'from': 'sim.field', 'to': f'viewer.{op}', 'reduce': op} for op in ('min', 'max', 'sum')),
        *({'from': 'sim.field', 'to': f'viewer.{op}_x', 'reduce': {'op': op, 'over': ['x']}} for op in ('min', 'max')),
        *({'from': 'sim.field', 'to': f'viewer.{name}', 'reduce': 'sum', 'trigger': trigger}
          for name, trigger in (('high', 'max(field) > 1.0e+9'), ('low', 'min(field) < -1.0e+9'), ('total', 'not mean(field) < 1.0e+9 and sum(field) > 0'))),
        {'from': 'sim.rows', 'to': 'viewer.one', 'selection': {'id': 2**53+1}},
        {'from': 'sim.rows', 'to': 'viewer.some', 'selection': {'key': [2**53+1, 2**53+2]}}, {'from': 'sim.sent', 'to': 'viewer.sent'}])
    couple('export-logic', sim('export_logic'), export_logic.connections())
    failing = {'sim': (program('export', 'python', 'sim'), 5), 'viewer': (program('export', 'python', 'viewer'), 1)}
    for label, settings, reason in (
            ('port', {'from': 'sim.psi', 'every': 2}, "does not provide 'psi'; it provides phi, rho, flags"),
            ('axis', {'from': 'sim.phi', 'selection': {'w': 0}}, "the grid has no axis 'w'; it has x, y, z"),
            ('range', {'from': 'sim.phi', 'selection': {'x': [0, 9]}}, 'is not within the grid points 0 to 8'),
            ('column', {'from': 'sim.particles', 'columns': ['vy']}, "has no column 'vy'; it has x, vz, id"),
            ('subject', {'from': 'sim.particles', 'selection': 'x > 0 and vy > 0'}, "has no column 'vy'; it has x, vz, id"),
            ('grid', {'from': 'sim.phi', 'selection': 'x > 0'}, 'a selection with and, or, not is for rows'),
            ('watched', {'from': 'sim.phi', 'trigger': 'max(rho) > 0 or max(psi) > 0'}, "the trigger watches 'psi'")):
        couple(f'export-wrong-{label}', failing, [{'to': 'viewer.all', **settings}], failure=reason)


def app():
    """The same script with one process and with several, which may share memory with the simulation or not."""
    phi, sizes = 'sim.phi', {'delivery': 'latest', 'every': 5}
    connections = [{'from': phi, 'to': 'viewer.phi'}, {'from': phi, 'to': 'viewer.top', 'reduce': 'max'}, {'from': phi, 'to': 'viewer.third', 'every': 3},
                   {'from': 'sim.rows', 'to': 'viewer.rows', 'every': 2}, {'from': phi, 'to': 'viewer.now', **sizes}]
    ways = [(1, {}), (2, {}), (3, {}), (6, {}), (6, {'COTOCOA_TEST_NO_SHARED_MEMORY': '1'}), (3, {'APP_SLOW': '1'}), (4, {'APP_LARGE': '1'})]
    for viewers, environment in ways:
        couple(f'app-{viewers}{"".join(environment)}', {
            'sim': (program('app', 'python', 'sim'), 2), 'viewer': (program('app', 'python', 'viewer'), viewers)}, connections, environment)
    # Rank 0 goes on for more steps than there are slots before rank 1, which waits for it, gets to its share of `whole`.
    for environment in ({}, {'COTOCOA_TEST_NO_SHARED_MEMORY': '1'}):
        couple(f'app-ahead{"".join(environment)}', {'sim': (program('app_ahead', 'python', 'sim'), 2), 'viewer': (program('app_ahead', 'python', 'viewer'), 2)},
               [{'from': 'sim.whole', 'to': 'viewer.whole', 'every': 10}, {'from': 'sim.part', 'to': 'viewer.part', 'selection': {'x': 0}}], environment)
    for viewers in (1, 3):
        for mistake, reason in (('unconnected', 'nothing is connected to nowhere'), ('function', 'RuntimeError: step 4'), ('object', 'RuntimeError: step 6'), ('port', 'no function or method takes now')):
            couple(f'app-wrong-{mistake}-{viewers}', {
                'sim': (program('app', 'python', 'sim'), 2), 'viewer': (program('app', 'python', 'viewer'), viewers)},
                connections, {'APP_MISTAKE': mistake}, failure=reason)


def out_of_step(case, models):
    ranks = {'sim': 3, 'model': models, **({'worker': 1} if case == 'tasks' else {})}
    return {name: (program('input_order', 'python', case, name), n) for name, n in ranks.items()}


def selected(role, models, mistake='none'):
    return {'sim': (program('input_selection', 'python', 'sim', mistake), input_selection.RANKS), 'model': (program('input_selection', 'python', role, mistake), models)}


def inputs():
    """Values from a model, in every language, for one that is slower than the simulation, and with any number of its processes."""
    def job(source, target, models, role='model'):
        return {'sim': (program('inputs', source, 'sim'), 3), 'model': (program('inputs', target, role), models)}
    for i, (source, target) in enumerate(itertools.product(LANGUAGES, repeat=2)):
        couple(f'inputs-{source}-{target}', job(source, target, 1+i % 2), CONNECTIONS)
    for models, environment in ((1, {}), (2, {}), (3, {}), (5, {}), (5, {'COTOCOA_TEST_NO_SHARED_MEMORY': '1'})):
        couple(f'inputs-app-{models}{"".join(environment)}', job('python', 'python', models, 'app'), CONNECTIONS, environment)
    for mistake, reason in (('shape', 'the value for early at step 12 needs the shape (4,), not (3,)'), ('none', 'must be numbers, not None'), ('nan', 'is not finite')):
        couple(f'inputs-wrong-{mistake}', job('python', 'python', 1), CONNECTIONS, {'INPUTS_MISTAKE': mistake}, failure=reason)
        couple(f'inputs-app-wrong-{mistake}', job('python', 'python', 3, 'app'), CONNECTIONS, {'INPUTS_MISTAKE': mistake}, failure=reason)
    for mistake, reason in (('silent', 'now asks for a value; reply first'), ('twice', 'reply now: step 7 was answered before')):
        couple(f'inputs-wrong-{mistake}', job('python', 'python', 1), CONNECTIONS, {'INPUTS_MISTAKE': mistake}, failure=reason)
    couple('inputs-wrong-port', job('python', 'python', 1), [*CONNECTIONS, {'from': 'model.x', 'to': 'sim.x', 'kind': 'input'}],
           failure="program sim does not take 'x'; it takes now, early, slow, unused, wave, cut")
    for role, models in (('model', 1), ('model', 2), ('app', 3)):
        couple(f'inputs-selection-{role}-{models}', selected(role, models), input_selection.connections())
    for mistake, (selection, reason) in input_selection.MISTAKES.items():
        couple(f'inputs-selection-wrong-{mistake}', selected('model', 1, mistake), [{**input_order.INPUT, 'selection': selection}], failure=reason)
    for case, models in (('lag', 1), ('lag', 2), ('lag-ahead', 1), ('order', 1), ('order', 2), ('tasks', 1)):
        couple(f'inputs-out-of-step-{case}-{models}', out_of_step(case, models), input_order.CASES[case])
    for mistake, reason in (('late', 'at step 1 it asks for step 0, whose time needs time_step'), ('undefined', 'input w: call define_input for it first')):
        connection = {**input_order.INPUT, 'every': 1+2*(mistake == 'late'), 'ahead': 2}
        couple(f'inputs-wrong-{mistake}', out_of_step(mistake, 1), [connection], failure=reason)


def launch():
    """The ways to start a job, and what is reported when a start or a run goes wrong."""
    simple = pair('shapes', 'python', 'python')
    couple('launch-probe', simple, [link(), link('text')], action='probe')
    # Without `cotocoa run`: one program brings the connections, the other knows nothing.
    env = {'COTOCOA_TEST_PLAN': yaml.safe_dump({'programs': {'sim': {}, 'viewer': {}}, 'connections': export_cases.connections()})}
    steps = [(3, program('launch', 'python', 'viewer')), (5, program('launch', 'python', 'sim'))]
    execute('launch-plan-from-a-program', _launch_command('slurm', steps, OUTPUT, 8, 'plan'), env)
    execute('launch-one-executable', ['srun', '--kill-on-bad-exit=1', '-n', '6', str(BUILD/'tests/selfstart_c'), '5',
                                      f'{sys.executable} {ROOT/"tests/export.py"} viewer'], env)
    # Without a launcher that ends the job, the other ranks would wait in MPI_Init.
    for code, reason in ((1, 'ended with exit code 1 without opening a context'), (0, "viewer' ended without opening a context")):
        execute(f'launch-one-executable-exit-{code}', [
            'srun', '--kill-on-bad-exit=0', '-n', '6', str(BUILD/'tests/selfstart_c'), '5',
            f'{sys.executable} {ROOT/"tests/export.py"} viewer'], {**env, 'COTOCOA_TEST_START': str(code)}, failure=reason, timeout=60)
    hasty = yaml.safe_dump({'runtime': {'timeout_seconds': 10}, **yaml.safe_load(env['COTOCOA_TEST_PLAN'])})
    execute('launch-one-executable-leaves', [
        'srun', '--kill-on-bad-exit=0', '-n', '6', str(BUILD/'tests/selfstart_c'), '5',
        f'{sys.executable} {ROOT/"tests/export.py"} viewer'],
        {'COTOCOA_TEST_PLAN': hasty, 'COTOCOA_TEST_START': '1', 'COTOCOA_TEST_START_MPI': '1'},
        failure='timeout waiting for the other programs of the job to open a context', timeout=60)
    # [export] of the simulation's own input: the last ranks become `first` and then `second`, which this table names in the other order.
    viewer = f'{sys.executable} {ROOT/"tests/table.py"}'
    table = {'programs': {'second': {'command': f'{viewer} second', 'ranks': 2}, 'first': {'command': f'exec {viewer} "first"'}}, 'connections': [
        {'from': 'cells', 'to': 'first.slow', 'columns': ['slow'], 'every': 4}, {'from': 'sim.cells', 'to': 'first.some', 'columns': ['x'], 'every': 3, 'selection': 'slow > 450'},
        {'from': 'cells', 'to': 'second.cells', 'columns': ['id', 'x'], 'every': 5}, {'from': 'wave', 'to': 'second.sum', 'reduce': 'sum'}]}
    start, env_table = ['srun', '--kill-on-bad-exit=1', '-n'], {'COTOCOA_TEST_TABLE': json.dumps(table)}
    text = execute('launch-export-table', [*start, '6', str(BUILD/'tests/table_fortran')], env_table)
    assert 'PASS first' in text and 'PASS second' in text, text
    execute('launch-export-table-ranks', [*start, '3', str(BUILD/'tests/table_fortran')], env_table,
            failure='the programs take the last 3 ranks, and none of the 3 ranks of the job is left for the simulation')
    execute('launch-export-table-twice', [*start, '4', str(BUILD/'tests/table_fortran')], {**env_table, 'COTOCOA_PLAN': 'some.plan'},
            failure='the job already has a CoToCoA configuration (COTOCOA_PLAN); remove [export] from the input')
    table['connections'][0]['columns'] = ['id', 'fast']
    execute('launch-export-table-wrong', [*start, '4', str(BUILD/'tests/table_fortran')], {'COTOCOA_TEST_TABLE': json.dumps(table)},
            failure="[export] connection 1 (cells -> first.slow): cells has no column 'fast'; it has id, x, slow")
    # A program that gives a value, and sees what the simulation sends.
    giver = {'programs': {'model': {'command': f'{viewer} model'}}, 'connections': [{'from': 'wave', 'to': 'model.wave'}],
             'inputs': [{'from': 'model.drive', 'to': 'sim.drive', 'every': 2, 'ahead': 3}]}
    text = execute('launch-export-table-input', [*start, '4', str(BUILD/'tests/table_fortran')],
                   {'COTOCOA_TEST_TABLE': json.dumps(giver), 'COTOCOA_TEST_DRIVE': '1'})
    assert 'PASS model' in text, text
    giver['inputs'][0]['to'] = 'drove'
    execute('launch-export-table-input-wrong', [*start, '4', str(BUILD/'tests/table_fortran')], {'COTOCOA_TEST_TABLE': json.dumps(giver)},
            failure='[export] input 1 (model.drive -> drove): the simulation takes no value drove from another program; it takes drive')
    # The receivers wait for a simulation that has gone, and this launcher does not end them.
    execute('launch-export-table-stop', ['srun', '--kill-on-bad-exit=0', '-n', '6', str(BUILD/'tests/table_fortran')],
            {**env_table, 'COTOCOA_TEST_STOP': '1'}, failure='program=sim: the program ended before it closed its context', timeout=60)
    for how in ('fork', 'handler'):
        text = execute(f'launch-leave-{how}', ['srun', '--kill-on-bad-exit=1', '-n', '2', str(BUILD/'tests/leave_c'), how])
        assert text.count('PASS closed') == 2 and 'cotocoa:' not in text, text
    execute('launch-no-plan', _launch_command('slurm', steps, OUTPUT, 8, 'none'), failure='no program brought a plan')
    path = OUTPUT/'launch-probe.yaml'
    plan = OUTPUT/'launch-probe-run/cotocoa.plan'
    execute('launch-wrong-ranks', ['srun', '--kill-on-bad-exit=1', '-n', '5', str(BUILD/'cotocoa-probe')],
            {'COTOCOA_PLAN': str(plan)}, failure='has 3 ranks; the plan says 2')
    # The controller also ends ranks that never reach MPI_Init.
    text, _ = couple('launch-asleep', {name: (['/bin/sleep', '30'], 2) for name in simple}, [link()], seconds=1.5,
                     failure='exceeded timeout_seconds')
    assert 'ranks without a status record: [0, 1, 2, 3]' in text, text
    stalled = pair('stalled', 'python', 'python')
    text, _ = couple('launch-stalled', stalled, [link()], {'COTOCOA_TEST_STALL': '90'}, seconds=40, failure='exceeded timeout_seconds')
    assert 'producer flush step=99 sent=1' in text and 'consumer open' in text, text
    couple('launch-progress', pair('progress', 'python', 'python'), [link()])
    # A file system that does not respond: opening a pipe that nobody reads takes for ever. The programs must not wait for it.
    directory = OUTPUT/'launch-stuck-record-run'
    directory.mkdir()
    for rank in range(4):
        os.mkfifo(directory/f'rank-{rank:06d}.json')
    path = OUTPUT/'launch-stuck-record.yaml'
    path.write_text(yaml.safe_dump({'runtime': {'timeout_seconds': 60}, 'connections': [link(), link('text')],
                                    'programs': {name: {'command': p[0], 'ranks': p[1]} for name, p in simple.items()}}))
    config = load_config(path)
    (directory/'cotocoa.plan').write_text(config.text())
    text = execute('launch-stuck-record', _launch_command('slurm', commands(config), directory, 4, 'stuck'),
                   {'COTOCOA_PLAN': str(directory/'cotocoa.plan'), 'COTOCOA_RUN_DIR': str(directory)})
    assert text.count('the file system does not respond') == 4, text
    # Without the controller the library itself gives up after timeout_seconds.
    path = OUTPUT/'launch-stalled.yaml'
    directory = OUTPUT/'native-timeout-run'
    directory.mkdir()
    config = yaml.safe_load(path.read_text())
    config['runtime']['timeout_seconds'] = 1
    path.write_text(yaml.safe_dump(config))
    (directory/'cotocoa.plan').write_text(load_config(path).text())
    execute('launch-native-timeout', _launch_command('slurm', commands(load_config(path)), directory, 4, 'native'),
            {'COTOCOA_PLAN': str(directory/'cotocoa.plan'), 'COTOCOA_RUN_DIR': str(directory)}, failure='timeout waiting for')
    states = [json.loads(p.read_text()) for p in directory.glob('rank-*.json')]
    assert any(s['phase'] == 'failed' and 'timeout waiting' in s['detail'] for s in states), states


def examples():
    # examples/export, with a viewer that checks instead of drawing.
    settings = yaml.safe_load((ROOT/'examples/export/cotocoa.yaml').read_text())
    viewer = """
from cotocoa import Context
peaks, planes = {}, {}
with Context('viewer') as ctx:
    for message in ctx.receive():
        with message:
            (planes if message.port == 'slice' else peaks)[message.step] = message.array
assert list(planes) == list(peaks) == list(range(20, 201, 20)), (planes, peaks)
assert all(planes[s].shape == (60, 40) and planes[s].max() == peaks[s][0] < 100 for s in planes)
print('PASS', flush=True)
"""
    couple('example-export', {'simulation': ([str(BUILD/'heat')], 2), 'viewer': ([sys.executable, '-c', viewer], 1)},
           settings['connections'])
    # examples/input: the model decides from what it has seen, so the steps must not depend on the timing.
    settings, seen = yaml.safe_load((ROOT/'examples/input/cotocoa.yaml').read_text()), set()
    thermostat = (ROOT/'examples/input/thermostat.py').read_text()+"print('PASS', flush=True)\n"
    for ranks in (1, 3):
        text, _ = couple(f'example-input-{ranks}', {'rod': ([str(BUILD/'rod')], 2),
                         'thermostat': ([sys.executable, '-c', thermostat], ranks)}, settings['connections'])
        seen.add(tuple(line for line in text.splitlines() if line.startswith('step ')))
    assert len(seen) == 1 and len(seen.pop()) > 4, seen
    for source, target in (('c', 'fortran'), ('fortran', 'python'), ('python', 'c')):
        for name, groups in (('snapshot', 2), ('task', 1)):
            command = {'c': [str(BUILD/f'{name}_c')], 'fortran': [str(BUILD/f'{name}_fortran')],
                       'python': [sys.executable, str(ROOT/f'examples/{name}{"s" if name == "task" else ""}/python.py')]}
            port = 'sum' if name == 'task' else 'potential'
            couple(f'example-{name}-{source}-{target}', {'producer': ([*command[source], 'producer'], 2),
                                                          'consumer': ([*command[target], 'consumer'], 2, groups)},
                   [link(port, kind='task' if name == 'task' else 'stream')])


def legacy():
    """The original request interface with its Coupler."""
    for label, native, env in (('owned', 'legacy_c', {}), ('borrowed', 'legacy_c', {'COTOCOA_TEST_BORROWED': '1'}),
                               *((f'python-{d}', 'legacy_typed', {'COTOCOA_LEGACY_DTYPE': str(d)}) for d in range(3))):
        native = str(BUILD/'tests'/native)
        worker = [sys.executable, str(ROOT/'tests/legacy_worker.py')] if 'python' in label else [native, 'consumer']
        steps = [(2, [native, 'producer']), (1, [native, 'coupler']), (2, worker)]
        execute(f'legacy-{label}', _launch_command('slurm', steps, OUTPUT, 5, f'legacy-{label}'), env)


def typed_send():
    typed([0])


def typed_borrow():
    typed([1])


def typed_task():
    typed([2])


GROUPS = (coupling, typed_send, typed_borrow, typed_task, multiplex, latest, borrow, export, app, inputs, launch, examples, legacy)


def main():
    if not os.environ.get('SLURM_JOB_ID'):
        raise SystemExit('requires a Slurm allocation of eight ranks')
    os.chdir(ROOT)
    OUTPUT.mkdir(parents=True)
    names = sys.argv[1:] or [g.__name__ for g in GROUPS]
    failed = []
    for name in names:
        try:
            next(g for g in GROUPS if g.__name__ == name)()
        except AssertionError as exc:
            failed.append(name)
            print(f'FAIL {name}: {exc}', flush=True)
    print(f'{passed} cases passed; failed groups: {failed or "none"}', flush=True)
    sys.exit(bool(failed))


if __name__ == '__main__':
    main()
