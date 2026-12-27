"""Random conditions with and, or, not: what C selects is what Python makes of the same text."""
import random
import re
import sys
import numpy as np

SHAPE, STEPS, RANKS, BIG = (24, 5, 3), 6, 4, 2**53
SIGNS = ('<', '<=', '>', '>=', '==', '!=')


def join(rng, compare, depth=0):
    """A random condition of comparisons."""
    kind = rng.random()
    if depth == 4 or kind < 0.35:
        return compare(rng)
    if kind < 0.5:
        return f'not {join(rng, compare, 4)}' if rng.random() < 0.5 else f'not ({join(rng, compare, depth+1)})'
    text = rng.choice((' and ', ' or ')).join(join(rng, compare, depth+1) for _ in range(rng.choice((2, 2, 3))))
    return f'({text})' if rng.random() < 0.6 else text


def around(rng, subject, value):
    """subject op number, number op subject, or both."""
    form = rng.random()
    if form < 0.6:
        return f'{subject} {rng.choice(SIGNS)} {value(rng)}'
    if form < 0.8:
        return f'{value(rng)}{rng.choice(SIGNS)}{subject}'
    return f'{value(rng)} {rng.choice(SIGNS[:5])} {subject} {rng.choice(SIGNS[:5])} {value(rng)}'


def row(rng):
    name = rng.choice(('x', 'id', 'key', 'kind'))
    return around(rng, name, {
        'x': lambda r: r.choice(('0', '-0.5', '.25', '+1.5', '2.5e-1', repr(r.uniform(-2, 2)))),
        'kind': lambda r: r.choice(('1', '2.0', '2.5', '-1', '1e30'))}.get(
            name, lambda r: r.choice((str(BIG+r.randrange(-3, 12)), f'{BIG}.0', '1.0e+30', '-1.0e+30', '-9223372036854775808', '9223372036854775807'))))


def quantity(rng):
    text = f'{rng.choice(("min", "max", "sum", "mean"))}({rng.choice(("a", "b"))}'
    for axis, n in zip('xyz', SHAPE):
        if rng.random() < 0.35:
            low = rng.randrange(n)
            high = rng.randrange(low, n)
            text += f', {axis}={rng.choice((low, low-n, [low, high], [low-n, high-n], [low, high, 2]))}'
    return around(rng, text+')', lambda r: repr(round(r.uniform(-1.5, 1.5), 3)))


def connections():
    rng = random.Random(5)
    return [{'from': 'sim.rows', 'to': f'viewer.rows{i}', 'selection': join(rng, row), 'columns': ['id']} for i in range(120)] + \
        [{'from': 'sim.a', 'to': f'viewer.step{i}', 'trigger': join(rng, quantity), 'reduce': 'sum'} for i in range(80)]


def table(rank, step):
    rng = np.random.default_rng([rank, step])
    x = rng.choice([0.0, -0.5, 0.25, 1.5, np.nan, np.inf, -np.inf, 2.0], 700)
    return {'x': np.where(rng.random(700) < 0.5, rng.normal(size=700), x), 'id': BIG+rng.integers(-4, 13, 700),
            'key': rng.choice([2**63-1, -2**63, *range(BIG-4, BIG+13)], 700), 'kind': rng.integers(-2, 4, 700).astype(np.int32)}


def grids(step):
    rng = np.random.default_rng(100+step)
    a, b = rng.normal(size=SHAPE), rng.normal(size=SHAPE)
    if step == 3:
        b[7, 2, 1] = np.nan
    return {'a': a, 'b': b}


def reduction(name):
    def reduce(a, **ranges):
        for axis, chosen in ranges.items():
            low, high, stride = (*chosen, 1)[:3] if isinstance(chosen, list) else (chosen, chosen, 1)
            axis = 'xyz'.index(axis)
            n = a.shape[axis]
            a = a.take(range(low % n, high % n+1, stride), axis)
        return float(getattr(np, name)(a))
    return reduce


REDUCE = {name: reduction(name) for name in ('min', 'max', 'sum', 'mean')}


def fires(text, step):
    names = {**REDUCE, **grids(step)}
    return any(np.isnan(eval(q, names)) for q in re.findall(r'\w+\([ab][^)]*\)', text)) or eval(text, names)


if __name__ == '__main__':
    from cotocoa import Context
    conditions = [c.get('selection') or c['trigger'] for c in connections()]
    with Context(sys.argv[1]) as ctx:
        if sys.argv[1] == 'sim':
            rank = ctx.comm.Get_rank()
            first, count = rank*7, 7 if rank < 3 else 3
            for port in 'ab':
                ctx.define(port, SHAPE, offset=(first, 0, 0), shape=(count, *SHAPE[1:]), axes=('x', 'y', 'z'))
            ctx.define_rows('rows', ['x', 'id', 'key', 'kind'], id='id')
            for step in range(STEPS):
                for port, a in grids(step).items():
                    ctx.publish(port, np.array(a[first:first+count], order='CF'[step % 2]), step=step, offset=(first, 0, 0))
                ctx.publish_rows('rows', table(rank, step), step=step)
        else:
            steps, taken = {}, 0
            tables = [[list(zip(*(c.tolist() for c in table(r, s).values()))) for r in range(RANKS)] for s in range(STEPS)]
            codes = [compile(text, 'condition', 'eval') for text in conditions]
            for m in ctx.receive():
                with m:
                    steps.setdefault(m.port, []).append(m.step)
                    if m.port.startswith('rows'):
                        code = codes[int(m.port[4:])]
                        expected = [r[1] for part in tables[m.step] for r in part if eval(code, dict(zip(('x', 'id', 'key', 'kind'), r)))]
                        assert m.column('id').tolist() == expected, (conditions[int(m.port[4:])], m.step)
                        taken += len(expected)
            for i, text in enumerate(conditions[120:]):
                assert steps.get(f'step{i}', []) == [s for s in range(STEPS) if fires(text, s)], text
            assert all(steps[f'rows{i}'] == list(range(STEPS)) for i in range(120))
            print(f'PASS logic: {taken} rows, {sum(len(v) for k, v in steps.items() if k.startswith("step"))} triggers', flush=True)
