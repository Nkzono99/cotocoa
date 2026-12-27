"""The shared C ABI. Library discovery is deferred until Context.open."""
import ctypes as C
from ctypes.util import find_library
from functools import lru_cache
import os
from pathlib import Path


class Error(C.Structure):
    _fields_ = [("code", C.c_int), ("message", C.c_char * 512)]


class View(C.Structure):
    _fields_ = [("data", C.c_void_p), ("dtype", C.c_int), ("ndim", C.c_int),
                ("shape", C.c_int64 * 3), ("strides", C.c_int64 * 3)]


class Options(C.Structure):
    _fields_ = [("step", C.c_int64), ("has_time", C.c_int), ("time", C.c_double),
                ("offset", C.c_int64 * 3), ("global_shape", C.c_int64 * 3)]


class Metadata(C.Structure):
    _fields_ = [("step", C.c_int64), ("sequence", C.c_int64),
                ("source_rank", C.c_int), ("has_time", C.c_int), ("time", C.c_double),
                ("shape", C.c_int64 * 3), ("global_shape", C.c_int64 * 3),
                ("offset", C.c_int64 * 3), ("axes", (C.c_char * 64) * 3),
                ("units", C.c_char * 64), ("time_unit", C.c_char * 64),
                ("dtype", C.c_int), ("ndim", C.c_int),
                ("kind", C.c_int), ("connection_id", C.c_int), ("source_count", C.c_int),
                ("name", C.c_char * 64), ("port", C.c_char * 64), ("source", C.c_char * 64),
                ("delivery", C.c_int), ("form", C.c_int), ("grid_ndim", C.c_int),
                ("column_count", C.c_int), ("grid_shape", C.c_int64 * 3),
                ("grid_axes", (C.c_char * 64) * 3),
                ("source_port", C.c_char * 64), ("reduce", C.c_char * 64)]


class Grid(C.Structure):
    _fields_ = [("dtype", C.c_int), ("ndim", C.c_int), ("shape", C.c_int64 * 3),
                ("offset", C.c_int64 * 3), ("count", C.c_int64 * 3), ("axes", (C.c_char * 64) * 3),
                ("units", C.c_char * 64), ("time_unit", C.c_char * 64)]


class Column(C.Structure):
    _fields_ = [("data", C.c_void_p), ("dtype", C.c_int), ("stride", C.c_int64), ("scale", C.c_double)]


class RowFilter(C.Structure):
    _fields_ = [("column", Column), ("low", C.c_double), ("high", C.c_double)]


@lru_cache(maxsize=1)
def library():
    override = os.environ.get("COTOCOA_LIBRARY")
    here = Path(__file__).resolve()
    candidates = [override] if override else [
        str(here.with_name("libcotocoa.so")),  # built by pip
        str(here.parents[2] / "build" / "libcotocoa.so"),  # built in the repository
        find_library("cotocoa"),
    ]
    failures = []
    for path in filter(None, candidates):
        try:
            lib = C.CDLL(path)
            break
        except OSError as exc:
            failures.append(str(exc))
    else:
        raise RuntimeError("cannot load libcotocoa; install cotocoa with pip, build it with CMake or set COTOCOA_LIBRARY: " + "; ".join(failures))
    ptr, err, text = C.c_void_p, C.POINTER(Error), C.c_char_p
    out, view, options, longs = C.POINTER(ptr), C.POINTER(View), C.POINTER(Options), C.POINTER(C.c_int64)
    send = ([ptr, text, view, options, err], C.c_int)
    ticket = ([ptr, text, view, options, out, err], C.c_int)
    signatures = {
        "open": ([text, text, out, err], C.c_int),
        "close": ([ptr, err], C.c_int),
        "comm_f": ([ptr], C.c_int),
        "waited": ([ptr], C.c_double),
        "abort": ([ptr, err], None),
        "send": send, "submit": ticket, "borrow": ticket, "submit_borrow": ticket,
        "ticket_test": ([ptr, C.POINTER(C.c_int), err], C.c_int),
        "ticket_wait": ([ptr, err], C.c_int),
        "ticket_retain": ([ptr], None),
        "ticket_release": ([ptr], None),
        "flush": ([ptr, err], C.c_int),
        "define_grid": ([ptr, text, C.POINTER(Grid), err], C.c_int),
        "wants": ([ptr, text, C.c_int64, C.POINTER(C.c_int), err], C.c_int),
        "needed": ([ptr, text, longs, longs, err], C.c_int),
        "input_range": ([ptr, text, longs, longs, err], C.c_int),
        "publish": send,
        "define_rows": ([ptr, text, C.c_int, C.POINTER(text), C.c_int, text, err], C.c_int),
        "rows_begin": ([ptr, text, C.c_int64, C.POINTER(Column), C.c_int, C.POINTER(RowFilter), C.c_int, err], C.c_int),
        "rows_scan": ([ptr, text, C.c_int, C.c_int64, C.c_int64, err], C.c_int),
        "publish_rows": ([ptr, text, options, err], C.c_int),
        "receive": ([ptr, text, out, err], C.c_int),
        "incoming": ([ptr, C.c_int, *[C.POINTER(C.c_int)]*2, *[C.POINTER(C.c_int64)]*3], C.c_char_p),
        "define_input": ([ptr, text, C.POINTER(Grid), err], C.c_int),
        "input": ([ptr, text, options, C.c_double, view, C.POINTER(C.c_int), err], C.c_int),
        "message_question": ([ptr, C.POINTER(C.c_size_t)], ptr),
        "answer": ([ptr, text, view, err], C.c_int),
        "receive_alone": ([ptr, err], C.c_int),
        "next_task": ([ptr, text, out, err], C.c_int),
        "message_view": ([ptr, view, err], C.c_int),
        "message_metadata": ([ptr, C.POINTER(Metadata), err], C.c_int),
        "message_positions": ([ptr, C.c_int, C.c_int64, C.POINTER(C.c_double), longs, err], C.c_int),
        "message_column": ([ptr, C.c_int], text),
        "message_ids": ([ptr, C.POINTER(C.c_int)], C.POINTER(C.c_int64)),
        "complete": ([ptr, err], C.c_int),
        "message_release": ([ptr], None),
        "assembler_create": ([C.c_int, C.c_uint64, out, err], C.c_int),
        "assembler_push": ([ptr, ptr, out, err], C.c_int),
        "assembler_finish": ([ptr, err], C.c_int),
        "assembler_release": ([ptr], None),
    }
    for name, (args, result) in signatures.items():
        try:
            func = getattr(lib, "cotocoa_" + name)
        except AttributeError:
            raise RuntimeError(f"{path} is a libcotocoa of another version than the Python package"+
                               ("; unset COTOCOA_LIBRARY" if override else "")) from None
        func.argtypes, func.restype = args, result
    return lib
