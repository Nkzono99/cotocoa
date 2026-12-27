import os
import sys
import numpy as np
if sys.argv[1] == 'viewer' and 'COTOCOA_TEST_START' in os.environ:
    if os.environ.get('COTOCOA_TEST_START_MPI'):
        import mpi4py.MPI  # which it finalizes at the exit
    sys.exit(int(os.environ['COTOCOA_TEST_START']))
from cotocoa import Context
import export_cases as cases

name = sys.argv[1]
with Context(name) as ctx:
    rank = ctx.comm.Get_rank()
    if name == 'sim':
        offset, shape = cases.PARTS[rank]
        for port, dtype in (('phi', 'float64'), ('rho', 'float64'), ('flags', 'int32')):
            ctx.define(port, cases.SHAPE, offset=offset, shape=shape, dtype=dtype, axes=('x', 'y', 'z'), units='V', time_unit='s')
        ctx.define('surface', cases.SHAPE[:2], offset=offset[:2], shape=shape[:2], dtype='float32')
        ctx.define_rows('particles', cases.COLUMNS, id='id', time_unit='s')
        ctx.define('unused', (4,), offset=(0,), shape=(4 if rank == 0 else 0,))
        ghost = [slice(o, o+n) for o, n in zip(offset, shape)]
        for step in range(cases.STEPS):
            assert not ctx.wants('unused', step)
            for port in ('phi', 'rho', 'flags', 'surface'):
                assert ctx.wants(port, step) == cases.wanted(port, step), (port, step)
                if not ctx.wants(port, step):
                    continue
                ndim = 2 if port == 'surface' else 3
                # One ghost layer below, and C or Fortran order in turn.
                low = [max(0, o-1) for o in offset[:ndim]]
                part = cases.whole(port, step)[tuple(slice(a, s.stop) for a, s in zip(low, ghost))]
                box = ctx.needed(port)
                if box is not None:
                    assert len(box[0]) == len(box[1]) == ndim
                    assert all(o >= p and o+n <= p+q for o, n, p, q in zip(*box, offset, shape)), (port, box)
                else:
                    assert port == 'rho' or rank == 4, (port, step, rank)
                    part = np.zeros((1,)*ndim, part.dtype)  # Never read.
                ctx.publish(port, np.array(part, order='CF'[step % 2]), step=step, time=step*0.5, offset=low)
            if ctx.wants('particles', step):
                x, vz, id, species = cases.particles(rank, step)
                keep = species == 1
                ctx.publish_rows('particles', {'x': x[keep], 'vz': vz[keep], 'id': id[keep]}, step=step, time=step*0.5)
    else:
        seen = {case: [] for case in cases.CASES}
        for m in ctx.receive():
            with m:
                port, settings, value, axes = cases.CASES[m.port]
                expected = value(m.step)
                assert expected is not None, (m.port, m.step)
                assert m.array.dtype == expected.dtype and m.shape == expected.shape, (m.port, m.array.dtype, m.shape, expected.shape)
                (np.testing.assert_allclose if 'sum' in m.port or m.port in ('mean_z', 'points', 'line') else np.testing.assert_array_equal)(
                    m.array, expected, err_msg=f'{m.port} step {m.step}')
                assert m.axes == axes and m.time == m.step*0.5 and m.source_rank == -1 and m.sequence == len(seen[m.port])+1
                reduce = settings.get('reduce')
                assert m.source_port == port and m.reduce == (reduce['op'] if isinstance(reduce, dict) else reduce)
                if port == 'particles':
                    assert m.form == 'rows' and m.columns == tuple(settings.get('columns', cases.COLUMNS))
                    assert np.array_equal(m.column('x'), expected[:, m.columns.index('x')]) if 'x' in m.columns else True
                    if 'id' in m.columns:
                        ids = m.column('id')
                        assert ids.dtype == np.int64 and np.array_equal(ids, cases.IDS[m.port](m.step)), (m.port, m.step)
                else:
                    ndim = 2 if port == 'surface' else 3
                    assert m.form == 'grid' and m.grid_shape == cases.SHAPE[:ndim] and m.grid_axes == ('x', 'y', 'z')[:ndim]
                    assert m.units == ('1' if port == 'surface' else 'V')
                if m.port == 'box':
                    assert {k: list(v) for k, v in m.coordinates.items()} == {'x': [1, 4, 7], 'y': [4, 5, 6], 'z': [0, 1, 2, 3, 4]}
                if m.port == 'plane':
                    assert list(m.coordinates['z']) == [2]
                if m.port == 'points':
                    assert np.array_equal(np.stack([m.coordinates[a] for a in 'xyz'], axis=1), cases.POINTS)
                if m.port == 'mean_z':
                    assert set(m.coordinates) == {'x', 'y'}
                seen[m.port].append(m.step)
        for case, (_, _, value, _) in cases.CASES.items():
            assert seen[case] == [s for s in range(cases.STEPS) if value(s) is not None], (case, seen[case])
        print(f'PASS export {sum(map(len, seen.values()))} frames of {len(seen)} connections', flush=True)
