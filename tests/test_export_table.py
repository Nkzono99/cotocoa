"""[export] of a simulation's input file: the plan that the C library makes of it, and what it refuses."""
import json
from pathlib import Path
import subprocess
import sys

import pytest

from cotocoa.config import load_config

sys.path.insert(0, str(Path(__file__).parent))
import export_cases  # noqa: E402

checker = Path(__file__).resolve().parents[1]/'build/tests/exportcheck'
pytestmark = pytest.mark.skipif(not checker.exists(), reason='build native exportcheck first')
VIEWER = {'viewer': {'command': 'python viewer.py'}}
PHI = {'from': 'phi', 'to': 'viewer.plane'}
E0 = {'from': 'viewer.wave', 'to': 'e0'}
PROVIDES = 'grid phi x y z\ngrid charge element\n\nrows particles x vx id\n'


def read(settings, provides=None):
    text = settings if isinstance(settings, str) else json.dumps(settings)
    return subprocess.run([str(checker), 'sim', *([provides] if provides else [])], input=text, capture_output=True, text=True)


def table(*connections, programs=VIEWER, **more):
    return {'programs': programs, 'connections': list(connections), **more}


def lines(settings, provides=None):
    result = read(settings, provides)
    assert result.returncode == 0, result.stderr
    ranks, first, *plan = result.stdout.splitlines()
    assert first == 'COTOCOA_PLAN 1'
    return int(ranks.split()[1]), plan


def refused(settings, provides=None):
    result = read(settings, provides)
    assert result.returncode == 1 and result.stdout == '', result
    return result.stderr.strip()


def test_programs():
    assert lines(table(PHI)) == (1, ['program sim', 'program viewer 1', 'connection plane', 'from sim phi', 'to viewer plane', 'every 1'])
    # In the order of the names, however the input file is read.
    b, a = {'from': 'phi', 'to': 'b.x'}, {'from': 'sim.phi', 'to': 'a.x'}
    for programs in ({'b': {'command': 'b', 'ranks': 3}, 'a': {}}, {'a': {}, 'b': {'ranks': 3, 'command': 'b'}}):
        ranks, plan = lines(table(b, a, programs=programs, timeout_seconds=30.5))
        assert ranks == 3 and plan[:4] == ['timeout 30.5', 'program sim', 'program a', 'program b 3']
        assert plan[4:8] == ['connection x', 'from sim phi', 'to b x', 'every 1'] and plan[8] == 'connection x_2'
    assert lines(table(PHI, programs={'viewer': {'ranks': 4}}))[0] == 0      # the user starts it


OPTIONS = [
    ({'every': 100, 'start': -5, 'stop': 90, 'dtype': 'float32', 'delivery': 'latest', 'buffer_slots': 3},
     ['every 100', 'start -5', 'stop 90', 'dtype float32', 'slots 3', 'latest']),
    ({'selection': {'x': [0, 8], 'y': [0, -1, 2], 'z': 4}}, ['every 1', 'select x 0 8', 'select y 0 -1 2', 'select z 4']),
    ({'reduce': 'max'}, ['every 1', 'reduce max']),
    ({'reduce': {'op': 'mean', 'over': ['x', 'y']}}, ['every 1', 'reduce mean x y']),
    ({'points': [[1, 2.5, 3], [4, 5, 6]]}, ['every 1', 'point 1 2.5 3', 'point 4 5 6']),
    ({'line': {'from': [0, 1], 'to': [2, 1], 'count': 3}}, ['every 1', 'point 0 1', 'point 1 1', 'point 2 1']),
    ({'columns': ['x', 'id'], 'sample': 10}, ['every 1', 'sample 10', 'columns x id']),
    ({'selection': 'vz < 0 and not (x < 4 or x > 12)'}, ['every 1', 'where vz < 0 and not (x < 4 or x > 12)']),
    ({'trigger': 'max(rho) > 1\n  or min(phi) < -5\t'}, ['every 1', 'trigger max(rho) > 1 or min(phi) < -5']),
    ({'name': 'mine', 'units': 'elementary charges', 'time_unit': '\u00b5s'}, ['every 1', 'units elementary charges', 'time_unit \u00b5s']),
]


