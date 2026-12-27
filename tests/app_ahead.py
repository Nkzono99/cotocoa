"""The order in which a program sent its frames is kept, although one rank waits for another in between."""
import sys
import numpy as np
import cotocoa

if sys.argv[1] == 'sim':
    with cotocoa.Context('sim') as ctx:
        rank, token = ctx.comm.Get_rank(), np.zeros(1)
        for port in ('whole', 'part'):
            ctx.define(port, (4,), offset=(2*rank,), shape=(2,), axes=('x',))
        if rank == 1:
            ctx.comm.Recv(token, 0)
        for step in range(15):
            for port in ('whole', 'part'):
                ctx.publish(port, np.full(2, float(step)), step=step, offset=(2*rank,))
        if rank == 0:
            ctx.comm.Send(token, 1)
else:
    app = cotocoa.App('viewer')

    @app.register
    class Order:
        def __init__(self): self.seen = []

        @app.on('whole')
        def whole(self, frame): self.seen.append(('whole', frame.step, frame.array.tolist()))

        @app.on('part')
        def part(self, frame): self.seen.append(('part', frame.step, frame.array.tolist()))

        def finish(self): return self.seen

    seen, = app.run()
    assert [s[:2] for s in seen] == [(p, s) for s in range(15) for p in ('whole', 'part') if p == 'part' or s % 10 == 0], seen
    assert all(v == s for _, s, values in seen for v in np.ravel(values)), seen
    print('PASS app ahead', flush=True)
