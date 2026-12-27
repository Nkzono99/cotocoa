from __future__ import annotations

import ctypes as C
import operator
import traceback

from ._native import Column, Error, Grid, Metadata, Options, RowFilter, View, library

_TYPES = {"float64": 1, "float32": 2, "int32": 3, "int64": 4}
_NAMES = {code: name for name, code in _TYPES.items()}
_KINDS = ("stream", "task", "input")


def _int64(value, name):
    value = operator.index(value)
    if not -(2**63) <= value < 2**63:
        raise ValueError(f"{name} is outside int64 range")
    return value


def _check(rc, error):
    if rc < 0:
        raise RuntimeError(error.message.decode("utf-8", errors="replace"))
    return rc


def _three(values, name, ndim=None):
    if values is None:
        return (C.c_int64*3)()
    if ndim is not None and len(values) != ndim:
        raise ValueError(f"{name} must match the array's dimensions")
    return (C.c_int64*3)(*[_int64(x, name) for x in values])


def _text(field):
    return bytes(field).split(b"\0", 1)[0].decode()


class Context:
    """One program of a coupled job.

    The connections come from `cotocoa run`, from another program of the job (a
    simulation that has them in its own input), or from `config`: a YAML file or a
    dict with the same settings.
    """
    def __init__(self, name, *, config=None):
        self.name, self.config = name, config
        self._handle = C.c_void_p()
        self._active = None
        self._used = False
        self.comm = None
        self._pins = []
        self._columns, self._axes, self._inputs, self._given = {}, {}, {}, set()
        self._places = {}               # by connection: where the values of an input go

    def open(self):
        if self._used:
            raise RuntimeError("Context supports one open/close lifetime")
        plan = None
        if self.config is not None:
            from .config import load_config
            plan = load_config(self.config).text().encode()
        self._lib = library()
        from mpi4py import MPI
        error = Error()
        _check(self._lib.cotocoa_open(self.name.encode(), plan, C.byref(self._handle), C.byref(error)), error)
        self._used = True
        self.comm = MPI.Comm.f2py(self._lib.cotocoa_comm_f(self._handle))
        return self

    def _require_open(self):
        if not self._handle:
            raise RuntimeError("Context is not open")

    def __enter__(self):
        return self.open()

    def __exit__(self, exc_type, exc, tb):
        if exc_type:
            traceback.print_exception(exc_type, exc, tb)
            self._abort(f"program {self.name} failed: {exc_type.__name__}: {exc}")
        self.close()

    def _abort(self, text):
        error = Error(-2, text.encode("utf-8", errors="replace")[:511])
        self._lib.cotocoa_abort(self._handle, C.byref(error))

    def _call(self, function, *args):
        self._require_open()
        error = Error()
        return _check(getattr(self._lib, "cotocoa_"+function)(self._handle, *args, C.byref(error)), error)

    def waited(self):
        """Seconds that this process has waited for others in the calls of this context."""
        self._require_open()
        return self._lib.cotocoa_waited(self._handle)

    def ports(self):
        """The ports of this program that something is connected to."""
        return [port for port, *_ in self._incoming()]

    def _incoming(self):
        """Port, kind, buffer_slots and steps of every connection to this program."""
        self._require_open()
        found, kind, slots, steps = [], C.c_int(), C.c_int(), [C.c_int64() for _ in range(3)]
        while name := self._lib.cotocoa_incoming(self._handle, len(found), C.byref(kind), C.byref(slots), *map(C.byref, steps)):
            start, stop, every = (s.value for s in steps)
            found.append((name.decode(), _KINDS[kind.value], slots.value, range(start, stop+1, every)))
        return found

    # -- sending arrays ------------------------------------------------------------

    def _prepare(self, array, step, time, offset, global_shape=None):
        import numpy as np
        if not isinstance(array, np.ndarray) or not array.dtype.isnative or \
                array.dtype.name not in ("float64", "float32", "int32") or not 1 <= array.ndim <= 3:
            raise ValueError("needs a native int32/float32/float64 NumPy array with one to three dimensions")
        options = Options(_int64(step, "step"), time is not None, 0.0 if time is None else time,
                          _three(offset, "offset", array.ndim), _three(global_shape, "global_shape", array.ndim))
        return C.byref(self._view(array)), C.byref(options)

    @staticmethod
    def _view(array):
        rest = 3-array.ndim
        return View(array.ctypes.data, _TYPES[array.dtype.name], array.ndim,
                    (C.c_int64*3)(*array.shape, *(1,)*rest), (C.c_int64*3)(*array.strides, *(0,)*rest))

    def send(self, name, array, *, step, time=None, offset=None, global_shape=None):
        """Send this rank's array. offset and global_shape place it in a global array."""
        self._collect_pins()
        self._call("send", name.encode(), *self._prepare(array, step, time, offset, global_shape))

    def submit(self, name, array, *, step=0, time=None, offset=None, global_shape=None, borrow=False):
        if borrow:
            return self._borrow("submit_borrow", name, array, step, time, offset, global_shape)
        handle = C.c_void_p()
        self._call("submit", name.encode(), *self._prepare(array, step, time, offset, global_shape), C.byref(handle))
        return Ticket(self._lib, handle, self)

    def borrow(self, name, array, *, step=0, time=None, offset=None, global_shape=None):
        """Send without a copy; do not change the array until the ticket completes."""
        return self._borrow("borrow", name, array, step, time, offset, global_shape)

    def _borrow(self, function, name, array, step, time, offset, global_shape):
        self._collect_pins()
        handle = C.c_void_p()
        self._call(function, name.encode(), *self._prepare(array, step, time, offset, global_shape), C.byref(handle))
        self._lib.cotocoa_ticket_retain(handle)
        self._pins.append((Ticket(self._lib, C.c_void_p(handle.value)), array))
        ticket = Ticket(self._lib, handle, self)
        self._collect_pins()
        return ticket

    def _collect_pins(self):
        remaining = []
        for ticket, array in self._pins:
            if ticket.test():
                ticket.release()
            else:
                remaining.append((ticket, array))
        self._pins = remaining

    def flush(self):
        self._call("flush")
        self._collect_pins()

    # -- publishing ----------------------------------------------------------------

    def define(self, port, global_shape, *, offset=None, shape=None, dtype="float64", axes=(), units="", time_unit=""):
        """Offer a grid. offset and shape give the part this rank owns (default: all of it)."""
        if dtype not in ("float64", "float32", "int32"):
            raise ValueError("define needs float64, float32 or int32")
        grid = self._grid(global_shape, offset, shape, dtype, axes, units, time_unit)
        self._call("define_grid", port.encode(), C.byref(grid))
        self._axes[port] = grid.ndim

    @staticmethod
    def _grid(global_shape, offset, shape, dtype, axes, units, time_unit):
        ndim = len(global_shape)
        if not 1 <= ndim <= 3 or len(axes) not in (0, ndim):
            raise ValueError("needs one to three axes")
        grid = Grid(_TYPES[dtype], ndim, _three(global_shape, "global_shape"), _three(offset, "offset", ndim),
                    _three(global_shape if shape is None else shape, "shape", ndim))
        for d, axis in enumerate(axes):
            grid.axes[d].value = axis.encode()
        grid.units, grid.time_unit = units.encode(), time_unit.encode()
        return grid

    def define_rows(self, port, columns, *, id=None, time_unit=""):
        """Offer a table with any number of rows per rank; id names the integer column that identifies a row."""
        columns = tuple(columns)
        names = (C.c_char_p*len(columns))(*[c.encode() for c in columns])
        self._call("define_rows", port.encode(), len(columns), names, -1 if id is None else columns.index(id),
                   time_unit.encode())
        self._columns[port] = columns

    def wants(self, port, step):
        """Whether a connection takes this port at this step; saves computing it otherwise."""
        wanted = C.c_int()
        self._call("wants", port.encode(), _int64(step, "step"), C.byref(wanted))
        return bool(wanted.value)

    def needed(self, port):
        """(offset, shape) of the box this rank must have for publish, or None."""
        offset, count = (C.c_int64*3)(), (C.c_int64*3)()
        self._call("needed", port.encode(), offset, count)
        ndim = self._axes[port]
        return (tuple(offset)[:ndim], tuple(count)[:ndim]) if count[0] else None

    def publish(self, port, array, *, step, time=None, offset=None):
        """offset is the grid point of array[0, 0, ...]."""
        self._call("publish", port.encode(), *self._prepare(array, step, time, offset))

    def publish_rows(self, port, columns, *, step, time=None):
        """columns maps each defined name to a one-dimensional array of equal length."""
        import numpy as np
        names = self._columns[port]
        arrays = [np.asarray(columns[name]) for name in names]
        if any(a.ndim != 1 or a.shape != arrays[0].shape or a.dtype.name not in _TYPES or not a.dtype.isnative for a in arrays):
            raise ValueError("columns must be one-dimensional float64/float32/int32/int64 arrays of equal length")
        native = (Column*len(names))(*[Column(a.ctypes.data, _TYPES[a.dtype.name], a.strides[0], 1.0) for a in arrays])
        step = _int64(step, "step")
        self._call("rows_begin", port.encode(), step, native, 0, C.cast(None, C.POINTER(RowFilter)), 1)
        self._call("rows_scan", port.encode(), 0, 0, len(arrays[0]))
        self._call("publish_rows", port.encode(), C.byref(Options(step, time is not None, 0.0 if time is None else time)))

    # -- values from another program -------------------------------------------------

    def define_input(self, port, global_shape, *, offset=None, shape=None, dtype="float64", axes=(), units="", time_unit=""):
        """Take an array that another program may give. offset and shape: the part this rank needs (default: all of it)."""
        import numpy as np
        if dtype not in ("float64", "float32"):
            raise ValueError("define_input needs float64 or float32")
        grid = self._grid(global_shape, offset, shape, dtype, axes, units, time_unit)
        self._call("define_input", port.encode(), C.byref(grid))
        self._inputs[port] = np.zeros(tuple(grid.count)[:grid.ndim], dtype, order="F")

    def input_range(self, port):
        """(offset, shape) of the box of the whole grid that another program gives, or None if no program gives this input."""
        offset, count = (C.c_int64*3)(), (C.c_int64*3)()
        self._call("input_range", port.encode(), offset, count)
        ndim = self._inputs[port].ndim
        return (tuple(offset)[:ndim], tuple(count)[:ndim]) if count[0] else None

    def input(self, port, *, step, time=None, time_step=0.0):
        """The part of this rank of the value that holds at this step, or None if no program gives it.
        Points that the connection does not select are 0. The array is read-only, and the next call for the port changes it."""
        if port not in self._inputs:
            raise ValueError(f"input {port}: call define_input for it first")
        values, given = self._inputs[port], C.c_int()
        options = Options(_int64(step, "step"), time is not None, 0.0 if time is None else time)
        self._call("input", port.encode(), C.byref(options), time_step, C.byref(self._view(values)), C.byref(given))
        if given.value:
            self._given.add(port)
        if port not in self._given:
            return None
        values = values.view()
        values.flags.writeable = False
        return values

    def reply(self, message, values):
        """Answer a message of the kind "input", which another process of the program may have received.
        values: an array of message.shape, or one that repeats along axes of length 1."""
        import numpy as np
        if message._question is None:
            raise RuntimeError(f"{message.port} is no input: there is nothing to reply to")
        array, where = np.asarray(values), f"the value for {message.port} at step {message.step}"
        if array.dtype.kind not in "fiub":
            raise TypeError(f"{where} must be numbers, not {values!r:.80}")
        array = array.astype(message.dtype, copy=False)
        if array.size == 1 and message.shape == (1,)*len(message.shape):
            array = array.reshape(message.shape)
        if array.ndim != len(message.shape) or any(n not in (1, m) for n, m in zip(array.shape, message.shape)):
            raise ValueError(f"{where} needs the shape {message.shape}, not {array.shape}")
        if not np.isfinite(array).all():
            raise ValueError(f"{where} is not finite")
        array = np.broadcast_to(array, message.shape)
        self._call("answer", message._question, C.byref(self._view(array)))

    # -- receiving -----------------------------------------------------------------

    def receive(self, name=None):
        return self._receive("receive", name)

    def tasks(self, operation=None):
        return self._receive("next_task", operation)

    def _receive(self, function, name):
        self._require_open()
        while True:
            handle = C.c_void_p()
            if self._call(function, name.encode() if name is not None else None, C.byref(handle)) == 1:
                return
            try:
                message = Message(self, handle)
            except BaseException as exc:
                self._abort(f"cannot construct received message: {exc}")
            self._active = message
            yield message

    def close(self):
        self._call("close")
        self._handle = C.c_void_p()
        self.comm = None
        self._collect_pins()


