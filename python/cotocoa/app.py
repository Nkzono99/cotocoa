"""A receiving program that is written as if it were one process.

Rank 0 receives the frames and hands each of them to the process that works on it. A
function has no memory, so frames go to whichever process is free. An object of a class
has one, so it stays in one process. Rank 0 also decides in which order the methods of an
object are called, as if a function were done at once: the order is the same with any
number of processes, whenever the functions end.
"""
from __future__ import annotations

from collections import deque
from itertools import takewhile
import pickle
import sys

from .runtime import Context

_WORK, _DONE, _FINISHED = 1, 2, 3
# Steps for which a frame waits for those of other ports. A program sends a step of all its ports before it
# goes on, but it may go on for as many steps as they have buffer_slots before it knows whether a trigger is met.
_WAIT = 20


def _name(handler):
    return getattr(handler, "__name__", type(handler).__name__)


def _sources(sources, where):
    if not sources or not (all(isinstance(s, str) and s for s in sources) or (len(sources) == 1 and callable(sources[0]))):
        raise TypeError(f"{where} needs the names of ports, or one function that was registered with each")
    if len(set(sources)) < len(sources):
        raise ValueError(f"{where} names a port twice: {', '.join(sources)}")
    return sources


def on(*sources):
    """Mark a method of a registered class: on("ex", "ez") is called with the frames of one step
    when all of them have come, and on(function) with the step and what the function returned."""
    _sources(sources, "on")

    def mark(method):
        function = getattr(method, "__func__", method)      # of a static or class method
        function._cotocoa_on = [sources, *getattr(function, "_cotocoa_on", [])]
        return method
    mark._cotocoa_unused = True
    return mark


class _Input(str):
    """The port of an input, for the handler that gives its value."""


def provide(port):
    """Mark a method of a registered class: it returns the value of an input. It gets a message without
    data, which says for which `step` and `time` the value is, and which `shape` it has."""
    if not isinstance(port, str) or not port:
        raise TypeError('provide needs the name of an input, such as provide("e0")')

    def mark(method):
        function = getattr(method, "__func__", method)
        function._cotocoa_on = [(_Input(port),), *getattr(function, "_cotocoa_on", [])]
        return method
    return mark


class _Join:
    """Frames of several ports that belong to the same step. `incoming`: port, kind, buffer_slots and steps of the connections."""
    def __init__(self, ports, incoming=()):
        self.ports, self.steps, self.last, self.source, self.given_up = ports, {}, {}, None, None
        self.wait = max(_WAIT, 2+sum(slots for port, _, slots, _ in incoming if port in ports))
        self.due = [due for p in ports if (due := [steps for port, *_, steps in incoming if port == p])]

    def add(self, message):
        """All frames of the step of this one, once they are there."""
        if len(self.ports) == 1:
            return [message]
        port, step = message.port, message.step
        if message.source != (self.source or message.source):
            raise RuntimeError(f"{' and '.join(self.ports)} come from different programs, whose steps cannot be joined")
        if step <= self.last.get(port, step-1):
            raise RuntimeError(f"port {port} got step {step} after step {self.last[port]}; frames of several ports can only be joined if each has one per step")
        self.source, self.last[port] = message.source, step
        # A port sends its steps in order: what it has not sent for an earlier step will not come.
        self.steps = {s: f for s, f in self.steps.items() if s >= step or port in f}
        while len(self.steps) > self.wait:
            self.given_up = min(self.steps)
            del self.steps[self.given_up]
        if self.given_up is not None and step <= self.given_up:
            raise RuntimeError(f"port {port} got step {step} when {self.wait} steps of {' or '.join(p for p in self.ports if p != port)} had come after it")
        if not all(any(step in steps for steps in due) for due in self.due):
            return None
        frames = self.steps.setdefault(step, {})
        frames[port] = message
        if len(frames) < len(self.ports):
            return None
        del self.steps[step]
        return [frames[p] for p in self.ports]


