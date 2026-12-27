"""Static validation of a configuration and its translation to a plan; never initializes MPI."""
from __future__ import annotations
import ast
from dataclasses import dataclass
import math
import os
from pathlib import Path
import re
import shutil


class ConfigError(ValueError):
    pass


REDUCTIONS = ('min', 'max', 'sum', 'mean')
REMOVED = {
    'shape': 'the shape is taken from the array at every send',
    'global_shape': 'pass global_shape to send, or let the Assembler derive it',
    'mode': 'borrow and send may be used on the same port',
    'distribution': 'every rank sends its own array',
}
MAX_POINTS = 65536
MAX_AHEAD = 4000


def _read_yaml(path):
    import yaml

    class UniqueLoader(yaml.SafeLoader):
        pass

    def mapping(loader, node, deep=False):
        result = {}
        for key_node, value_node in node.value:
            key = loader.construct_object(key_node, deep=deep)
            if not isinstance(key, str) or key in result:
                raise ConfigError(f'duplicate or non-string setting: {key!r}')
            result[key] = loader.construct_object(value_node, deep=deep)
        return result

    UniqueLoader.add_constructor(yaml.resolver.BaseResolver.DEFAULT_MAPPING_TAG, mapping)
    if path.stat().st_size > 1048576:
        raise ConfigError('configuration exceeds 1 MiB')
    try:
        return yaml.load(path.read_text(encoding='utf-8'), Loader=UniqueLoader)
    except yaml.YAMLError as exc:
        raise ConfigError(f'invalid YAML: {exc}') from exc


def _keys(value, allowed, required, where):
    if not isinstance(value, dict):
        raise ConfigError(f'{where} must be a mapping')
    unknown = set(value)-set(allowed)
    missing = set(required)-set(value)
    if unknown or missing:
        raise ConfigError(f'{where}: unknown={sorted(unknown)}, missing={sorted(missing)}')


def _integer(value, where, low=1, high=2**63-1):
    if type(value) is not int or not low <= value <= high:
        raise ConfigError(f'{where} must be an integer from {low} to {high}')
    return value


def _real(value, where):
    if isinstance(value, str) and re.fullmatch(r'[-+]?[0-9.]+[eE][-+]?[0-9]+', value):
        raise ConfigError(f'{where}: YAML reads {value} as a text; write it with a point and a sign, such as 1.0e+30')
    try:
        finite = type(value) in (int, float) and math.isfinite(value)
    except OverflowError:
        finite = False
    if not finite:
        raise ConfigError(f'{where} must be a finite number')
    return value


def _name(value, where):
    if not isinstance(value, str) or not re.fullmatch(r'[A-Za-z_][A-Za-z0-9_-]{0,62}', value):
        raise ConfigError(f'{where} must be a name of at most 63 ASCII characters')
    return value


def _label(value, where):
    if not isinstance(value, str) or not value.strip() or len(value.encode('utf-8')) > 63:
        raise ConfigError(f'{where} must contain 1 to 63 UTF-8 bytes')
    if any(ord(ch) < 32 or ord(ch) == 127 for ch in value) or value != value.strip():
        raise ConfigError(f'{where} cannot contain control characters or outer blanks')
    return value


def _choice(value, where, allowed):
    if not isinstance(value, str) or value not in allowed:
        raise ConfigError(f'{where} must be one of {", ".join(allowed)}, not {value!r}')
    return value


def _names(value, where, most):
    if not isinstance(value, list) or not 1 <= len(value) <= most:
        raise ConfigError(f'{where} must list 1 to {most} names')
    names = [_name(x, where) for x in value]
    if len(set(names)) != len(names):
        raise ConfigError(f'{where} repeats a name')
    return names


MAX_COMPARISONS, MAX_QUANTITIES = 64, 16
_TOKENS = re.compile(r'(?:\s|[A-Za-z_][A-Za-z0-9_]*|[-+]?(?:[0-9]+\.?[0-9]*|\.[0-9]+)(?:[eE][-+]?[0-9]+)?(?![A-Za-z0-9_.])|[<>=!]=|[<>()\[\],=])*', re.ASCII)
COMPARISONS = {ast.Eq: '==', ast.NotEq: '!=', ast.Lt: '<', ast.LtE: '<=', ast.Gt: '>', ast.GtE: '>='}


