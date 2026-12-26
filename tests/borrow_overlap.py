"""Overlapping parts of an unchanged array may be on their way at the same time."""
import sys
import numpy as np
from cotocoa import Context

name = sys.argv[1]
with Context(name) as ctx:
    if name == 'producer':
        storage = np.arange(4, dtype=np.float64)+ctx.comm.Get_rank()*100
        tickets = [ctx.borrow('field', storage[s:s+3], step=s) for s in (0, 1)]
        ctx.send('field', storage[::-1], step=2)  # The same port may also copy.
        for ticket in tickets:
            ticket.wait()
    else:
        count = 0
        for message in ctx.receive('field'):
            with message:
                expected = np.arange(4)+message.source_rank*100
                np.testing.assert_array_equal(message.array, expected[::-1] if message.step == 2 else expected[message.step:message.step+3])
                count += 1
        assert count == 6
print('PASS overlapping borrows and send on one port', flush=True)