@pytest.mark.parametrize('options,expected', OPTIONS)
def test_options(options, expected):
    plan = lines(table({**PHI, **options}))[1]
    assert plan[2] == f'connection {options.get("name", "plane")}'
    assert plan[5:] == expected


def test_inputs():
    """Values that go the other way, beside the connections or alone."""
    head = ['program sim', 'program viewer 1']
    given = ['from viewer wave', 'to sim e0', 'input']
    assert lines({'programs': VIEWER, 'inputs': [E0]}) == (1, [*head, 'connection e0', *given])
    e0 = {**E0, 'to': 'sim.e0', 'every': 10, 'ahead': 20}
    sent = ['connection plane', 'from sim phi', 'to viewer plane', 'every 1']
    assert lines(table(PHI, inputs=[e0]), PROVIDES+'input e0')[1] == [*head, *sent, 'connection e0', *given, 'every 10', 'ahead 20']
    assert len(lines(table(*[PHI]*200, inputs=[{**E0, 'to': f'e{i}'} for i in range(56)]))[1]) == 2+4*200+4*56       # as many as there may be
    # Names that begin like another one.
    programs = {'view': {}, 'viewer': {}}
    plan = lines(table({**PHI, 'to': 'view.a', 'from': 'simx'}, inputs=[{**E0, 'to': 'simx'}], programs=programs))[1]
    assert plan[3:6] == ['connection a', 'from sim simx', 'to view a'] and plan[7:10] == ['connection simx', 'from viewer wave', 'to sim simx']
    assert 'from is a quantity' in refused(table({**PHI, 'from': 'simx.phi'}))
    # One set of names for both.
    plan = lines(table({**PHI, 'to': 'viewer.e0'}, inputs=[E0, {**E0, 'to': 'b0', 'name': 'mine'}]))[1]
    assert [line for line in plan if line.startswith('connection')] == ['connection e0', 'connection e0_2', 'connection mine']
    # The same plan as from `cotocoa run`, whose lines have the defaults.
    e0['selection'] = {'x': [10, -1], 'z': 16}
    entries = [PHI, {**e0, 'kind': 'input'}]
    theirs = load_config({'programs': {'sim': {}, 'viewer': {'ranks': 1}}, 'connections': [{**c, **{k: f'sim.{c[k]}' for k in ('from', 'to') if '.' not in c[k]}} for c in entries]})
    assert lines(table(PHI, inputs=[e0]))[1][-8:] == theirs.text().splitlines()[-8:]
    assert theirs.text().endswith('ahead 20\nselect x 10 -1\nselect z 16\n')


def test_last_point_of_a_line():
    # 1.6 + (8 - 1.6) is larger than 8, the last grid point here.
    assert lines(table({**PHI, 'line': {'from': [1.6], 'to': [8], 'count': 228}}))[1][-1] == 'point 8'


def test_same_as_a_configuration_file():
    """The table and `cotocoa run` take the same options and make the same plan of them."""
    connections = export_cases.connections()
    settings = table(*connections, programs={'viewer': {'command': 'x'}})
    ours = lines(settings)[1]
    theirs = load_config({'programs': {'sim': {}, 'viewer': {'ranks': 1}}, 'connections': connections}).text().splitlines()[2:]

    def meaning(plan):
        """Connections with their lines in any order, numbers by value, and without the defaults."""
        result, current = [], None
        for line in plan:
            words = []
            for word in line.replace('(', ' ( ').replace(')', ' ) ').replace('[', ' [ ').replace(']', ' ] ').replace(',', ' , ').split():
                try:
                    words.append(float(word))
                except ValueError:
                    words.append(word)
            if words[0] == 'connection':
                current = (words[1], [])
                result.append(current)
            elif current and words not in (['every', 1.0], ['slots', 2.0], ['start', 0.0]) and words[0] not in ('where', 'trigger'):
                current[1].append(words)
        return [(name, sorted(options, key=repr)) for name, options in result]

    assert meaning(ours) == meaning(theirs)