def _subject(node, where, trigger):
    """What is compared with numbers: `vz`, or `max(rho, z=[0, 4])` for a trigger. None if the node is neither."""
    if not trigger:
        return _name(node.id, where) if isinstance(node, ast.Name) else None
    if not (isinstance(node, ast.Call) and isinstance(node.func, ast.Name) and node.func.id in REDUCTIONS and
            len(node.args) == 1 and isinstance(node.args[0], ast.Name) and len(node.keywords) <= 3 and
            None not in (axes := [k.arg for k in node.keywords]) and len(set(axes)) == len(axes)):
        return None
    ranges = {k.arg: ast.literal_eval(k.value) for k in node.keywords}
    _selection(ranges, where)
    return f'{node.func.id}({", ".join([_name(node.args[0].id, where), *(f"{k}={v!r}" for k, v in ranges.items())])})'


def _logic(node, where, trigger):
    if isinstance(node, ast.BoolOp):
        word = ' and ' if isinstance(node.op, ast.And) else ' or '
        return '('+word.join(_logic(x, where, trigger) for x in node.values)+')'
    if isinstance(node, ast.UnaryOp) and isinstance(node.op, ast.Not):
        return 'not '+_logic(node.operand, where, trigger)
    if isinstance(node, ast.Compare) and all(type(op) in COMPARISONS for op in node.ops):
        sides, signs = [node.left, *node.comparators], [COMPARISONS[type(op)] for op in node.ops]
        subjects = [_subject(x, where, trigger) for x in sides]
        named = [x is not None for x in subjects]
        if named in ([True, False], [False, True]) or (named == [False, True, False] and '!=' not in signs):
            words = [s or repr(_real(ast.literal_eval(x), where)) for x, s in zip(sides, subjects)]
            return ' '.join(w for pair in zip(words, [*signs, '']) for w in pair).strip()
    raise ValueError(ast.unparse(node))


def _condition(value, where, trigger=False):
    """The text of a condition. Its grammar is a part of Python's, without comments and other things that the C reader has not."""
    try:
        if stray := value[_TOKENS.match(value).end():]:
            raise ValueError(f'unexpected {(stray.split() or [stray])[0]!r}')
        tree = ast.parse(' '.join(value.split()), mode='eval').body
        text = _logic(tree, where, trigger)
        nodes = list(ast.walk(tree))
    except ConfigError:
        raise
    except (SyntaxError, ValueError, RecursionError, MemoryError) as exc:
        example = 'max(rho, z=[0, 4]) > 3 and not min(phi) < -1' if trigger else 'vz > 0 and not (x < 10 or x > 50)'
        raise ConfigError(f'{where} is not a condition such as "{example}": {exc}') from None
    if sum(len(n.ops) for n in nodes if isinstance(n, ast.Compare)) > MAX_COMPARISONS:
        raise ConfigError(f'{where} has more than {MAX_COMPARISONS} comparisons')
    if len({_subject(n, where, trigger) for n in nodes if isinstance(n, ast.Call)}) > MAX_QUANTITIES:
        raise ConfigError(f'{where} has more than {MAX_QUANTITIES} different quantities')
    return text


def _selection(value, where):
    if isinstance(value, str):
        return ['where '+_condition(value, where)]
    if not isinstance(value, dict):
        raise ConfigError(f'{where} must map axis or column names to a value, [low, high] or [low, high, stride], or be a condition on columns')
    lines = []
    for name, chosen in value.items():
        _name(name, where)
        if type(chosen) in (int, float):
            words = [_real(chosen, f'{where}.{name}')]
        elif isinstance(chosen, list) and len(chosen) in (2, 3):
            words = [_real(x, f'{where}.{name}') for x in chosen[:2]]
            words += [_integer(x, f'{where}.{name} stride') for x in chosen[2:]]
        else:
            raise ConfigError(f'{where}.{name} must be a value, [low, high] or [low, high, stride]')
        lines.append(' '.join(['select', name, *map(repr, words)]))
    return lines


