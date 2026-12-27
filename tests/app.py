"""A viewer written with App gives the same with any number of processes."""
import os
import sys
import time
import numpy as np
import cotocoa

STEPS = 20
MISTAKE, SLOW = os.environ.get('APP_MISTAKE'), 'APP_SLOW' in os.environ
SHAPE = (300, 200, 100) if 'APP_LARGE' in os.environ else (30, 4, 5)


def phi(step):
    return np.arange(np.prod(SHAPE), dtype=float).reshape(SHAPE)+1000.0*step


def simulation():
    with cotocoa.Context('sim') as ctx:
        rank, n = ctx.comm.Get_rank(), SHAPE[0]//2
        ctx.define('phi', SHAPE, offset=(n*rank, 0, 0), shape=(n, *SHAPE[1:]), axes=('x', 'y', 'z'))
        ctx.define_rows('rows', ['x', 'id'], id='id')
        for step in range(STEPS):
            ctx.publish('phi', phi(step)[n*rank:n*(rank+1)], step=step, time=step*0.5, offset=(n*rank, 0, 0))
            mine = np.arange(rank, step, 2)        # `step` rows on both ranks together
            ctx.publish_rows('rows', {'x': np.full(len(mine), 0.5), 'id': 2**60+mine}, step=step)


app = cotocoa.App('viewer')


@app.each('phi')
def draw(frame):
    if MISTAKE == 'function' and frame.step == 4:
        raise RuntimeError('step 4')
    time.sleep(0.02*(frame.step % 3))       # they end in another order
    np.testing.assert_array_equal(frame.array, phi(frame.step))
    assert frame.time == frame.step*0.5 and frame.axes == ('x', 'y', 'z') and list(frame.coordinates['z']) == list(range(SHAPE[2]))
    return os.getpid(), frame.array[::2].copy() if 'APP_LARGE' in os.environ else frame.step


@app.each('third', 'top')
def both(third, top):
    assert third.step == top.step and top.array[0] == third.array.max()
    return third.step


@app.each('rows')
def rows(frame):
    ids = frame.column('id')
    assert ids.dtype == np.int64 and sorted(ids.tolist()) == [2**60+i for i in range(frame.step)] and (frame.column('x') == 0.5).all()
    return len(ids)


class History:
    """What it sees depends on what it has seen."""
    def __init__(self, factor=1):
        self.factor, self.pid, self.processes = factor, os.getpid(), set()
        self.top_before, self.rises, self.calls = 0, [], []

    @app.on('top')
    def top(self, frame):
        if MISTAKE == 'object' and frame.step == 6:
            raise RuntimeError('step 6')
        time.sleep(0.05 if SLOW else 0)
        self.rises.append((frame.step, float(frame.array[0])-self.top_before))
        self.top_before = float(frame.array[0])
        self.calls.append(('top', frame.step))

    @app.on(draw)
    def add(self, step, value):
        assert np.array_equal(value[1], phi(step)[::2]) if 'APP_LARGE' in os.environ else value[1] == step
        self.calls.append(('drawn', step))
        self.processes.add(value[0])

    @app.on(both)
    @app.on(rows)
    def number(self, step, value):
        assert value == step
        self.calls.append(('number', step))

    @app.on('third', 'top')
    def pair(self, third, top):
        assert top.array[0] == third.array.max()
        self.calls.append(('pair', third.step))

    def finish(self):
        assert self.pid == os.getpid()
        return self


app.register(History)
app.register(History, factor=2)


work = np.empty(500000 if 'APP_LARGE' in os.environ else 10)


@app.each('phi')
def reuse(frame):
    """What it returns is changed by the next call, and by the methods that get it."""
    work[:] = frame.step+1
    return work


class Change:
    def __init__(self):
        self.seen = []

    @app.on(reuse)
    def change(self, step, value):
        self.seen.append((step, value.min(), value.max()))
        time.sleep(0.002)
        value -= 5

    def finish(self):
        assert self.seen == [(s, s+1, s+1) for s in range(STEPS)], self.seen


class Again(Change):
    def change(self, step, value):      # takes what the method of the parent class took
        super().change(step, value)
        value[:] = 0


app.register(Change)
app.register(Again)


@app.register
class Newest:
    seen = 0

    def __init__(self):
        self.steps = []

    if MISTAKE != 'port':
        @app.on('now')
        def now(self, frame):
            self.steps.append(frame.step)

    @app.on('nowhere' if MISTAKE == 'unconnected' else 'top')
    def top(self, frame):
        self.seen += 1

    def finish(self):
        assert self.seen == STEPS and (MISTAKE or (self.steps and self.steps == sorted(set(self.steps)) and all(s % 5 == 0 for s in self.steps)))


if sys.argv[1] == 'sim':
    simulation()
else:
    first, second, *nothing = app.run()
    assert (first.factor, second.factor, *nothing) == (1, 2, None, None, None)
    peak = float(phi(0).max())
    for h in (first, second):
        assert h.rises == [(s, 1000.0 if s else peak) for s in range(STEPS)]
        # As with one process: every frame in the order in which it was sent, and what a function makes of it right behind.
        assert h.calls == [(name, s) for s in range(STEPS) for name, every in
                           (('drawn', 1), ('top', 1), ('pair', 3), ('number', 3), ('number', 2)) if s % every == 0]
    print(f'PASS app: {len(first.processes)} processes drew', flush=True)