class _Storage:
    """The memory of a received message. Arrays keep it alive, also after Context.close."""
    def __init__(self, lib, handle, view, completed):
        self._lib, self._handle, self.completed = lib, handle, completed
        shape = tuple(view.shape)[:view.ndim]
        self.__array_interface__ = {
            "version": 3, "data": (view.data or 0, True), "shape": shape,
            "strides": tuple(view.strides)[:view.ndim], "typestr": {1: "<f8", 2: "<f4", 3: "<i4"}[view.dtype]}

    def __del__(self):
        # Only frees local memory. An uncompleted message still belongs to the transport.
        if self.completed:
            self._lib.cotocoa_message_release(self._handle)


class Message:
    """What one receive returned; array is read-only and may be kept."""
    def __init__(self, context, handle, completed=False):
        import numpy as np
        self._context, self._handle, lib = context, handle, context._lib
        meta, view, error = Metadata(), View(), Error()
        _check(lib.cotocoa_message_metadata(handle, C.byref(meta), C.byref(error)), error)
        _check(lib.cotocoa_message_view(handle, C.byref(view), C.byref(error)), error)
        self._storage = _Storage(lib, handle, view, completed)
        self.step, self.sequence, self.source_rank = meta.step, meta.sequence, meta.source_rank
        self.time = meta.time if meta.has_time else None
        self.shape = tuple(meta.shape)[:meta.ndim]
        self.global_shape, self.offset = tuple(meta.global_shape)[:meta.ndim], tuple(meta.offset)[:meta.ndim]
        if not any(self.global_shape):
            self.global_shape = None
        self.axes = tuple(_text(axis) for axis in meta.axes[:meta.ndim])
        self.units, self.time_unit = meta.units.decode(), meta.time_unit.decode()
        self.kind = _KINDS[meta.kind]
        self.name, self.port, self.source = meta.name.decode(), meta.port.decode(), meta.source.decode()
        self.source_port, self.source_count = meta.source_port.decode(), meta.source_count
        self.reduce = meta.reduce.decode() or None
        self.delivery = 'latest' if meta.delivery else 'all'
        self.form = ('array', 'grid', 'rows')[meta.form]
        self.grid_shape = tuple(meta.grid_shape)[:meta.grid_ndim]
        self.grid_axes = tuple(_text(axis) for axis in meta.grid_axes[:meta.grid_ndim])
        self.columns = tuple(lib.cotocoa_message_column(handle, i).decode() for i in range(meta.column_count))
        self.dtype = np.dtype(_NAMES[meta.dtype])
        size = C.c_size_t()
        question = lib.cotocoa_message_question(handle, C.byref(size))
        self._question = C.string_at(question, size.value) if question else None
        self.array = None
        if not question:
            self.array = np.asarray(self._storage) if 0 not in self.shape else np.empty(self.shape, self.dtype, order="F")
        self._ids = (-1, None)
        if self.columns:
            which = C.c_int()
            ids = lib.cotocoa_message_ids(handle, C.byref(which))
            self._ids = which.value, np.ctypeslib.as_array(ids, (self.shape[0],)) if which.value >= 0 and self.shape[0] else np.empty(0, np.int64)
        self.coordinates = {}
        """Where on the producer's grid the frame was taken, or where the value of an input goes: positions in grid points per axis."""
        if question and self.name in context._places:
            self.coordinates = dict(context._places[self.name])
            return
        for axis, name in enumerate(self.grid_axes):
            count = C.c_int64()
            _check(lib.cotocoa_message_positions(handle, axis, 0, None, C.byref(count), C.byref(error)), error)
            if count.value:
                values = np.empty(count.value)
                _check(lib.cotocoa_message_positions(handle, axis, count.value, values.ctypes.data_as(C.POINTER(C.c_double)),
                                                     C.byref(count), C.byref(error)), error)
                self.coordinates[name] = values
                values.flags.writeable = not question
        if question:
            context._places[self.name] = dict(self.coordinates)

    def column(self, name):
        """One column of a frame of rows; the ids of the rows come as int64, which array can only hold rounded."""
        index, (which, ids) = self.columns.index(name), self._ids
        return ids.copy() if index == which else self.array[:, index]

    def __getstate__(self):
        """Another process gets the data; completing the message stays here."""
        which, ids = self._ids
        return dict(self.__dict__, _context=None, _handle=None, _storage=None, _ids=(which, None if ids is None else ids.copy()))

    def __setstate__(self, state):
        self.__dict__.update(state)
        if self.array is not None:
            self.array.flags.writeable = False      # as where it came from

    def __enter__(self):
        if not self._handle:
            raise RuntimeError("message already completed")
        return self

    def __exit__(self, exc_type, exc, tb):
        if exc_type:
            traceback.print_exception(exc_type, exc, tb)
            self._context._abort(f"processing step {self.step} of {self.port} failed: {exc_type.__name__}: {exc}")
        self.complete()

    def reply(self, values):
        """Give the value that a message of the kind "input" asks for."""
        if self._context is None:
            raise RuntimeError("reply needs the Context that received the message")
        self._context.reply(self, values)

    def complete(self):
        if not self._handle:
            raise RuntimeError("message already completed")
        error = Error()
        _check(self._context._lib.cotocoa_complete(self._handle, C.byref(error)), error)
        self._handle, self._storage.completed = C.c_void_p(), True
        self._context._active = None