def _input_selection(c):
    chosen, where = c.get('selection', {}), f'{c["name"]}.selection'
    if not isinstance(chosen, dict):
        raise ConfigError(f'{where} must map axis names to a grid point or [low, high], such as {{x: [10, 50], z: 16}}')
    for name, points in chosen.items():
        points = points if isinstance(points, list) and len(points) == 2 else [points]
        if any(type(p) not in (int, float) or not float(p).is_integer() for p in points):
            raise ConfigError(f'{where}.{name} must be a grid point or [low, high], without a stride')
    return _selection(chosen, where)


def _points(points, where):
    if not isinstance(points, list) or not 1 <= len(points) <= MAX_POINTS:
        raise ConfigError(f'{where} must list 1 to {MAX_POINTS} points')
    if not all(isinstance(p, list) and 1 <= len(p) <= 3 and len(p) == len(points[0]) for p in points):
        raise ConfigError(f'{where} must give the same one to three coordinates for each point')
    return ['point '+' '.join(repr(float(_real(x, where))) for x in p) for p in points]


def _line(value, where):
    _keys(value, {'from', 'to', 'count'}, {'from', 'to', 'count'}, where)
    count = _integer(value['count'], f'{where}.count', 2, MAX_POINTS)
    ends = value['from'], value['to']
    if not all(isinstance(p, list) and 1 <= len(p) <= 3 for p in ends) or len(ends[0]) != len(ends[1]):
        raise ConfigError(f'{where} needs from and to with one to three coordinates')
    a, b = ([_real(x, where) for x in p] for p in ends)
    return _points([[p+(q-p)*i/(count-1) for p, q in zip(a, b)] for i in range(count)], where)


def extraction_lines(c, where):
    """The plan lines for what a connection takes from a published port."""
    lines = []
    for key in ('every', 'sample'):
        if key in c:
            lines.append(f'{key} {_integer(c[key], f"{where}.{key}")}')
    for key in ('start', 'stop'):
        if key in c:
            lines.append(f'{key} {_integer(c[key], f"{where}.{key}", -2**63)}')
    if 'stop' in c and c['stop'] < c.get('start', 0):
        raise ConfigError(f'{where}: stop is before start, which is {c.get("start", 0)}')
    if 'dtype' in c:
        lines.append(f'dtype {_choice(c["dtype"], f"{where}.dtype", ("float64", "float32"))}')
    if 'selection' in c:
        lines += _selection(c['selection'], f'{where}.selection')
    if 'reduce' in c:
        reduce = c['reduce'] if isinstance(c['reduce'], dict) else {'op': c['reduce']}
        _keys(reduce, {'op', 'over'}, {'op'}, f'{where}.reduce')
        over = _names(reduce['over'], f'{where}.reduce.over', 3) if 'over' in reduce else []
        lines.append(' '.join(['reduce', _choice(reduce['op'], f'{where}.reduce', REDUCTIONS), *over]))
    if 'points' in c and 'line' in c:
        raise ConfigError(f'{where}: give either points or line')
    if 'points' in c:
        lines += _points(c['points'], f'{where}.points')
    if 'line' in c:
        lines += _line(c['line'], f'{where}.line')
    if ('points' in c or 'line' in c) and any(key in c for key in ('selection', 'reduce', 'columns')):
        raise ConfigError(f'{where}: points cannot be combined with selection, reduce or columns')
    if 'columns' in c:
        lines.append(' '.join(['columns', *_names(c['columns'], f'{where}.columns', 32)]))
    if 'trigger' in c:
        if not isinstance(c['trigger'], str):
            raise ConfigError(f'{where}.trigger must be a condition such as "max(rho, z=[0, 4]) > 3 and not min(phi) < -1"')
        lines.append('trigger '+_condition(c['trigger'], f'{where}.trigger', trigger=True))
    return lines


EXTRACTION = {'every', 'start', 'stop', 'selection', 'reduce', 'points', 'line', 'columns', 'sample', 'dtype', 'trigger'}