def test_text_of_json():
    settings = r'{"programs":{"viewer":{"command":"sh -c \"a\\nb\" \u00e9\ud83d\ude00"}}, "connections" : [ {"from":"phi","to":"viewer.plane","every":7} ] } '
    assert lines(settings)[1][-1] == 'every 7'
    for number, text in (('1e1', '10'), ('10.0', '10'), ('1.2E+3', '1200'), ('250e-1', '25')):      # as in a JSON Schema
        assert lines(settings.replace('7', number))[1][-1] == f'every {text}'
    for number in ('1.5', '1e-1', '1e30', '1e999', '99999999999999999999'):
        assert f'not valid: every {number}' in refused(settings.replace('7', number))
    for text in ('', '{', '{"a" 1}', '{"a":1,}', '[1 2]', '{"a":1,"a":2}', '"a', r'"\x"', r'"\u12"', r'"\ud800x"', '01', '1.', '-', '{} x', '['*50+']'*50, 'nul'):
        assert 'not valid JSON' in refused(text), text


ERRORS = [
    ('1', '[export]: must be a table'),
    ({}, 'needs another program'),
    ({'programs': VIEWER}, 'needs at least one [[export.connections]]'),
    ({'programs': VIEWER, 'connections': []}, 'needs at least one'),
    ({'every': 1}, '[export]: unknown key every (known: programs'),
    (table(PHI, programs={'viewer': 1}), '[export.programs.viewer]: must be a table'),
    (table(PHI, programs={'viewer': {'command': ['python']}}), '[export.programs.viewer]: command must be a string'),
    (table(PHI, programs={'viewer': {'command': ' '}}), 'command must be a string'),
    (table(PHI, programs={'viewer': {'ranks': 0}}), 'ranks must be an integer from 1'),
    (table(PHI, programs={'viewer': {'ranks': 1.5}}), 'ranks must be an integer from 1'),
    (table(PHI, programs={'sim': {}}), 'sim is the simulation itself'),
    (table(PHI, programs={**VIEWER, 'other': {}}), 'a program has no connection'),
    (table(PHI, programs={**VIEWER, 'other 4': {}}), '[export.programs.other 4]: not a name'),
    (table(PHI, timeout_seconds=-1), '[export]: not valid: timeout -1'),
    (table(PHI, timeout_seconds='30'), 'timeout_seconds must be a number'),
    (table({'from': 'phi'}), '[export] connection 1: needs from (a quantity) and to'),
    (table({'from': 'phi', 'to': 'plane'}), 'to is program.port'),
    (table({'from': 'other.phi', 'to': 'viewer.plane'}), 'from is a quantity'),
    (table({'from': 'phi\nselect z 3\nlatest', 'to': 'viewer.plane'}), 'from is a quantity'),
    (table({'from': 'phi', 'to': 'viewer.plane\nprogram extra 4', 'name': 'a'}), 'to is program.port'),
    (table({'from': 'phi', 'to': 'plot.plane'}), 'there is no [export.programs.plot]'),
    (table(PHI, {**PHI, 'axes': ['x']}), '[export] connection 2: unknown key axes'),
    (table(PHI, {**PHI, 'every': 0}), '[export] connection 2 (phi -> viewer.plane): not valid: every 0'),
    (table({**PHI, 'name from': 1}), 'unknown key name from'),
    (table({**PHI, 'every': True}), 'every must be a number'),
    (table({**PHI, 'every': '10'}), 'every must be a number'),
    (table({**PHI, 'every': [10]}), 'every must be a number'),
    (table({**PHI, 'dtype': 'a b'}), 'dtype must not contain blanks'),
    (table({**PHI, 'columns': 'x'}), 'columns must be a list'),
    (table({**PHI, 'columns': []}), 'columns must not be empty'),
    (table({**PHI, 'columns': ['x', 1]}), 'columns must be a string'),
    (table({**PHI, 'columns': ['x', 'y', 'x']}), 'columns has x twice'),
    (table({**PHI, 'name': 'a'}, {**PHI, 'name': 'a'}), 'name must be a name of at most 63 characters that no other connection has'),
    (table({**PHI, 'name': 'a b'}), 'name must be a name of at most'),
    (table({**PHI, 'delivery': 'newest'}), 'delivery is "all" or "latest"'),
    (table(PHI, {**PHI, 'delivery': 'latest', 'buffer_slots': 1}), 'connection 2 (phi -> viewer.plane): latest needs at least two slots'),
    (table({**PHI, 'start': 5, 'stop': 4}), 'stop is before start'),
    (table({**PHI, 'selection': 4}), 'selection maps axes or columns'),
    (table({**PHI, 'selection': {'z': [4]}}), 'selection.z is a value, [low, high]'),
    (table({**PHI, 'selection': {'z': ['a', 'b']}}), 'selection must be a number'),
    (table({**PHI, 'selection': {'z 3\nselect y': 4}}), 'is not the name of an axis or a column'),
    (table({**PHI, 'selection': 'z >'}), 'not a selection such as'),
    (table({**PHI, 'selection': 'z > 1 # and x > 1'}), 'not a selection such as'),
    (table({**PHI, 'reduce': {'over': ['x']}}), 'reduce needs op'),
    (table({**PHI, 'reduce': 'median'}), 'not valid: reduce median'),
    (table({**PHI, 'reduce': {'op': 'max', 'over': 'x'}}), 'reduce.over must be a list'),
    (table({**PHI, 'reduce': {'op': 'max', 'axes': ['x']}}), 'reduce: unknown key axes (known: op over)'),
    (table({**PHI, 'points': [1, 2]}), 'points lists positions'),
    (table({**PHI, 'points': []}), 'points lists 1 to 65536'),
    (table({**PHI, 'points': [[1], [1, 2]]}), 'not valid: point 1 2'),
    (table({**PHI, 'points': [[1]], 'line': {}}), 'either points or line'),
    (table({**PHI, 'points': [[1]], 'reduce': 'max'}), 'points cannot be combined'),
    (table({**PHI, 'line': {'from': [0, 1], 'to': [2], 'count': 3}}), 'line needs from and to'),
    (table({**PHI, 'line': {'from': [0], 'to': [2], 'count': 1}}), 'count from 2 to 65536'),
    (table({**PHI, 'trigger': {'field': 'rho'}}), 'trigger is a condition such as'),
    (table({**PHI, 'trigger': 'rho > 1'}), 'not a condition such as'),
    (table({**PHI, 'units': ' '}), 'units must be a text of 1 to 63 bytes'),
    (table({**PHI, 'selection': 'x > 1 or '*600+'x > 1'}), 'line too long'),
    (table(*[PHI]*257), 'at most 256 connections'),
    (table(PHI, programs={f'p{i}': {} for i in range(64)}), 'at most 63 programs'),
    (table(*[PHI]*200, inputs=[E0]*57), 'at most 256 connections and inputs'),
    (table(PHI, inputs=[]), '[export]: inputs needs at least one [[export.inputs]]'),
    (table(PHI, inputs=E0), '[export]: inputs needs at least one [[export.inputs]]'),
    (table(inputs=[E0]), '[export]: connections needs at least one [[export.connections]]'),
    (table(PHI, inputs=[1]), '[export] input 1: inputs must be written as [[export.inputs]]'),
    (table(PHI, inputs=[E0, {**E0, 'start': 3}]), '[export] input 2: unknown key start (known: name from to every ahead selection)'),
    (table(PHI, inputs=[{**E0, 'selection': 'x > 1'}]), 'selection is a point or [low, high] for each axis'),
    (table(PHI, inputs=[{**E0, 'selection': {'x': [1, 9, 2]}}]), '[export] input 1 (viewer.wave -> e0): selection.x is a grid point or [low, high], without a stride'),
    (table(PHI, inputs=[{**E0, 'selection': {'x': [1, 9, 1]}}]), 'without a stride'),
    (table(PHI, inputs=[{**E0, 'selection': {'x': [1, 2.5]}}]), 'takes a grid point or [low, high] for each axis'),
    (table(PHI, inputs=[{**E0, 'selection': {'x': '1'}}]), 'selection.x is a grid point or [low, high]'),
    (table(PHI, inputs=[{'to': 'e0'}]), '[export] input 1: needs from (program.port) and to'),
    (table(PHI, inputs=[{**E0, 'from': 'wave'}]), '[export] input 1 (wave -> e0): from is program.port'),
    (table(PHI, inputs=[{**E0, 'to': 'viewer.e0'}]), 'to is a value that the simulation takes'),
    (table(PHI, inputs=[{**E0, 'to': 'e0\nprogram extra 4', 'name': 'a'}]), 'to is a value that the simulation takes'),
    (table(PHI, inputs=[{**E0, 'from': 'model.wave'}]), 'there is no [export.programs.model]'),
    (table(PHI, inputs=[{**E0, 'name': 'plane'}]), 'that no other connection has'),
    (table(PHI, PHI, inputs=[{**E0, 'to': 'b0'}, {**E0, 'ahead': 4001}]), '[export] input 2 (viewer.wave -> e0): not valid: ahead 4001'),
    (table(PHI, inputs=[{**E0, 'every': 0}]), 'not valid: every 0'),
    (table(PHI, inputs=[{**E0, 'ahead': '3'}]), 'ahead must be a number'),
    (table(PHI, inputs=[E0, {**E0, 'from': 'viewer.other'}]), '[export] input 2 (viewer.other -> e0): an input has one source'),
]