class Ticket:
    """Completion handle; releasing it never cancels the requested work."""
    def __init__(self, lib, handle, owner=None):
        self._lib, self._handle = lib, handle
        self._owner = owner

    def test(self):
        if not self._handle:
            raise RuntimeError('ticket was released')
        done, error = C.c_int(), Error()
        _check(self._lib.cotocoa_ticket_test(self._handle, C.byref(done), C.byref(error)), error)
        if self._owner is not None:
            self._owner._collect_pins()
        return bool(done.value)

    def wait(self):
        if not self._handle:
            raise RuntimeError('ticket was released')
        error = Error()
        _check(self._lib.cotocoa_ticket_wait(self._handle, C.byref(error)), error)
        if self._owner is not None:
            self._owner._collect_pins()

    def release(self):
        if self._handle:
            self._lib.cotocoa_ticket_release(self._handle)
            self._handle = C.c_void_p()
        self._owner = None

    def __copy__(self):
        if not self._handle:
            raise RuntimeError('ticket was released')
        self._lib.cotocoa_ticket_retain(self._handle)
        return Ticket(self._lib, C.c_void_p(self._handle.value), self._owner)

    def __deepcopy__(self, memo):
        return self.__copy__()

    def __del__(self):
        # Native ticket release only frees local memory, with no MPI operation.
        self.release()