@dataclass(frozen=True)
class Plan:
    config: Path | None
    producers: tuple
    consumers: tuple
    programs: dict
    connections: tuple
    runtime: dict

    @property
    def ranks(self):
        """All ranks of the job, or None if a program leaves its number open."""
        ranks = [p['ranks'] for p in self.programs.values()]
        return None if None in ranks else sum(ranks)

    def text(self):
        lines = ['COTOCOA_PLAN 1', f'timeout {self.runtime["timeout_seconds"]!r}']
        for name, p in self.programs.items():
            words = ['program', name]
            if p['ranks']:
                words.append(str(p['ranks']))
                if p['group_size']:
                    words.append(str(p['group_size']))
            lines.append(' '.join(words))
        for c in self.connections:
            lines += [f'connection {c["name"]}', 'from '+c['from'].replace('.', ' '), 'to '+c['to'].replace('.', ' ')]
            if c['kind'] == 'task':
                lines.append('task')
            if c['kind'] == 'input':
                lines += ['input', f'every {c["every"]}', f'ahead {c["ahead"]}', *_input_selection(c)]
                continue
            if c['delivery'] == 'latest':
                lines.append('latest')
            lines.append(f'slots {c["buffer_slots"]}')
            if 'axes' in c:
                lines.append('axes '+' '.join(c['axes']))
            lines += [f'{key} {c[key]}' for key in ('units', 'time_unit') if key in c]
            lines += extraction_lines(c, c['name'])
        return '\n'.join(lines)+'\n'


def _programs(raw):
    if not isinstance(raw, dict) or not 2 <= len(raw) <= 64:
        raise ConfigError('programs must contain 2 to 64 programs')
    programs = {}
    for name, p in raw.items():
        _name(name, 'program')
        p = {} if p is None else p
        _keys(p, {'command', 'ranks', 'group_size'}, set(), name)
        ranks = _integer(p['ranks'], f'{name}.ranks', high=1000000) if 'ranks' in p else None
        group = _integer(p['group_size'], f'{name}.group_size', high=1000000) if 'group_size' in p else None
        if group and (not ranks or ranks % group):
            raise ConfigError(f'{name}: ranks must be a multiple of group_size')
        command = p.get('command')
        if command is not None and (not isinstance(command, list) or not command or any(
                not isinstance(x, str) or not x or '\0' in x for x in command)):
            raise ConfigError(f'{name}.command must be a non-empty argv list')
        programs[name] = {'command': command, 'ranks': ranks, 'group_size': group}
    return programs


def _sender(connection):
    """The program that sends first. An input goes the other way: the program that uses the value asks for it."""
    return connection['to' if connection['kind'] == 'input' else 'from'].split('.')[0]


def _receiver(connection):
    return connection['from' if connection['kind'] == 'input' else 'to'].split('.')[0]


def _connection(entry, programs, taken):
    for key, reason in REMOVED.items():
        if isinstance(entry, dict) and key in entry:
            raise ConfigError(f'connection.{key} no longer exists: {reason}; remove it')
    if isinstance(entry, dict) and entry.get('kind') == 'input':
        _keys(entry, {'name', 'from', 'to', 'kind', 'every', 'ahead', 'selection'}, {'from', 'to'}, 'connection of kind input')
    else:
        _keys(entry, {'name', 'from', 'to', 'kind', 'delivery', 'buffer_slots', 'axes', 'units', 'time_unit'} | EXTRACTION,
              {'from', 'to'}, 'connection')
    c = dict(entry)
    ends = []
    for key in ('from', 'to'):
        if not isinstance(c[key], str) or c[key].count('.') != 1:
            raise ConfigError(f'connection.{key} must be program.port')
        program, port = c[key].split('.')
        _name(program, key)
        _name(port, key)
        if program not in programs:
            raise ConfigError(f'connection.{key}: unknown program {program}')
        ends.append((program, port))
    if ends[0][0] == ends[1][0]:
        raise ConfigError('a connection joins two different programs')
    if 'name' not in c:
        base = ends[1][1][:58]
        c['name'] = next(n for n in (base, *(f'{base}_{i}' for i in range(2, 1000))) if n not in taken)
    if _name(c['name'], 'connection.name') in taken:
        raise ConfigError(f'duplicate connection name: {c["name"]}')
    c['kind'] = _choice(c.get('kind', 'stream'), 'kind', ('stream', 'task', 'input'))
    if c['kind'] == 'input':
        c['every'] = _integer(c.get('every', 1), 'every')
        c['ahead'] = _integer(c.get('ahead', 0), 'ahead', 0, MAX_AHEAD)
        _input_selection(c)
        return c
    c['delivery'] = _choice(c.get('delivery', 'all'), 'delivery', ('all', 'latest'))
    c['buffer_slots'] = _integer(c.get('buffer_slots', 2), 'buffer_slots', high=4094)
    if 'axes' in c:
        c['axes'] = _names(c['axes'], 'axes', 3)
    for key in ('units', 'time_unit'):
        if key in c:
            _label(c[key], key)
    if c['kind'] == 'task' and (c['delivery'] != 'all' or EXTRACTION & set(c)):
        raise ConfigError(f'{c["name"]}: tasks deliver every array as it was submitted')
    if c['delivery'] == 'latest' and c['buffer_slots'] < 2:
        raise ConfigError(f'{c["name"]}: latest requires at least two buffer_slots')
    if 'trigger' in c and c['buffer_slots'] < 2:
        raise ConfigError(f'{c["name"]}: trigger requires at least two buffer_slots')
    extraction_lines(c, c['name'])
    return c


