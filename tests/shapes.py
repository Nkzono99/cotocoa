"""Arrays whose shape changes from call to call, assembled without a configured shape."""
import sys
import numpy as np
from cotocoa import Assembler, Context


def part(rank, step):
    """Unequal parts of a grid that grows with the step."""
    n = 2+step
    return (0 if rank == 0 else n, 0), (n if rank == 0 else 3*n, 4+step)


name = sys.argv[1]
with Context(name) as ctx:
    if name == 'producer':
        rank = ctx.comm.Get_rank()
        for step in range(20):
            offset, shape = part(rank, step)
            i, j = np.indices(shape)
            ctx.send('field', (i+offset[0])*1000.0+j+step, step=step, offset=offset)
            ctx.send('text', np.arange(step % 3+1, dtype='i4'), step=step)
    else:
        frames = 0
        with Assembler(max_pending_steps=20) as assembler:
            for m in ctx.receive():
                with m:
                    assert m.global_shape is None
                    if m.port == 'text':
                        assert m.array.tolist() == list(range(m.step % 3+1))
                        continue
                    assert (m.offset, m.shape) == part(m.source_rank, m.step)
                    frame = assembler.push(m)
                if frame is not None:
                    i, j = np.indices((4*(2+frame.step), 4+frame.step))
                    np.testing.assert_array_equal(frame.array, i*1000.0+j+frame.step)
                    frames += 1
        assert frames == 20
        print('PASS arrays that change their shape', flush=True)
