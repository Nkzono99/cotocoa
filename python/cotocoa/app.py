"""A receiving program that is written as if it were one process.

Rank 0 receives the frames and hands each of them to the process that works on it. A
function has no memory, so frames go to whichever process is free. An object of a class
has one, so it stays in one process and sees its frames in the order of the steps.
"""
from __future__ import annotations

import inspect
import sys

from .runtime import Context

_WORK, _DONE, _FINISHED = 1, 2, 3


def _sources(sources, where):
    if not sources or not (all(isinstance(s, str) and s for s in sources) or (len(sources) == 1 and callable(sources[0]))):
        raise TypeError(f"{where} needs the names of ports, or one function that was registered with each")
    return sources


def on(*sources):
    """Mark a method of a registered class: on("ex", "ez") is called with the frames of one step
    when all of them have come, and on(function) with the step and what the function returned."""
    def mark(method):
        method._cotocoa_on = [_sources(sources, "on"), *getattr(method, "_cotocoa_on", [])]
        return method
    return mark


class _Join:
    """Frames of several ports that belong to the same step."""
    def __init__(self, ports):
        self.ports, self.steps = ports, {}

    def add(self, message):
        """All frames of the step of this one, once they are there."""
        if len(self.ports) == 1:
            return [message]
        port, step = message.port, message.step
        # A port sends its steps in order: what it has not sent for an earlier step will not come.
        self.steps = {s: f for s, f in self.steps.items() if s >= step or port in f}
        frames = self.steps.setdefault(step, {})
        if port in frames:
            raise RuntimeError(f"port {port} got step {step} twice; frames of several ports can only be joined if each has one per step")
        frames[port] = message
        if len(frames) < len(self.ports):
            return None
        del self.steps[step]
        return [frames[p] for p in self.ports]


class _Results:
    """What a function returned, in the order of its frames, for one method."""
    def __init__(self, method):
        self.method, self.taken, self.early = method, 0, {}

    def add(self, number, step, value):
        """How many results the method got now."""
        before = self.taken
        self.early[number] = step, value
        while self.taken in self.early:
            self.method(*self.early.pop(self.taken))
            self.taken += 1
        return self.taken-before


class App:
    """The handlers of a receiving program.

    `frame`, if given, turns every message into what the handlers get. `queue` is the number
    of frames that may wait for each process before the simulation has to wait.
    """
    def __init__(self, name, *, config=None, frame=None, queue=2):
        self.name, self._context = name, Context(name, config=config)
        self._frame, self._queue = frame or (lambda message: message), queue
        self._functions, self._classes = {}, []
        if queue < 1:
            raise ValueError("queue must be at least 1")

    on = staticmethod(on)

    def each(self, *ports):
        """Register a function that needs nothing but one frame, or one of each port for the same step.
        Several processes call it at the same time."""
        if not all(isinstance(p, str) for p in _sources(ports, "each")):
            raise TypeError("each needs the names of ports")

        def register(function):
            if function in self._functions:
                raise ValueError(f"{function.__name__} is registered twice")
            self._functions[function] = ports
            return function
        return register

    def register(self, cls, *args, **kwargs):
        """Register a class. One process makes the object with these arguments and keeps it until the end."""
        self._classes.append((cls, args, kwargs, self._methods(cls)))
        return cls

    def _methods(self, cls):
        found = []
        for name, method in inspect.getmembers(cls, callable):
            for sources in getattr(method, "_cotocoa_on", ()):
                if callable(sources[0]) and sources[0] not in self._functions:
                    raise ValueError(f"{cls.__name__}.{name} waits for {sources[0].__name__}, which is not registered with each")
                found.append((name, sources))
        if not found:
            raise ValueError(f"{cls.__name__} has no method marked with on")
        return found

    def _check(self, connected):
        handled = {port for ports in self._functions.values() for port in ports}
        handled |= {s for *_, methods in self._classes for _, sources in methods for s in sources if isinstance(s, str)}
        for ports, text in ((handled-set(connected), "nothing is connected to"), (set(connected)-handled, "no function or method takes")):
            if ports:
                raise RuntimeError(f"program {self.name}: {text} {', '.join(sorted(ports))}")

    def run(self):
        """Handle everything that comes. Returns on one process only, with what `finish` of each
        registered object returned; the other processes end here."""
        with self._context as context:
            self._check(context.ports())
            context._call("receive_alone")
            rank = context.comm.Get_rank()
            results = _Master(self, context).run() if rank == 0 else _Worker(self, context.comm).run()
        if rank:
            sys.exit()
        return results


