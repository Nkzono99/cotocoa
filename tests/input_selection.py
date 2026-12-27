"""The part of an input that a connection selects, for any grids, ranges, and parts of the ranks: input_selection.py sim|model|app MISTAKE.

The model gives numbers that follow from the positions that it is told. In the simulation, every rank must have those of
the points that it needs and the connection selects, and 0 elsewhere. A rank without such points must get no message."""
import sys
import numpy as np
import cotocoa

RANKS, STEPS, CASES = 5, 4, 60
MISTAKES = {
    'outside': ({'x': [2, 9]}, 'connection v: selection x [2, 9] is not within the grid points 0 to 7'),
    'reversed': ({'x': [5, 2]}, 'connection v: selection x [5, 2] is not within the grid points 0 to 7'),
    'axis': ({'w': 1}, "connection v: the grid has no axis 'w'; it has x, y"),
    'twice': ({'x': 1}, 'define_input v: two axes have the name x'),
    'caught': ({'x': [2, 9]}, 'input_range v: its define_input failed'),
    'names': ({'x': [2, 5]}, 'define_input v: the ranks define different arrays')}


def cases():
    """(global shape, axes, selection, type, and the offset and shape of the part of each rank) for each port."""
    random = np.random.default_rng(3)
    for i in range(CASES):
        grid = [int(n) for n in random.integers(1, 9, 1+i % 3)]
        axes = 'xyz'[:len(grid)] if i % 4 else ()
        selection = {}
        for d, n in enumerate(grid):
            low, high = sorted(int(v) for v in random.integers(0, n, 2))
            chosen = [None, low, [low, high], [low-n, high-n], low-n][random.integers(5)]
            if chosen is not None:
                selection[axes[d] if axes else f'axis_{d}'] = chosen
        parts = []
        for _ in range(RANKS):
            offset = [int(random.integers(0, n)) for n in grid]
            parts.append((offset, [int(random.integers(0, n-o+1)) for n, o in zip(grid, offset)]))
        if i % 5 == 0:
            parts = [([0]*len(grid), grid)]*RANKS
        yield grid, axes, selection, ('float64', 'float32')[i % 2], parts


def connections():
    return [{'from': f'model.v{i}', 'to': f'sim.v{i}', 'kind': 'input', 'every': 1+i % 2, 'ahead': i % 3, 'selection': case[2]}
            for i, case in enumerate(cases())]


def chosen(grid, axes, selection):
    """Whether each point of the grid is selected."""
    whole = np.ones(grid, bool)
    for d, n in enumerate(grid):
        s = selection.get(axes[d] if axes else f'axis_{d}', [0, n-1])
        low, high = ((v+n if v < 0 else v) for v in (s if isinstance(s, list) else (s, s)))
        inside = (np.arange(n) >= low) & (np.arange(n) <= high)
        whole &= inside.reshape([-1 if k == d else 1 for k in range(len(grid))])
    return whole


def simulation(mistake):
    with cotocoa.Context('sim') as ctx:
        rank = ctx.comm.Get_rank()
        if mistake == 'caught':         # a program that goes on after the error may not crash
            for ask in (lambda: ctx.define_input('v', (8, 8), axes='xy'), lambda: ctx.input_range('v'), lambda: ctx.input('v', step=0)):
                try:
                    ask()
                except (RuntimeError, ValueError) as error:
                    print(rank, error, flush=True)
            raise RuntimeError('three errors')
        if mistake != 'none':
            ctx.define_input('v', (8, 8), axes={'names': 'xy' if rank < 3 else 'yx', 'twice': 'xx'}.get(mistake, 'xy'))
            return
        given = list(cases())
        for i, (grid, axes, _, dtype, parts) in enumerate(given):
            ctx.define_input(f'v{i}', grid, offset=parts[rank][0], shape=parts[rank][1], dtype=dtype, axes=axes)
        for step in range(STEPS):
            for i, (grid, axes, selection, dtype, parts) in enumerate(given):
                numbers = np.where(chosen(grid, axes, selection), 1+np.arange(np.prod(grid)).reshape(grid)+1000*(step//(1+i % 2)*(1+i % 2)), 0)
                mine = tuple(slice(o, o+n) for o, n in zip(*parts[rank]))
                got = ctx.input(f'v{i}', step=step)
                assert got.dtype == dtype and np.array_equal(got, numbers[mine]), (rank, step, i, selection, parts[rank])
        if rank == 0:
            print('PASS inputs with a selection', flush=True)


KNOWN = list(cases())


def answer(message):
    grid, axes, selection, dtype, parts = KNOWN[int(message.port[1:])]
    names = tuple(axes) or tuple(f'axis_{d}' for d in range(len(grid)))
    assert message.grid_shape == tuple(grid) and message.grid_axes == names and message.dtype == dtype
    kept = tuple(a for a in names if not isinstance(selection.get(a), int))
    assert message.axes == (kept or ('value',)), (message.axes, selection)
    places = [message.coordinates[a].astype(int) for a in names]
    assert message.shape == (tuple(len(p) for a, p in zip(names, places) if a in kept) or (1,))
    # Nothing goes to a rank that needs none of the points, apart from the word to rank 0 that there is an answer.
    whole = chosen(grid, axes, selection)
    counts = [np.count_nonzero(whole[tuple(slice(o, o+n) for o, n in zip(*part))]) for part in parts]
    receivers = 0 if min(counts) == whole.sum() else 1+sum(n > 0 for n in counts[1:])
    assert len(message._question) == HEAD+56*receivers, (message.port, counts)
    return (1+np.arange(np.prod(grid)).reshape(grid)+1000*message.step)[np.ix_(*places)].reshape(message.shape)


HEAD = 24+4*4+3*8+5*64+9*8+3*64     # cotocoa_question without its boxes


def model():
    with cotocoa.Context('model') as ctx:
        for message in ctx.receive():
            message.reply(answer(message))
            message.complete()


def app():
    app = cotocoa.App('model')
    for i in range(CASES):
        app.provide(f'v{i}')(lambda now: answer(now))
    app.run()


if __name__ == '__main__':
    {'sim': simulation, 'model': lambda _: model(), 'app': lambda _: app()}[sys.argv[1]](sys.argv[2])
