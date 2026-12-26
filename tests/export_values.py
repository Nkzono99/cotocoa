"""Not a number, whole numbers above 2^53, large arrays of which little is taken, and calls in the wrong order."""
import ctypes
import sys
import numpy as np
import pytest
from cotocoa import Context
from cotocoa._native import Column, Options

PART, STEPS = 700, 4
name = sys.argv[1]


def field(step):
    """Step 0 has no NaN, steps 1 and 2 have one at the end or the start, and step 3 has nothing else."""
    a = np.random.default_rng(step).normal(size=(PART*4, 3))
    if step in (1, 2):
        a[-1 if step == 1 else 0, 1] = np.nan
    return a if step < 3 else np.full(a.shape, np.nan)


with Context(name) as ctx:
    if name == 'sim':
        rank, ranks = ctx.comm.Get_rank(), ctx.comm.Get_size()
        with pytest.raises(RuntimeError, match='two axes have the name x'):
            ctx.define('twice', (4, 4), offset=(0, 0), shape=(4, 4), axes=('x', 'x'))
        ctx.send('sent', np.arange(3.), step=0)
        with pytest.raises(RuntimeError, match='already used send'):
            ctx.define('sent', (4,), offset=(0,), shape=(4 if rank == 0 else 0,))
        ctx.define('field', (PART*ranks, 3), offset=(PART*rank, 0), shape=(PART, 3))
        ctx.define_rows('rows', ['x', 'id', 'key'], id='id')
        for step in range(STEPS):
            ctx.publish('field', np.array(field(step)[PART*rank:PART*(rank+1)], order='CF'[step % 2]), step=step, offset=(PART*rank, 0))
        ids = 2**53+np.arange(4, dtype=np.int64)
        ctx.publish_rows('rows', {'x': np.arange(4.)+10*rank, 'id': ids, 'key': ids}, step=0)
        # rows_begin of a step, then publish_rows of another
        with pytest.raises(RuntimeError, match='call rows_begin for step 2 first'):
            ctx._call('publish_rows', b'rows', ctypes.byref(Options(2, False, 0.0)))
        column = Column(ids.ctypes.data, 4, 8, 1.0)
        ctx._call('rows_begin', b'rows', 1, (Column*3)(column, column, column), 0, None, 1)
        with pytest.raises(RuntimeError, match='call rows_begin for step 2 first'):
            ctx._call('publish_rows', b'rows', ctypes.byref(Options(2, False, 0.0)))
        with pytest.raises(RuntimeError, match='non-finite time'):
            ctx.publish('field', np.zeros((PART, 3)), step=STEPS, time=float('nan'), offset=(PART*rank, 0))
    else:
        seen = {}
        for m in ctx.receive():
            with m:
                seen.setdefault(m.port, []).append(m.step)
                a = field(m.step)
                if m.port in ('min', 'max'):
                    np.testing.assert_array_equal(m.array, [getattr(a, m.port)()])
                elif m.port in ('min_x', 'max_x'):
                    np.testing.assert_array_equal(m.array, getattr(a, m.port[:3])(axis=0))
                elif m.port in ('one', 'some'):
                    assert set(m.column('id') - 2**53) == ({1} if m.port == 'one' else {1, 2}) and m.shape[0] % 4 == 0, m.column('id')
                elif m.port != 'sent':
                    np.testing.assert_allclose(m.array, [a.sum()], atol=1e-9)
        # A NaN meets every condition.
        assert {k: seen[k] for k in ('high', 'low', 'total')} == dict.fromkeys(('high', 'low', 'total'), [1, 2, 3]), seen
        assert all(len(seen[k]) == n for k, n in (('min', STEPS), ('min_x', STEPS), ('max_x', STEPS), ('one', 1), ('some', 1), ('sent', 4))), seen
        print('PASS values', flush=True)
