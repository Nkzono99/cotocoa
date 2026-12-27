"""Inputs when the ranks of the simulation are not in step: input_order.py CASE sim|model|worker.

lag     Each rank takes its own part of a grid, and rank 0 is far ahead: the answers to the others come early.
order   The frames of `slow` have a share of rank 1, which is late; those of `fast` have not. The model must not see a
        frame of `fast` that was published after the question it answers.
tasks   While the simulation waits for a value, its tasks go to the worker one after the other.
Others  A mistake of the simulation."""
import os
import sys
import time
import numpy as np
import cotocoa

STEPS, TASKS = 30, 4
INPUT = {'from': 'model.v', 'to': 'sim.v', 'kind': 'input'}
CASES = {
    'lag': [{**INPUT, 'every': 2}],
    'lag-ahead': [{**INPUT, 'every': 2, 'ahead': 5}],
    'order': [{'from': 'sim.a', 'to': 'model.slow', 'reduce': 'max'}, {'from': 'sim.b', 'to': 'model.fast', 'selection': {'x': 0}},
              {**INPUT, 'ahead': 2}],
    'tasks': [{'from': 'sim.job', 'to': 'worker.job', 'kind': 'task', 'buffer_slots': TASKS}, INPUT]}


def lag(ctx, rank):
    size = ctx.comm.Get_size()
    ctx.define_input('v', (4*size,), offset=(4*rank,), shape=(4,))
    for step in range(STEPS):
        time.sleep(0.01*rank)
        assert (ctx.input('v', step=step) == step//2*2+np.arange(4*rank, 4*rank+4)/100).all()


def order(ctx, rank):
    size = ctx.comm.Get_size()
    for port in 'ab':
        ctx.define(port, (size,), offset=(rank,), shape=(1,), axes=('x',))
    ctx.define_input('v', (3,))
    for step in range(STEPS):
        before = max(0, step-2)-1       # the last step that was published when the value was asked for
        assert ctx.input('v', step=step).tolist() == [step, before, before], step
        time.sleep(0.01*rank)
        for port in 'ab':
            ctx.publish(port, np.array([float(step)]), step=step, offset=(rank,))


def tasks(ctx, rank):
    ctx.define_input('v', (1,))
    if rank == 0:
        jobs = [ctx.submit('job', np.ones(1), step=i) for i in range(TASKS)]
    ctx.input('v', step=0)
    assert rank or all(job.test() for job in jobs), 'a task has waited for the end of input'


def late(ctx, rank):
    ctx.define_input('v', (1,))
    ctx.input('v', step=1, time=0.5)


def undefined(ctx, rank):
    ctx.define_input('v', (1,))
    ctx._inputs['w'] = np.zeros(1)
    ctx.input('w', step=1)


def simulation(case):
    with cotocoa.Context('sim') as ctx:
        rank = ctx.comm.Get_rank()
        {'lag': lag, 'lag-ahead': lag, 'order': order, 'tasks': tasks, 'late': late, 'undefined': undefined}[case](ctx, rank)
    if rank == 0:
        print('PASS inputs with ranks out of step', flush=True)


def model(case):
    with cotocoa.Context('model') as ctx:
        seen = {'slow': -1, 'fast': -1}
        for message in ctx.receive():
            if message.kind == 'input':
                if case == 'tasks':
                    time.sleep(1.5)
                message.reply({'order': [message.step, seen['slow'], seen['fast']], 'tasks': 1.0}.get(
                    case, message.step+np.arange(message.shape[0])/100))
            else:
                assert message.array.max() == message.step
                seen[message.port] = message.step
            message.complete()


def worker(case):
    with cotocoa.Context('worker') as ctx:
        for message in ctx.receive():
            time.sleep(0.1)
            message.complete()


if __name__ == '__main__':
    {'sim': simulation, 'model': model, 'worker': worker}[sys.argv[2]](sys.argv[1])