class App:
    """The handlers of a receiving program.

    `frame`, if given, turns every message into what the handlers get. `queue` is the number
    of frames that may wait for each process before the simulation has to wait.
    """
    def __init__(self, name, *, config=None, frame=None, queue=2):
        self.name, self._context = name, Context(name, config=config)
        self._frame, self._queue = frame or (lambda message: message), queue
        self._functions, self._classes, self._provided = {}, [], []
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
                raise ValueError(f"{_name(function)} is registered twice")
            self._functions[function] = ports
            return function
        return register

    def provide(self, port):
        """Register a function that returns the value of an input, or mark a method like `cotocoa.provide`.
        A method has seen what the simulation sent before it asked. Several processes may call a function at a time."""
        mark = provide(port)

        def register(function):
            self._provided.append(function)
            return mark(function)
        return register

    def register(self, cls, *args, **kwargs):
        """Register a class. One process makes the object with these arguments and keeps it until the end."""
        if not isinstance(cls, type):
            raise TypeError(f"register needs a class, then what its __init__ gets, not {cls!r}")
        self._classes.append((cls, args, kwargs, self._methods(cls)))
        return cls

    def _methods(self, cls):
        found = []
        for name in dict.fromkeys(name for c in reversed(cls.__mro__) for name in vars(c)):     # as they are written
            method = getattr(cls, name, None)
            if not callable(method):
                continue
            if hasattr(method, "_cotocoa_unused"):
                raise TypeError(f'{cls.__name__}.{name}: on needs parentheses with what the method takes, such as on("port")')
            # A method that replaces one of a parent class takes what that one took, unless a class between them has None there.
            replaced = takewhile(lambda m: m is not None, (vars(c)[name] for c in cls.__mro__ if name in vars(c)))
            marks = (getattr(m, "__func__", m) for m in replaced)
            for sources in next((m._cotocoa_on for m in marks if hasattr(m, "_cotocoa_on")), ()):
                if callable(sources[0]) and sources[0] not in self._functions:
                    raise ValueError(f"{cls.__name__}.{name} waits for {_name(sources[0])}, which is not registered with each")
                found.append((name, sources))
        if not found:
            raise ValueError(f"{cls.__name__} has no method marked with on or provide")
        return found

    def _take_providers(self):
        """What was marked with provide and is not a method of a registered class is a function."""
        classes = [c for cls, *_ in self._classes for c in cls.__mro__]
        methods = {id(getattr(f, "__func__", f)) for c in classes for f in vars(c).values()}
        for function in self._provided:
            owner = getattr(function, "__qualname__", "").rpartition(".")[0]
            if id(getattr(function, "__func__", function)) in methods or owner in [c.__qualname__ for c in classes]:
                continue
            if owner and not owner.endswith("<locals>"):
                raise RuntimeError(f"program {self.name}: {owner} provides a value, but is not registered")
            if function in self._functions:
                raise ValueError(f"{_name(function)} is registered twice")
            self._functions[function] = function._cotocoa_on[0]
        self._provided = []

    def _check(self, context):
        connected = set(context.ports())
        ports = [port for ports in self._functions.values() for port in ports]
        ports += [s for *_, methods in self._classes for _, sources in methods for s in sources if isinstance(s, str)]
        handled = set(ports)
        inputs = {port for port, kind, *_ in context._incoming() if kind == "input"}
        for port in ports:
            if port in connected and isinstance(port, _Input) != (port in inputs):
                raise RuntimeError(f"program {self.name}: "+(f"{port} is an input, whose value comes from a function or method marked with provide"
                                   if port in inputs else f"{port} is no input: use each or on for what the simulation sends"))
            if port in inputs and ports.count(port) > 1:
                raise RuntimeError(f"program {self.name}: several functions or methods provide {port}")
        for ports, text in ((handled-connected, "nothing is connected to"), (connected-handled, "no function or method takes")):
            if ports:
                raise RuntimeError(f"program {self.name}: {text} {', '.join(sorted(ports))}")
        # The processes refer to handlers by their number.
        known = [(_name(f), ports) for f, ports in self._functions.items()], \
            [(_name(cls), [(name, [s if isinstance(s, str) else _name(s) for s in sources]) for name, sources in methods]) for cls, _, _, methods in self._classes]
        # Arguments may differ, such as the time of the start, but not trade places.
        given = [repr(arguments) for _, *arguments, _ in self._classes]
        first, theirs = context.comm.bcast((known, given))
        if first != known or (theirs != given and sorted(theirs) == sorted(given)):
            raise RuntimeError(f"program {self.name}: its processes did not register the same functions and classes in the same order")

    def run(self):
        """Handle everything that comes. Returns on one process only, with what `finish` of each
        registered object returned; the other processes end here."""
        self._take_providers()
        with self._context as context:
            self._check(context)
            context._call("receive_alone")
            rank = context.comm.Get_rank()
            results = _Master(self, context).run() if rank == 0 else _Worker(self, context).run()
        if rank:
            sys.exit()
        return results