@pytest.mark.parametrize('settings,reason', ERRORS)
def test_errors(settings, reason):
    assert reason in refused(settings)


@pytest.mark.parametrize('options,reason', [
    ({}, None), ({'from': 'charge', 'reduce': 'sum', 'trigger': 'max(phi, z=3) > 1'}, None),
    ({'from': 'particles', 'columns': ['id', 'x'], 'selection': 'vx > 0', 'sample': 5}, None),
    ({'from': 'rho'}, 'the simulation has no quantity rho; it has phi, charge, particles'),
    ({'trigger': 'max(rho) > 1'}, 'trigger: the simulation has no quantity rho'),
    ({'trigger': 'max(particles) > 1'}, 'trigger: a trigger watches a grid, not the rows of particles'),
    ({'trigger': 'max(charge, x=1) > 1'}, "trigger: the grid has no axis 'x'; it has element"),
    ({'selection': {'vx': 1}}, "the grid has no axis 'vx'; it has x, y, z"),
    ({'selection': 'x > 1'}, 'phi is a grid; a selection with and, or, not is for rows'),
    ({'columns': ['x']}, 'columns and sample are for rows'),
    ({'reduce': {'op': 'max', 'over': ['w']}}, "cannot reduce over 'w'"),
    ({'points': [[1, 2]]}, 'points need 3 coordinates'),
    ({'from': 'particles', 'reduce': 'max'}, 'particles has rows; reduce and points are for grids'),
    ({'from': 'particles', 'columns': ['x', 'y']}, "particles has no column 'y'; it has x, vx, id"),
    ({'from': 'particles', 'selection': 'y > 1 or x > 1'}, "no column 'y'"),
    ({'from': 'particles', 'selection': {'y': [1, 2]}}, "no column 'y'"),
    ({'from': 'particles', 'selection': {'x': [2, 1]}}, 'the range of column x needs [low, high]'),
])
def test_quantities_of_the_simulation(options, reason):
    """With the list of what the simulation provides, a wrong name is found before MPI starts."""
    settings = table(PHI, {**PHI, **options})
    assert read(settings).returncode == 0
    if reason:
        assert (text := refused(settings, PROVIDES)).startswith('[export] connection 2 (') and reason in text
    else:
        lines(settings, PROVIDES)


