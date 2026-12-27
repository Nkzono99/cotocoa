"""What tests/export.* publish, and what each connection must deliver, computed with NumPy.

Five ranks own a 9 x 7 x 5 grid in unequal parts; the last one owns nothing.
"""
import numpy as np

SHAPE = (9, 7, 5)
RANKS = 5
STEPS = 14
PARTS = [((0, 0, 0), (4, 3, 5)), ((4, 0, 0), (5, 3, 5)), ((0, 3, 0), (4, 4, 5)), ((4, 3, 0), (5, 4, 5)), ((0, 0, 0), (0, 0, 0))]
COLUMNS = ('x', 'vz', 'id')


def field(port, i, j, k, step):
    if port == 'phi':
        return 1000.0*step+100*i+10*j+k+0.25*((i*j*k) % 3)
    if port == 'rho':
        return step % 4+0.001*(i+j+k)
    if port == 'flags':
        return (i*j+k+step).astype(np.int32)
    return (i-0.5*j+step).astype(np.float32)  # surface: without the third axis


def whole(port, step):
    return field(port, *np.indices(SHAPE), step) if port != 'surface' else field(port, *np.indices(SHAPE[:2]), 0, step)


def particles(rank, step):
    """The rows of a rank: x, vz, id, species. Only species 1 is published. An id has more bits than a double."""
    n = np.arange(500*rank+7*step, dtype=np.int64)
    k = 100000*rank+n
    return ((k*37) % 901)/100.0, ((k*53) % 201-100)/10.0, (rank+40 << 48)+n, (n % 3).astype(np.int32)


def rows(step, columns=COLUMNS, keep=lambda x, vz, id: True, dtype=float):
    parts = [particles(r, step) for r in range(RANKS)]
    x, vz, id, species = (np.concatenate(p) for p in zip(*parts))
    table, chosen = {'x': x, 'vz': vz, 'id': id}, (species == 1) & keep(x, vz, id)
    return np.stack([table[c][chosen].astype(dtype) for c in columns], axis=1)


def sampled(x, vz, id):
    """What `sample: 10` keeps: one id in ten, by a hash."""
    v = id.astype(np.uint64)
    v = (v ^ (v >> np.uint64(30)))*np.uint64(0xbf58476d1ce4e5b9)
    v = (v ^ (v >> np.uint64(27)))*np.uint64(0x94d049bb133111eb)
    return (v ^ (v >> np.uint64(31))) % np.uint64(10) == 0


def far(x, vz, id):
    return x >= 1000


EXCLUDED, INCLUDED = (40 << 48)+3, (41 << 48)+100001


def logic(x, vz, id):
    return (vz > 5) & ~(((x >= 2) & (x < 6.5)) | (id == EXCLUDED)) | (id == INCLUDED)


# Exact ids of the cases that contain them.
IDS = {'rows': lambda s: rows(s, ['id'], dtype=np.int64)[:, 0], 'sample': lambda s: rows(s, ['id'], sampled, np.int64)[:, 0],
       'logic': lambda s: rows(s, ['id'], logic, np.int64)[:, 0], 'nothing': lambda s: rows(s, ['id'], far, np.int64)[:, 0]}


def interpolate(array, points):
    result = []
    for p in points:
        base = [min(int(v), n-2) for v, n in zip(p, array.shape)]
        corner = array[tuple(slice(b, b+2) for b in base)]
        for v, b in zip(p, base):
            corner = corner[0]*(1-(v-b))+corner[1]*(v-b)
        result.append(corner)
    return np.array(result)


POINTS = [[0, 0, 0], [3.5, 2.25, 1], [8, 6, 4], [3.75, 2.5, 3.5], [4, 3, 0.125]]
LINE = [[8*i/10, 1.0, 4-4*i/10] for i in range(11)]


def when(condition, value):
    return lambda step: value(step) if condition(step) else None