class _Process:
    """The objects of one process, and how it calls handlers."""
    def __init__(self, app, rank, ranks, send):
        self.app, self.rank, self.send = app, rank, send
        self.functions = list(app._functions)
        workers = range(1, ranks) if ranks > 1 else [0]
        self.homes = [workers[k % len(workers)] for k in range(len(app._classes))]
        self.objects, self.results, self.readers = {}, {}, {f: [] for f in range(len(self.functions))}
        for k, (cls, args, kwargs, methods) in enumerate(app._classes):
            if self.homes[k] == rank:
                self.objects[k] = cls(*args, **kwargs)
            for m, (name, sources) in enumerate(methods):
                if isinstance(sources[0], str):
                    continue
                f = self.functions.index(sources[0])
                self.readers[f].append((self.homes[k], (k, m)))
                if k in self.objects:
                    self.results[k, m] = f, _Results(getattr(self.objects[k], name))

    def call(self, target, number, step, messages):
        """target: (function,) or (object, method)."""
        frames = [self.app._frame(m) for m in messages]
        if len(target) == 2:
            k, m = target
            getattr(self.objects[k], self.app._classes[k][3][m][0])(*frames)
            return
        value = self.functions[target[0]](*frames)
        for home, reader in self.readers[target[0]]:
            if home == self.rank:
                self.take(reader, number, step, value)
            else:
                self.send(("result", reader, number, step, value), home, _WORK)

    def take(self, reader, *result):
        for _ in range(self.results[reader][1].add(*result)):
            if self.rank:
                self.send("result", 0, _DONE)

    def finish(self):
        return {k: o.finish() if hasattr(o, "finish") else None for k, o in self.objects.items()}


class _Mail:
    """Objects to other processes; nobody waits for anybody who also sends."""
    def __init__(self, comm):
        from mpi4py import MPI
        from mpi4py.util import pkl5
        self.any, self.comm, self.status, self.sent = MPI.ANY_SOURCE, pkl5.Intracomm(comm), MPI.Status(), []

    def send(self, thing, rank, tag):
        self.sent = [r for r in self.sent if not r.test()[0]]
        self.sent.append(self.comm.isend(thing, rank, tag))

    def receive(self, source, tag):
        return self.comm.recv(source=source, tag=tag, status=self.status)

    def settle(self):
        for request in self.sent:
            request.wait()


class _Worker:
    def __init__(self, app, comm):
        self.mail = _Mail(comm)
        self.process = _Process(app, comm.Get_rank(), comm.Get_size(), self.mail.send)

    def run(self):
        process, mail, counts = self.process, self.mail, None
        # Results may still be on their way from other processes when rank 0 has nothing more.
        while counts is None or any(r.taken < counts[f] for f, r in process.results.values()):
            kind, *content = mail.receive(mail.any, _WORK)
            if kind == "calls":
                for call in content[0]:
                    process.call(*call)
                del content
                mail.send("calls", 0, _DONE)
            elif kind == "result":
                process.take(*content)
                del content
            else:
                counts, = content
        mail.send(process.finish(), 0, _FINISHED)
        mail.settle()


class _Master:
    def __init__(self, app, context):
        self.app, self.context = app, context
        self.ranks = context.comm.Get_size()
        self.process = _Process(app, 0, self.ranks, None)
        self.mail = _Mail(context.comm) if self.ranks > 1 else None
        self.waiting = [0]*self.ranks       # packages that a process has not finished
        self.results = [0]*self.ranks       # results of functions that the objects of a process still have to get
        self.counts = [0]*len(app._functions)
        self.targets = [((f,), _Join(ports)) for f, ports in enumerate(app._functions.values())]
        self.targets += [((k, m), _Join(sources)) for k, (_, _, _, methods) in enumerate(app._classes)
                         for m, (_, sources) in enumerate(methods) if isinstance(sources[0], str)]

    def calls(self, message):
        """(target, number, step, messages) for every handler that can go on with this frame."""
        for target, join in self.targets:
            messages = join.add(message) if message.port in join.ports else None
            if messages:
                number = None
                if len(target) == 1:
                    number = self.counts[target[0]]
                    self.counts[target[0]] += 1
                yield target, number, message.step, messages

    def take_done(self):
        """Wait until some process has finished a package or a result."""
        done = self.mail.receive(self.mail.any, _DONE)
        (self.waiting if done == "calls" else self.results)[self.mail.status.Get_source()] -= 1

    def give(self, message):
        packages = {}       # one for each process, so that it gets a frame once
        while self.mail.comm.Iprobe(self.mail.any, _DONE):
            self.take_done()
        for call in self.calls(message):
            if len(call[0]) == 2:
                rank = self.process.homes[call[0][0]]
            else:
                while min(self.waiting[1:]) >= self.app._queue:
                    self.take_done()
                rank = min(range(1, self.ranks), key=lambda r: (self.waiting[r]+(r in packages), r in self.process.homes, r))
            packages.setdefault(rank, []).append(call)
        for rank, calls in packages.items():
            readers = [home for target, *_ in calls if len(target) == 1 for home, _ in self.process.readers[target[0]]]
            while self.waiting[rank] >= self.app._queue or any(self.results[r] >= self.app._queue*self.ranks for r in readers):
                self.take_done()
            for r in readers:
                self.results[r] += 1
            self.mail.send(("calls", calls), rank, _WORK)
            self.waiting[rank] += 1

    def run(self):
        for message in self.context.receive():
            if self.mail:
                self.give(message)
            else:
                for call in self.calls(message):
                    self.process.call(*call)
            message.complete()
        if not self.mail:
            finished = self.process.finish()
        else:
            for rank in range(1, self.ranks):
                self.mail.send(("end", self.counts), rank, _WORK)
            finished = {}
            for rank in range(1, self.ranks):
                finished.update(self.mail.receive(rank, _FINISHED))
            while any(self.waiting) or any(self.results):
                self.take_done()
            self.mail.settle()
        return [finished[k] for k in range(len(self.app._classes))]
