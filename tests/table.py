"""The programs that tests/table.f90 starts: table.py NAME."""
import sys
from mpi4py import MPI
import numpy as np
from cotocoa import Context

name = sys.argv[1]
if name == 'model':
    import cotocoa
    app = cotocoa.App(name)

    @app.register
    class Model:
        def __init__(self):
            self.seen = 0

        @app.on('wave')
        def see(self, frame):
            assert frame.step == self.seen
            self.seen += 1

        @app.provide('drive')
        def drive(self, now):
            return 100.0*now.step+self.seen

    app.run()
    print('PASS', name, flush=True)
    sys.exit()
# Steps and values of each port. `some` reads the column that is slow to evaluate, but does not take it.
expected = {
    'first': {'slow': (range(0, 10, 4), lambda x, s: np.c_[100*x+s]), 'some': (range(0, 10, 3), lambda x, s: np.c_[x[100*x+s > 450]])},
    'second': {'cells': (range(0, 10, 5), lambda x, s: np.c_[x-0.5, x]), 'sum': (range(10), lambda x, s: np.array([(x*s).sum()]))},
}[name]
with Context(name) as ctx:
    assert ctx.comm.Get_size() == (2 if name == 'second' else 1)
    x, steps = np.arange(3*(MPI.COMM_WORLD.Get_size()-3))+0.5, {port: [] for port in expected}
    for m in ctx.receive():
        with m:
            steps[m.port].append(m.step)
            values = expected[m.port][1](x, m.step)
            assert np.array_equal(m.array, values), (m.port, m.step, m.array, values)
    assert steps == {port: list(taken) for port, (taken, _) in expected.items()}, steps
    if ctx.comm.Get_rank() == 0:
        print('PASS', name, flush=True)