def test_values_that_the_simulation_takes():
    settings, takes = table(PHI, inputs=[{**E0, 'to': 'b0'}, E0]), PROVIDES+'input b0\n'
    assert refused(settings, takes) == '[export] input 2 (viewer.wave -> e0): the simulation takes no value e0 from another program; it takes b0'
    assert refused(settings, PROVIDES).startswith('[export] input 1 (viewer.wave -> b0): ') and refused(settings, PROVIDES).endswith('it takes none')
    lines(settings, takes+'  input   e0  ')
    lines(settings, takes+'input e0 x y z')
    # The axes of a selection, if the simulation tells those of the value.
    part = table(PHI, inputs=[{**E0, 'selection': {'x': [10, -1], 'w': 16}}])
    assert refused(part, PROVIDES+'input e0 x y z') == "[export] input 1 (viewer.wave -> e0): the grid has no axis 'w'; it has x, y, z"
    lines(part, PROVIDES+'input e0 x w')
    lines(part, PROVIDES+'input e0')
    # What it takes is not what it sends, whatever the names are.
    assert 'no quantity e0; it has phi, charge, particles' in refused(table({**PHI, 'from': 'e0'}), PROVIDES+'input e0')
    assert 'takes no value phi' in refused(table(PHI, inputs=[{**E0, 'to': 'phi'}]), takes)
    lines(table(PHI, inputs=[{**E0, 'to': 'phi'}]), PROVIDES+'input phi')
    assert 'no quantity phi; it has none' in refused(table(PHI), 'input e0')