def _packed(value):
    """A copy that nobody changes: the function may use its array again, and a method may change what it gets."""
    return pickle.dumps(value, pickle.HIGHEST_PROTOCOL)


class _Process:
    """The objects of one process, and how it calls handlers."""
    def __init__(self, app, context, send):
        rank, ranks = context.comm.Get_rank(), context.comm.Get_size()
        self.app, self.context, self.rank, self.send = app, context, rank, send
        self.functions = list(app._functions)
        workers = range(1, ranks) if ranks > 1 else [0]
        self.homes = [workers[k % len(workers)] for k in range(len(app._classes))]
        self.readers = {f: [] for f in range(len(self.functions))}      # objects and methods that get its results
        for k, (*_, methods) in enumerate(app._classes):
            for m, (_, sources) in enumerate(methods):
                if callable(sources[0]):
                    self.readers[self.functions.index(sources[0])].append((k, m))
        self.objects = {k: cls(*args, **kwargs) for k, (cls, args, kwargs, _) in enumerate(app._classes) if self.homes[k] == rank}
        self.calls, self.results = {k: deque() for k in self.objects}, {}

    def handle(self, calls):
        """Each is (function, number, step, messages), or (object, method, function or None, number, step, messages).
        The method None marks the end of the calls that an object gets because of one frame."""
        worked = False
        for call in calls:
            if len(call) == 4:
                self.work(*call)
                worked = True
            else:
                self.calls[call[0]].append(call[1:])
                self.proceed(call[0])
        if worked:
            self.done(None)

    def work(self, f, number, step, messages):
        value = self.call(self.functions[f], messages)
        if self.readers[f]:
            value = _packed(value)
            for home in {self.homes[k] for k, _ in self.readers[f]}:
                if home == self.rank:
                    self.take(f, number, value)
                else:
                    self.send(("result", f, number, pickle.PickleBuffer(value)), home, _WORK)

    def call(self, handler, messages):
        value = handler(*map(self.app._frame, messages))
        if messages[0].kind == "input":
            self.context.reply(messages[0], value)
        return value

    def take(self, f, number, value):
        """The result of a function for the objects here."""
        self.results[f, number] = [value, sum(k in self.objects for k, _ in self.readers[f])]
        for k in {k for k, _ in self.readers[f] if k in self.objects}:
            self.proceed(k)

    def proceed(self, k):
        """Call the methods of an object up to the first one whose result is not there yet."""
        calls = self.calls[k]
        while calls:
            m, f, number, step, messages = calls[0]
            if m is None:
                calls.popleft()
                self.done(k)
                continue
            method = getattr(self.objects[k], self.app._classes[k][3][m][0])
            if f is None:
                calls.popleft()
                self.call(method, messages)
            else:
                result = self.results.get((f, number))
                if result is None:
                    return
                calls.popleft()
                result[1] -= 1
                if not result[1]:
                    del self.results[f, number]
                method(step, pickle.loads(result[0]))

    def done(self, k):
        """Tell rank 0 that what one frame meant for an object, or for the functions here (None), is done."""
        if self.rank:
            self.send(k, 0, _DONE)

    def finish(self):
        return {k: _packed(o.finish() if hasattr(o, "finish") else None) for k, o in self.objects.items()}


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
    def __init__(self, app, context):
        self.mail = _Mail(context.comm)
        self.process = _Process(app, context, self.mail.send)

    def run(self):
        process, mail, ended = self.process, self.mail, False
        # Results may still be on their way from other processes when rank 0 has nothing more.
        while not ended or any(process.calls.values()):
            kind, *content = mail.receive(mail.any, _WORK)
            if kind == "calls":
                process.handle(*content)
            elif kind == "result":
                process.take(*content)
            else:
                ended = True
            del content
        mail.send(process.finish(), 0, _FINISHED)
        mail.settle()


