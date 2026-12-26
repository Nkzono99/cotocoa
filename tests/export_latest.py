"""Frames for a consumer that is slower than the simulation, and frames that never come."""
import sys
import time
import numpy as np
from cotocoa import Context

STEPS, PART = 200, 50000
name = sys.argv[1]
with Context(name) as ctx:
    if name == 'sim':
        rank, ranks = ctx.comm.Get_rank(), ctx.comm.Get_size()
        ctx.define('field', (PART*ranks,), offset=(PART*rank,), shape=(PART,), axes=('x',))
        times = []
        ctx.comm.Barrier()
        for step in range(STEPS):
            until = time.perf_counter()+0.005
            while time.perf_counter() < until:
                pass
            before = time.perf_counter()
            ctx.publish('field', np.full(PART, float(step)), step=step, offset=(PART*rank,))
            times.append(time.perf_counter()-before)
        # A frame takes the consumer 50 ms. A program that waits for it does so at most steps, not once or twice when the machine is busy.
        slow = {step: round(t, 3) for step, t in enumerate(times) if t > 0.04}
        assert ctx.comm.allreduce(len(slow), max) <= 2, (slow, ctx.waited())
        # The time in flush is spent waiting, and only by the rank that hears of completions.
        waited, before = ctx.waited(), time.perf_counter()
        ctx.flush()
        spent = time.perf_counter()-before
        assert abs(ctx.waited()-waited-spent) < 0.01 and (rank > 0 or spent > 0.02), (waited, ctx.waited(), spent)
    else:
        steps = {'newest': [], 'peaks': []}
        for m in ctx.receive():
            with m:
                assert (m.array == m.step).all(), 'parts of different steps in one frame'
                steps[m.port].append(m.step)
                time.sleep(0.05)
        for port, seen in steps.items():
            assert seen == sorted(set(seen)) and 3 < len(seen) < STEPS/2, (port, seen)
        assert steps['newest'][0] == 0 and steps['newest'][-1] > STEPS*0.7, steps
        assert all(s > 100 and s % 3 == 0 for s in steps['peaks']), steps
        print('PASS newest frames', {port: len(seen) for port, seen in steps.items()}, flush=True)
