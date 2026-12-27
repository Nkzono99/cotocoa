"""Regenerate the checked-in type/rank overloads; not required for building."""
from pathlib import Path

TYPES = (("real64", "real(c_double)", 1), ("real32", "real(c_float)", 2), ("int32", "integer(c_int32_t)", 3))
OPTIONAL = """    real(c_double), optional, intent(in) :: time
    integer(c_int64_t), optional, intent(in) :: offset(:)
"""


def view(suffix, declaration, dtype, rank):
    """Describe an array where it is, also a section with strides: no temporary copy."""
    dims = ', '.join(':'*rank)
    first = ', '.join('1'*rank)
    strides = ''
    for dim in range(rank):
        neighbour = ['1']*rank
        neighbour[dim] = '2'
        strides += f"""      if (size(array, {dim+1}) > 1) view%strides({dim+1}) = &
        distance(c_loc(array({', '.join(neighbour)})), view%data)
"""
    return f"""
  function view_{suffix}_{rank}(array) result(view)
    {declaration}, target, intent(in) :: array({dims})
    type(c_view) :: view
    view = c_view(c_null_ptr, {dtype}, {rank}, 1_c_int64_t, 0_c_int64_t)
    view%shape(:{rank}) = shape(array, kind=c_int64_t)
    if (size(array) > 0) then
      view%data = c_loc(array({first}))
{strides}    end if
  end function
"""


def send(suffix, declaration, rank):
    dims = ', '.join(':'*rank)
    return f"""
  subroutine send_{suffix}_{rank}(self, name, array, step, time, offset, global_shape, status)
    class(ctca_context), intent(inout) :: self
    character(len=*), intent(in) :: name
    {declaration}, target, intent(in) :: array({dims})
    integer(c_int64_t), intent(in) :: step
{OPTIONAL}    integer(c_int64_t), optional, intent(in) :: global_shape(:)
    type(ctca_status), optional, intent(out) :: status
    type(c_error) :: error
    call report(c_send(self%handle, trim(name)//c_null_char, view_{suffix}_{rank}(array), &
                       options_of(step, time, offset, global_shape), error), error, self%handle, status)
  end subroutine
"""


def ticketed(operation, suffix, declaration, rank):
    dims = ', '.join(':'*rank)
    asynchronous = '' if operation == 'submit' else ', asynchronous'
    return f"""
  subroutine {operation}_{suffix}_{rank}(self, name, array, ticket, step, time, offset, global_shape, status)
    class(ctca_context), intent(inout) :: self
    character(len=*), intent(in) :: name
    {declaration}, target{asynchronous}, intent(in) :: array({dims})
    type(ctca_ticket), intent(inout) :: ticket
    integer(c_int64_t), optional, intent(in) :: step
{OPTIONAL}    integer(c_int64_t), optional, intent(in) :: global_shape(:)
    type(ctca_status), optional, intent(out) :: status
    type(c_error) :: error
    call ticket%release()
    call report(c_{operation}(self%handle, trim(name)//c_null_char, view_{suffix}_{rank}(array), &
                       options_of(step, time, offset, global_shape), ticket%handle, error), error, self%handle, status)
  end subroutine
"""


def publish(suffix, declaration, rank):
    dims = ', '.join(':'*rank)
    return f"""
  subroutine publish_{suffix}_{rank}(self, name, array, step, time, offset, status)
    class(ctca_context), intent(inout) :: self
    character(len=*), intent(in) :: name
    {declaration}, target, intent(in) :: array({dims})
    integer(c_int64_t), intent(in) :: step
{OPTIONAL}    type(ctca_status), optional, intent(out) :: status
    type(c_error) :: error
    call report(c_publish(self%handle, trim(name)//c_null_char, view_{suffix}_{rank}(array), &
                          options_of(step, time, offset), error), error, self%handle, status)
  end subroutine
"""


def values(suffix, declaration, rank):
    """What a program takes from another one, and gives to it."""
    dims = ', '.join(':'*rank)
    return f"""
  !> The value that holds at this step, for the part of this rank. given: it differs from that of the last call.
  !> time_step: the time between two steps, if values are asked for in advance.
  subroutine input_{suffix}_{rank}(self, name, values, given, step, time, time_step, status)
    class(ctca_context), intent(inout) :: self
    character(len=*), intent(in) :: name
    {declaration}, contiguous, target, intent(inout) :: values({dims})
    logical, intent(out) :: given
    integer(c_int64_t), intent(in) :: step
    real(c_double), optional, intent(in) :: time, time_step
    type(ctca_status), optional, intent(out) :: status
    call take_input(self, name, view_{suffix}_{rank}(values), given, step, time, time_step, status)
  end subroutine

  !> Answer a message that asks for a value.
  subroutine reply_{suffix}_{rank}(self, values, status)
    class(ctca_message), intent(in) :: self
    {declaration}, target, intent(in) :: values({dims})
    type(ctca_status), optional, intent(out) :: status
    type(c_error) :: error
    call report(c_reply(self%handle, view_{suffix}_{rank}(values), error), error, c_null_ptr, status)
  end subroutine
"""


def copy(suffix, declaration, dtype, rank):
    dims = ', '.join(':'*rank)
    return f"""
  subroutine copy_{suffix}_{rank}(self, array, status)
    class(ctca_message), intent(in) :: self
    {declaration}, allocatable, intent(out) :: array({dims})
    type(ctca_status), optional, intent(out) :: status
    type(c_error) :: error
    type(c_view) :: view
    {declaration}, pointer :: source({dims})
    integer(c_int) :: rc
    rc = c_get_view(self%handle, view, error)
    if (rc == 0) then
      if (.not. c_associated(view%data)) then
        call local_error(error, 'copy_to: the message asks for a value and has no data')
        rc = error%code
      else if (view%ndim /= {rank} .or. view%dtype /= {dtype}) then
        call local_error(error, 'copy_to: destination type or rank differs from the message')
        rc = error%code
      else
        call c_f_pointer(view%data, source, int(view%shape(:{rank})))
        array = source
      end if
    end if
    call report(rc, error, c_null_ptr, status)
  end subroutine
"""


def column(suffix, declaration, dtype):
    return f"""
  function column_{suffix}(array, scale) result(column)
    {declaration}, target, intent(in) :: array(:)
    real(c_double), optional, intent(in) :: scale
    type(ctca_column) :: column
    column = ctca_column(c_null_ptr, {dtype}, 0_c_int64_t, 1.0_c_double)
    if (present(scale)) column%scale = scale
    if (size(array) > 0) column%data = c_loc(array(1))
    if (size(array) > 1) column%stride = distance(c_loc(array(2)), column%data)
  end function
"""


def generate():
    parts = ["! Generated by scripts/generate_fortran_arrays.py; edit the generator.\n"]
    for suffix, declaration, dtype in TYPES:
        for rank in (1, 2, 3):
            parts.append(view(suffix, declaration, dtype, rank))
            parts.append(send(suffix, declaration, rank))
            for operation in ('submit', 'borrow', 'submit_borrow'):
                parts.append(ticketed(operation, suffix, declaration, rank))
            parts.append(publish(suffix, declaration, rank))
            parts.append(copy(suffix, declaration, dtype, rank))
            if suffix != 'int32':
                parts.append(values(suffix, declaration, rank))
    for suffix, declaration, dtype in (*TYPES, ("int64", "integer(c_int64_t)", 4)):
        parts.append(column(suffix, declaration, dtype))
    return ''.join(parts)


if __name__ == '__main__':
    (Path(__file__).resolve().parents[1]/'src/cotocoa_arrays.inc').write_text(generate())