@pytest.mark.parametrize('provides', ['input', 'input e0 x y z w', 'inputs e0', 'input '+'x'*64, 'phi x y z', 'grid', 'grid phi', 'grid phi x y z w', 'rows '+' '.join(f'c{i}' for i in range(34)), 'grid phi '+'x'*64])
def test_list_of_quantities(provides):
    assert 'what the simulation provides' in refused(table(PHI), provides)


def test_schema():
    """schema/export.schema.json, which the simulations share, agrees with the reader; it cannot see everything that is wrong."""
    jsonschema = pytest.importorskip('jsonschema')
    schema = json.loads((Path(__file__).resolve().parents[1]/'schema/export.schema.json').read_text())
    drafts = jsonschema.Draft202012Validator, jsonschema.Draft7Validator     # that of the schema which takes $defs
    for validator in drafts:
        validator.check_schema(schema)

    def valid(settings):
        answers = {validator({**schema, '$schema': validator.META_SCHEMA['$schema'], '$ref': '#/$defs/export'}).is_valid(settings) for validator in drafts}
        assert len(answers) == 1, settings
        return answers.pop()

    for options, _ in OPTIONS:
        assert valid(table({**PHI, **options})), options
    for connection in export_cases.connections():
        assert valid(table(connection)), connection
    assert valid({'programs': VIEWER, 'inputs': [E0]})
    assert valid(table(PHI, inputs=[{**E0, 'to': 'sim.e0', 'every': 10, 'ahead': 4000, 'name': 'a', 'selection': {'x': [10, -1], 'z': 16}}]))
    unseen = [reason for settings, reason in ERRORS if valid(json.loads(settings) if isinstance(settings, str) else settings)]
    assert unseen == [
        'sim is the simulation itself', 'a program has no connection', 'from is a quantity', 'there is no [export.programs.plot]',
        'name must be a name of at most 63 characters that no other connection has', 'stop is before start', 'not a selection such as',
        'not a selection such as', 'not valid: point 1 2', 'line needs from and to', 'not a condition such as', 'line too long',
        'at most 256 connections and inputs', 'to is a value that the simulation takes', 'there is no [export.programs.model]', 'that no other connection has',
        '[export] input 2 (viewer.other -> e0): an input has one source']
    assert schema['$defs']['export_input']['properties'].keys() == set(known('[export] input', table(PHI, inputs=[{**E0, 'other': 1}])))
    assert schema['$defs']['export_connection']['properties'].keys() == set(known('[export] connection', table({**PHI, 'other': 1})))
    assert schema['$defs']['export']['properties'].keys() == set(known('[export]:', {'other': 1}))


def known(where, settings):
    """The keys that the reader lists for a table with an unknown one."""
    message = refused(settings)
    assert message.startswith(where)
    return message.split('known: ')[1].rstrip(')').split()
