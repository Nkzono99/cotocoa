"""Ranks that wait for each other in different calls: export_order.py PROGRAM CASE."""
import sys
import time
import numpy as np
from cotocoa import Context

name, case = sys.argv[1:]
PART, STEPS = 1000, 12
EVENTS = (0, 5), (0, 6)      # when the condition of each port holds
with Context(name) as ctx:
    rank, ranks = ctx.comm.Get_rank(), ctx.comm.Get_size()
    if name == 'sim':
        publish = lambda port, step: ctx.publish(port, np.full(PART, step+1.0), step=step, offset=(PART*rank,))
        ports = {'flush': 'abc', 'late': 'a', 'together': 'a', 'latest': 'abc', 'event': 'ab'}[case]
        for port in ports:
            ctx.define(port, (PART*ranks,), offset=(PART*rank,), shape=(PART,))
        for step in range(STEPS):
            if case == 'flush':             # rank 1 ends the trigger of `a`, rank 0 is still busy with `b`
                time.sleep(0.05 if rank == 1 else 0)
                for port in ports:
                    time.sleep(0.1 if port == 'b' and rank == 0 else 0)
                    publish(port, step)
                before = time.time(), ctx.waited()
                ctx.flush()
                assert ctx.waited()-before[1] <= time.time()-before[0]+1e-3      # nothing is counted twice
                ctx.comm.Barrier()
            elif case == 'latest':          # rank 2 asks whether there is room while rank 1 owes its part of the trigger
                time.sleep(0.3 if step == 0 and rank == 1 else 0)
                for port in ports:
                    publish(port, step)
            elif case == 'event':
                for i, port in enumerate(ports):
                    ctx.publish(port, np.full(PART, step+1.0 if step in EVENTS[i] else -1.0), step=step, offset=(PART*rank,))
                time.sleep(0.02)
            else:                           # arrays of every rank and frames, to one program
                if case == 'together':
                    ctx.comm.Barrier()
                elif step == 0 and rank == 1:
                    time.sleep(0.5)
                ctx.send('note', np.full(PART, float(rank)), step=step)
                publish('a', step)
    else:
        seen = {}
        for m in ctx.receive():
            with m:
                assert (m.array == (m.source_rank if m.port == 'note' else m.step+1.0)).all(), (m.port, m.step)
                seen.setdefault((m.port, m.source_rank), []).append(m.step)
                time.sleep(0.01 if case == 'together' else (0.5 if case == 'event' and m.step == 0 else 0))
        for (port, source), steps in seen.items():      # in order within a connection
            if case == 'event':
                assert steps == list(EVENTS['ab'.index(port)]), (port, steps)
                continue
            assert steps == sorted(set(steps)) and (len(steps) == STEPS or case == 'latest' and port == 'c'), (port, source, steps)
        assert len(seen) == {'flush': 3, 'late': 5, 'together': 5, 'latest': 3, 'event': 2}[case], seen.keys()
        if ctx.comm.Get_rank() == 0:
            print(f'PASS {case}', flush=True)
