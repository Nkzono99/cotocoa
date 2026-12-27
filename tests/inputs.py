"""A program takes values from another one: what the model had seen when it was asked does not depend on their speed.

The simulation goes from step 7 to 31. In every step it takes its inputs and then publishes rho, whose maximum is
100*step+5; `top` is that maximum, and `spike` as well, but only if it is above 1200. The model answers with the step
and time it is asked for, the last top it has seen, and how many spikes. `wave` is a grid of which rank 0 needs a part,
rank 2 one that overlaps it, and rank 1 nothing. Of `cut`, a grid like it, the model gives a part that only rank 0 needs."""
import os
import sys
import time
import numpy as np
import cotocoa

FIRST, LAST, SHAPE = 7, 31, (4, 3, 6)
MISTAKE = os.environ.get('INPUTS_MISTAKE')
CONNECTIONS = [
    {'from': 'sim.rho', 'to': 'model.top', 'reduce': 'max'},
    {'from': 'sim.rho', 'to': 'model.spike', 'reduce': 'max', 'trigger': 'max(rho) > 1200'},
    {'from': 'model.now', 'to': 'sim.now', 'kind': 'input'},
    {'from': 'model.early', 'to': 'sim.early', 'kind': 'input', 'ahead': 3},
    {'from': 'model.slow', 'to': 'sim.slow', 'kind': 'input', 'every': 5, 'ahead': 7},
    {'from': 'model.wave', 'to': 'sim.wave', 'kind': 'input', 'every': 2, 'ahead': 4},
    {'from': 'model.cut', 'to': 'sim.cut', 'kind': 'input', 'every': 2, 'ahead': 4, 'selection': {'x': [1, -1], 'z': 1}}]


def wave(step):
    x, y, z = np.ogrid[:4, :3, :6]
    return step+100.0*x+10*y+z


def simulation():
    with cotocoa.Context('sim') as ctx:
        rank = ctx.comm.Get_rank()
        ctx.define('rho', (6,), offset=(2*rank,), shape=(2,), axes=('x',))
        for port in ('now', 'early', 'slow', 'unused'):
            ctx.define_input(port, (4,))
        low, planes = {0: (0, 4), 1: (0, 0), 2: (2, 4)}[rank]
        for port in ('wave', 'cut'):
            ctx.define_input(port, SHAPE, offset=(0, 0, low), shape=(4, 3, planes) if planes else (0, 0, 0), dtype='float32',
                             axes=('x', 'y', 'z'), units='V/m')
        assert (ctx.input_range('cut'), ctx.input_range('wave'), ctx.input_range('unused')) == (((1, 0, 1), (3, 3, 1)), ((0, 0, 0), SHAPE), None)
        for step in range(FIRST, LAST+1):
            when = {'step': step, 'time': 0.5*step, 'time_step': 0.5}
            for port, asked_for, asked_at in (('now', step, step), ('early', step, max(FIRST, step-3)), ('slow', step//5*5, max(FIRST, step//5*5-7))):
                top = 100*(asked_at-1)+5 if asked_at > FIRST else -1
                expected = [asked_for, 0.5*asked_for, top, max(0, asked_at-12)]
                assert ctx.input(port, **when).tolist() == expected, (port, step, expected, ctx._inputs[port])
            assert ctx.input('unused', **when) is None
            part = ctx.input('wave', **when)
            assert np.array_equal(part, wave(step//2*2)[:, :, low:low+planes]) if planes else part.size == 0
            expected = np.zeros(part.shape)
            if rank == 0:
                expected[1:, :, 1] = wave(step//2*2)[1:, :, 1]
            assert np.array_equal(ctx.input('cut', **when), expected)
            ctx.publish('rho', 100.0*step+2*rank+np.arange(2), step=step, offset=(2*rank,))


def answer(message, top, spikes):
    if message.port == 'wave':
        assert (message.shape, message.axes, message.units, message.dtype) == (SHAPE, ('x', 'y', 'z'), 'V/m', np.float32)
        return wave(message.step)
    if message.port == 'cut':
        assert (message.shape, message.axes, message.grid_shape, message.grid_axes) == ((3, 3), ('x', 'y'), SHAPE, ('x', 'y', 'z'))
        x, y, z = (message.coordinates[axis] for axis in 'xyz')
        assert (x.tolist(), y.tolist(), z.tolist()) == ([1, 2, 3], [0, 1, 2], [1])
        return message.step+100*x[:, None]+10*y+z
    assert message.kind == 'input' and message.shape == (4,) and message.array is None and message.source == 'sim'
    if MISTAKE and message.step == 12:
        return {'shape': [1, 2, 3], 'none': None, 'nan': [0, 0, 0, np.nan]}[MISTAKE]
    return [message.step, message.time, top, spikes]


def model():
    """With a Context, whose ranks receive together."""
    with cotocoa.Context('model') as ctx:
        top, spikes = -1, 0
        for message in ctx.receive():
            if message.port == 'top':
                top = message.array[0]
            elif message.port == 'spike':
                spikes += 1
            elif MISTAKE != 'silent':
                message.reply(answer(message, top, spikes))
                if MISTAKE == 'twice':
                    message.reply(answer(message, top, spikes))
            message.complete()
        if ctx.comm.Get_rank() == 0:
            print('PASS inputs', flush=True)


def app():
    """With App, whose processes answer by themselves."""
    app = cotocoa.App('model')

    @app.register
    class Seen:
        def __init__(self):
            self.top, self.spikes = -1, 0

        @app.on('top')
        def see_top(self, frame):
            time.sleep(0.004*(frame.step % 3))
            self.top = frame.array[0]

        @app.on('spike')
        def see_spike(self, frame):
            self.spikes += 1

        @app.provide('now')
        @app.provide('early')
        @app.provide('slow')
        def value(self, now):
            return answer(now, self.top, self.spikes)

        def finish(self):
            return self.spikes

    pids = set()

    @app.provide('wave')
    def wave_of(now):
        time.sleep(0.01*(now.step % 3))     # the answers come in another order
        pids.add(os.getpid())
        return answer(now, None, None)

    @app.provide('cut')
    def part_of_wave(now):
        return answer(now, None, None)
    assert app.run() == [LAST-11]
    print('PASS inputs with App', flush=True)


if __name__ == '__main__':
    {'sim': simulation, 'model': model, 'app': app}[sys.argv[1]]()