class _Master:
    def __init__(self, app, context):
        self.app, self.context = app, context
        self.ranks = context.comm.Get_size()
        self.mail = _Mail(context.comm) if self.ranks > 1 else None
        self.process = _Process(app, context, None)
        incoming = context._incoming()
        self.functions = [_Join(ports, incoming) for ports in app._functions.values()]
        self.methods = [(k, m, _Join(sources, incoming)) for k, (*_, methods) in enumerate(app._classes)
                        for m, (_, sources) in enumerate(methods) if isinstance(sources[0], str)]
        self.counts = [0]*len(self.functions)
        self.working = [0]*self.ranks           # frames whose functions a process has not finished
        self.waiting = [0]*len(app._classes)    # frames that an object is not done with
        # An object that gets results may have to wait for one of every process.
        gets_results = {k for readers in self.process.readers.values() for k, _ in readers}
        self.room = [app._queue*(self.ranks if k in gets_results else 1) for k in range(len(app._classes))]
        self.busy = [[k for k, home in enumerate(self.process.homes) if home == rank and k not in gets_results] for rank in range(self.ranks)]

    def calls(self, message):
        """What can go on with this frame, in the order in which every object sees it."""
        for k, m, join in self.methods:
            if message.port in join.ports and (messages := join.add(message)):
                yield k, m, None, None, message.step, messages
        for f, join in enumerate(self.functions):
            if message.port in join.ports and (messages := join.add(message)):
                number = self.counts[f]
                self.counts[f] += 1
                yield f, number, message.step, messages
                for k, m in self.process.readers[f]:
                    yield k, m, f, number, message.step, None

    def take_done(self):
        """Wait until a process or an object is done with a frame."""
        k = self.mail.receive(self.mail.any, _DONE)
        if k is None:
            self.working[self.mail.status.Get_source()] -= 1
        else:
            self.waiting[k] -= 1

    def free(self, chosen):
        """The process with the least to do, best one without objects. `chosen`: by the functions before, for the same frame."""
        load = lambda rank: self.working[rank]+chosen.count(rank)+sum(self.waiting[k] for k in self.busy[rank])
        return min(range(1, self.ranks), key=lambda rank: (load(rank), rank in self.process.homes, rank))

    def give(self, message):
        """This waits only for what was given before, so that the processes can always go on."""
        packages, chosen, objects = {}, [], set()       # one package for each process, so that it gets a frame once
        while self.mail.comm.Iprobe(self.mail.any, _DONE):
            self.take_done()
        for call in self.calls(message):
            if len(call) == 4:
                while self.working[rank := self.free(chosen)] >= self.app._queue:
                    self.take_done()
                chosen.append(rank)
            else:
                while self.waiting[call[0]] >= self.room[call[0]]:
                    self.take_done()
                objects.add(call[0])
                rank = self.process.homes[call[0]]
            packages.setdefault(rank, []).append(call)
        for k in objects:
            self.waiting[k] += 1
            packages[self.process.homes[k]].append((k, None, None, None, None, None))
        for rank in set(chosen):
            self.working[rank] += 1
        for rank, calls in packages.items():
            self.mail.send(("calls", calls), rank, _WORK)

    def run(self):
        for message in self.context.receive():
            if self.mail:
                self.give(message)
            else:
                self.process.handle(self.calls(message))
            message.complete()
        if not self.mail:
            finished = self.process.finish()
        else:
            for rank in range(1, self.ranks):
                self.mail.send(("end",), rank, _WORK)
            finished = {}
            for rank in range(1, self.ranks):
                finished.update(self.mail.receive(rank, _FINISHED))
            while any(self.working) or any(self.waiting):
                self.take_done()
            self.mail.settle()
        return [pickle.loads(finished[k]) for k in range(len(self.app._classes))]
