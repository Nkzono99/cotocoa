"""A frame, and an array that a rank sends, must reach the consumer while the producer computes outside MPI."""
import sys
import time
import numpy as np
from cotocoa import Context

name = sys.argv[1]
with Context(name) as ctx:
    if name == 'sim':
        rank, ranks = ctx.comm.Get_rank(), ctx.comm.Get_size()
        ctx.define('field', (1000, 1000*ranks), offset=(0, 1000*rank), shape=(1000, 1000))
        for step in range(2):
            ctx.publish('field', np.full((1000, 1000), step+0.5), step=step, time=time.time(), offset=(0, 1000*rank))
            ctx.send('note', np.full(3, step+0.5), step=step, time=time.time())
            until = time.time()+3
            while time.time() < until:
                pass
    else:
        for m in ctx.receive('small' if len(sys.argv) > 2 else None):
            with m:
                delay = time.time()-m.time
                assert delay < 1.0 and (m.array == m.step+0.5).all(), f'{m.port} step {m.step} arrived after {delay:.2f} s'
        print('PASS frames arrive while the producer computes', flush=True)