class Frame(Message):
    """An assembled frame; nothing has to be acknowledged."""
    def __init__(self, assembler, handle):
        super().__init__(assembler, handle, completed=True)
        self._context = None
        self._handle = C.c_void_p()

    def complete(self):
        raise RuntimeError('assembled frames need no complete(); complete each input message')

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        return False


class Assembler:
    """Bounded local assembly of one all-delivery stream connection."""
    def __init__(self, *, max_pending_steps=2, max_frame_bytes=256*1024*1024):
        self._lib = library()
        self._handle = C.c_void_p()
        steps = operator.index(max_pending_steps)
        limit = operator.index(max_frame_bytes)
        if not 1 <= steps <= 1024 or not 1 <= limit < 2**64:
            raise ValueError('invalid pending step/frame byte limits')
        error = Error()
        _check(self._lib.cotocoa_assembler_create(steps, limit, C.byref(self._handle), C.byref(error)), error)

    def push(self, message):
        if not self._handle or not message._handle:
            raise RuntimeError('assembler and input message must be open')
        handle, error = C.c_void_p(), Error()
        _check(self._lib.cotocoa_assembler_push(self._handle, message._handle, C.byref(handle), C.byref(error)), error)
        return Frame(self, handle) if handle else None

    def finish(self):
        if not self._handle:
            raise RuntimeError('assembler is closed')
        error = Error()
        _check(self._lib.cotocoa_assembler_finish(self._handle, C.byref(error)), error)

    def close(self):
        if self._handle:
            self._lib.cotocoa_assembler_release(self._handle)
            self._handle = C.c_void_p()

    def __enter__(self):
        return self

    def __exit__(self, exc_type, exc, tb):
        try:
            if exc_type is None:
                self.finish()
        finally:
            self.close()

    def __del__(self):
        # Only local memory: safe after MPI shutdown.
        if getattr(self, '_handle', None):
            self.close()