# name: (port, settings, value of a step or None, axes)
CASES = {
    'all': ('phi', {}, lambda s: whole('phi', s), ('x', 'y', 'z')),
    'plane': ('phi', {'selection': {'z': 2}}, lambda s: whole('phi', s)[:, :, 2], ('x', 'y')),
    'last_plane': ('phi', {'selection': {'x': -1}}, lambda s: whole('phi', s)[-1], ('y', 'z')),
    'box': ('phi', {'selection': {'x': [1, 7, 3], 'y': [-3, -1]}, 'dtype': 'float32'},
            lambda s: whole('phi', s)[1:8:3, 4:].astype(np.float32), ('x', 'y', 'z')),
    'row': ('phi', {'selection': {'y': 6, 'z': [0, 4, 2]}}, lambda s: whole('phi', s)[:, 6, ::2], ('x', 'z')),
    'single': ('phi', {'selection': {'x': 8, 'y': 0, 'z': 3}}, lambda s: whole('phi', s)[8:9, 0, 3], ('value',)),
    'max': ('phi', {'reduce': 'max'}, lambda s: whole('phi', s).max(keepdims=True)[0, 0], ('value',)),
    'mean_z': ('phi', {'reduce': {'op': 'mean', 'over': ['z']}}, lambda s: whole('phi', s).mean(axis=2), ('x', 'y')),
    'sum_xy': ('phi', {'selection': {'x': [2, 6], 'y': [1, 5, 2]}, 'reduce': {'op': 'sum', 'over': ['x', 'y']}},
               lambda s: whole('phi', s)[2:7, 1:6:2].sum(axis=(0, 1)), ('z',)),
    'min_x': ('phi', {'reduce': {'op': 'min', 'over': ['x']}, 'dtype': 'float32'},
              lambda s: whole('phi', s).min(axis=0).astype(np.float32), ('y', 'z')),
    'points': ('phi', {'points': POINTS}, lambda s: interpolate(whole('phi', s), POINTS), ('point',)),
    'line': ('phi', {'line': {'from': [0, 1, 4], 'to': [8, 1, 0], 'count': 11}, 'every': 2},
             when(lambda s: s % 2 == 0, lambda s: interpolate(whole('phi', s), LINE)), ('point',)),
    'schedule': ('rho', {'every': 3, 'start': 2, 'stop': 11, 'selection': {'x': [0, 3]}},
                 when(lambda s: s in (2, 5, 8, 11), lambda s: whole('rho', s)[:4]), ('x', 'y', 'z')),
    'trigger': ('phi', {'trigger': 'max(rho) > 3', 'selection': {'z': 0}},
                when(lambda s: s % 4 == 3, lambda s: whole('phi', s)[:, :, 0]), ('x', 'y')),
    'trigger_self': ('rho', {'trigger': 'mean(rho, x=[5, 8]) < 1', 'every': 2},
                     when(lambda s: s % 4 == 0, lambda s: whole('rho', s)), ('x', 'y', 'z')),
    # Steps 3, 7 and 11 by the first condition, less 11 by the second and 3 by the third.
    'trigger_three': ('surface', {'trigger': 'max(rho) > 3 and not (max(flags, x=[0, 8], y=6) >= 60 or min(phi, z=0) < 3001)'},
                      when(lambda s: s == 7, lambda s: whole('surface', s)), ('x', 'y')),
    # Many Intel programs take the smallest numbers for zero.
    'trigger_zero': ('surface', {'trigger': 'max(rho, x=0, y=0, z=0) > 0'}, when(lambda s: s % 4, lambda s: whole('surface', s)), ('x', 'y')),
    'above_zero': ('particles', {'selection': 'vz > 0', 'columns': ['vz']}, lambda s: rows(s, ['vz'], lambda x, vz, id: vz > 0), ('row', 'column')),
    'below_zero': ('particles', {'selection': '0 > vz', 'columns': ['vz']}, lambda s: rows(s, ['vz'], lambda x, vz, id: vz < 0), ('row', 'column')),
    'flags': ('flags', {'selection': {'y': 1}}, lambda s: whole('flags', s)[:, 1], ('x', 'z')),
    'flag_sum': ('flags', {'reduce': 'sum'}, lambda s: np.array([whole('flags', s).sum()], float), ('value',)),
    'surface': ('surface', {}, lambda s: whole('surface', s), ('x', 'y')),
    'rows': ('particles', {}, rows, ('row', 'column')),
    'fast': ('particles', {'selection': {'vz': [5, 10]}, 'columns': ['vz', 'x'], 'every': 4},
             when(lambda s: s % 4 == 0, lambda s: rows(s, ['vz', 'x'], lambda x, vz, id: vz >= 5)), ('row', 'column')),
    'logic': ('particles', {'selection': f'vz > 5 and not (2 <= x < 6.5 or id == {EXCLUDED}) or id == {INCLUDED}', 'columns': ['vz', 'id']},
              lambda s: rows(s, ['vz', 'id'], logic), ('row', 'column')),
    'sample': ('particles', {'sample': 10, 'dtype': 'float32'},
               lambda s: rows(s, keep=sampled, dtype=np.float32), ('row', 'column')),
    'nothing': ('particles', {'selection': {'x': [1000, 2000]}, 'columns': ['id'], 'every': 7},
                when(lambda s: s % 7 == 0, lambda s: rows(s, ['id'], far)), ('row', 'column')),
}


def connections(producer='sim', consumer='viewer'):
    return [{'from': f'{producer}.{port}', 'to': f'{consumer}.{name}', **settings}
            for name, (port, settings, _, _) in CASES.items()]


def wanted(port, step):
    """Whether a connection reads this port at this step, as the producer must see it."""
    for source, settings, _, _ in CASES.values():
        start, stop = settings.get('start', 0), settings.get('stop', step)
        if start <= step <= stop and (step-start) % settings.get('every', 1) == 0 and \
                (port == source or f'({port}' in settings.get('trigger', '')):
            return True
    return False