def parse_config(data, *, path=None):
    _keys(data, {'schema', 'programs', 'connections', 'runtime'}, {'programs', 'connections'}, 'config')
    if data.get('schema', 2) != 2:
        raise ConfigError('unsupported schema; expected 2. Schema 2 takes types and shapes from the arrays: '
                          'remove schema, dtype, shape, global_shape, mode and distribution')
    runtime = data.get('runtime') or {}
    _keys(runtime, {'timeout_seconds'}, set(), 'runtime')
    timeout = float(_real(runtime.get('timeout_seconds', 0), 'timeout_seconds'))
    if timeout < 0:
        raise ConfigError('timeout_seconds must not be negative')
    programs = _programs(data['programs'])
    raw = data['connections']
    if not isinstance(raw, list) or not 1 <= len(raw) <= 256:
        raise ConfigError('connections must contain 1 to 256 entries')
    connections = []
    for entry in raw:
        connections.append(_connection(entry, programs, {c['name'] for c in connections}))
    first, second = set(map(_sender, connections)), set(map(_receiver, connections))
    if first & second:
        raise ConfigError(f'a program cannot both send and receive: {sorted(first & second)}'+(
            '. The one that takes an input counts as sending, and the one that gives it as receiving'
            if any(c['kind'] == 'input' for c in connections) else ''))
    if first | second != set(programs):
        raise ConfigError(f'programs without a connection: {sorted(set(programs)-first-second)}')
    ports = [c['from'] for c in connections]
    for c in connections:
        if c['kind'] == 'task' and ports.count(c['from']) > 1:
            raise ConfigError(f'{c["from"]}: a task port has one destination')
        if c['kind'] == 'input' and sum(o['kind'] == 'input' and o['to'] == c['to'] for o in connections) > 1:
            raise ConfigError(f'{c["to"]}: an input has one source')
    for name, p in programs.items():
        if p['group_size'] and p['group_size'] != p['ranks'] and (
                name in first or any(_receiver(c) == name and c['kind'] != 'task' for c in connections)):
            raise ConfigError(f'{name}: several groups are for programs that only receive tasks')
    producers = tuple(n for n in programs if n in first)
    consumers = tuple(n for n in programs if n in second)
    return Plan(path, producers, consumers, {n: programs[n] for n in producers+consumers}, tuple(connections),
                {'timeout_seconds': timeout})


def load_config(config):
    """A Plan from a YAML file or from the same settings as a dict."""
    if isinstance(config, dict):
        return parse_config(config)
    path = Path(config).resolve()
    return parse_config(_read_yaml(path), path=path)


def commands(plan):
    """What `cotocoa run` starts: (ranks, argv) of each program."""
    result = []
    for name, p in plan.programs.items():
        if not p['command'] or not p['ranks']:
            raise ConfigError(f'{name}: cotocoa run needs command and ranks')
        command = list(p['command'])
        if '/' in command[0]:
            command[0] = os.path.abspath(plan.config.parent/command[0])  # Preserve venv symlinks.
        else:
            command[0] = shutil.which(command[0]) or command[0]
        if not Path(command[0]).is_file() or not os.access(command[0], os.X_OK):
            raise ConfigError(f'{name}: command is not executable: {command[0]}')
        result.append((p['ranks'], command))
    return result
