!> The functions and structures of cotocoa.h that the module cotocoa is made of; programs use that one.
module cotocoa_c
  use, intrinsic :: iso_c_binding
  use cotocoa_table, only: c_error
  implicit none
  public

  type, bind(c) :: c_view
    type(c_ptr) :: data
    integer(c_int) :: dtype, ndim
    integer(c_int64_t) :: shape(3), strides(3)
  end type

  type, bind(c) :: c_options
    integer(c_int64_t) :: step
    integer(c_int) :: has_time
    real(c_double) :: time
    integer(c_int64_t) :: offset(3), global_shape(3)
  end type

  type, bind(c) :: c_metadata
    integer(c_int64_t) :: step, sequence
    integer(c_int) :: source_rank, has_time
    real(c_double) :: time
    integer(c_int64_t) :: shape(3), global_shape(3), offset(3)
    character(c_char) :: axes(64, 3), units(64), time_unit(64)
    integer(c_int) :: dtype, ndim
    integer(c_int) :: kind, connection_id, source_count
    character(c_char) :: name(64), port(64), source(64)
    integer(c_int) :: delivery, form, grid_ndim, column_count
    integer(c_int64_t) :: grid_shape(3)
    character(c_char) :: grid_axes(64, 3)
    character(c_char) :: source_port(64), reduce(64)
  end type

  type, bind(c) :: c_grid
    integer(c_int) :: dtype, ndim
    integer(c_int64_t) :: shape(3), offset(3), count(3)
    character(c_char) :: axes(64, 3), units(64), time_unit(64)
  end type

  !> A column of a table that stays where the program keeps it; see ctca_column_of.
  type, bind(c) :: ctca_column
    type(c_ptr) :: data
    integer(c_int) :: dtype
    integer(c_int64_t) :: stride
    real(c_double) :: scale
  end type

  !> Rows count only where low <= value <= high.
  type, bind(c) :: ctca_row_filter
    type(ctca_column) :: column
    real(c_double) :: low, high
  end type

  interface
    function c_assembler_create(steps,bytes,handle,error) bind(c,name='cotocoa_assembler_create') result(rc)
      import
      integer(c_int), value :: steps
      integer(c_int64_t), value :: bytes
      type(c_ptr), intent(out) :: handle
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_assembler_push(handle,message,frame,error) bind(c,name='cotocoa_assembler_push') result(rc)
      import
      type(c_ptr), value :: handle,message
      type(c_ptr), intent(out) :: frame
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_assembler_finish(handle,error) bind(c,name='cotocoa_assembler_finish') result(rc)
      import
      type(c_ptr), value :: handle
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    subroutine c_assembler_release(handle) bind(c,name='cotocoa_assembler_release')
      import
      type(c_ptr), value :: handle
    end subroutine
    function c_borrow(ctx,name,view,options,ticket,error) bind(c,name='cotocoa_borrow') result(rc)
      import
      type(c_ptr), value :: ctx
      character(kind=c_char), intent(in) :: name(*)
      type(c_view), intent(in) :: view
      type(c_options), intent(in) :: options
      type(c_ptr), intent(out) :: ticket
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_submit_borrow(ctx,name,view,options,ticket,error) bind(c,name='cotocoa_submit_borrow') result(rc)
      import
      type(c_ptr), value :: ctx
      character(kind=c_char), intent(in) :: name(*)
      type(c_view), intent(in) :: view
      type(c_options), intent(in) :: options
      type(c_ptr), intent(out) :: ticket
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_submit(ctx,name,view,options,ticket,error) bind(c,name='cotocoa_submit') result(rc)
      import
      type(c_ptr), value :: ctx
      character(kind=c_char), intent(in) :: name(*)
      type(c_view), intent(in) :: view
      type(c_options), intent(in) :: options
      type(c_ptr), intent(out) :: ticket
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_ticket_test(ticket,done,error) bind(c,name='cotocoa_ticket_test') result(rc)
      import
      type(c_ptr), value :: ticket
      integer(c_int), intent(out) :: done
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_ticket_wait(ticket,error) bind(c,name='cotocoa_ticket_wait') result(rc)
      import
      type(c_ptr), value :: ticket
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    subroutine c_ticket_retain(ticket) bind(c,name='cotocoa_ticket_retain')
      import
      type(c_ptr), value :: ticket
    end subroutine
    subroutine c_ticket_release(ticket) bind(c,name='cotocoa_ticket_release')
      import
      type(c_ptr), value :: ticket
    end subroutine
    function c_next_task(ctx,name,message,error) bind(c,name='cotocoa_next_task') result(rc)
      import
      type(c_ptr), value :: ctx
      character(kind=c_char), intent(in) :: name(*)
      type(c_ptr), intent(out) :: message
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_open(name, plan, ctx, error) bind(c, name='cotocoa_open') result(rc)
      import
      character(c_char), intent(in) :: name(*)
      type(c_ptr), value :: plan
      type(c_ptr), intent(out) :: ctx
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_close(ctx, error) bind(c, name='cotocoa_close') result(rc)
      import
      type(c_ptr), value :: ctx
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_comm(ctx) bind(c, name='cotocoa_comm_f') result(comm)
      import
      type(c_ptr), value :: ctx
      integer(c_int) :: comm
    end function
    function c_waited(ctx) bind(c, name='cotocoa_waited') result(seconds)
      import
      type(c_ptr), value :: ctx
      real(c_double) :: seconds
    end function
    subroutine c_abort(ctx, error) bind(c, name='cotocoa_abort')
      import
      type(c_ptr), value :: ctx
      type(c_error), intent(in) :: error
    end subroutine
    function c_send(ctx, name, view, options, error) bind(c, name='cotocoa_send') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_view), intent(in) :: view
      type(c_options), intent(in) :: options
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_define_grid(ctx, name, grid, error) bind(c, name='cotocoa_define_grid') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_grid), intent(in) :: grid
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_define_rows(ctx, name, columns, names, id_column, time_unit, error) &
        bind(c, name='cotocoa_define_rows') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*), time_unit(*)
      integer(c_int), value :: columns, id_column
      type(c_ptr), intent(in) :: names(*)
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_define_input(ctx, name, grid, error) bind(c, name='cotocoa_define_input') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_grid), intent(in) :: grid
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_input_range(ctx, name, offset, count, error) bind(c, name='cotocoa_input_range') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      integer(c_int64_t), intent(out) :: offset(3), count(3)
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_input(ctx, name, options, time_step, values, given, error) bind(c, name='cotocoa_input') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_options), intent(in) :: options
      real(c_double), value :: time_step
      type(c_view), intent(in) :: values
      integer(c_int), intent(out) :: given
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_reply(message, values, error) bind(c, name='cotocoa_reply') result(rc)
      import
      type(c_ptr), value :: message
      type(c_view), intent(in) :: values
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_wants(ctx, name, step, wanted, error) bind(c, name='cotocoa_wants') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      integer(c_int64_t), value :: step
      integer(c_int), intent(out) :: wanted
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_needed(ctx, name, offset, count, error) bind(c, name='cotocoa_needed') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      integer(c_int64_t), intent(out) :: offset(3), count(3)
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_publish(ctx, name, view, options, error) bind(c, name='cotocoa_publish') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_view), intent(in) :: view
      type(c_options), intent(in) :: options
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_rows_needs(ctx, name, column, needed, error) bind(c, name='cotocoa_rows_needs') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      integer(c_int), value :: column
      integer(c_int), intent(out) :: needed
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_rows_begin(ctx, name, step, columns, filters, filter, lanes, error) &
        bind(c, name='cotocoa_rows_begin') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      integer(c_int64_t), value :: step
      type(ctca_column), intent(in) :: columns(*)
      integer(c_int), value :: filters, lanes
      type(ctca_row_filter), intent(in) :: filter(*)
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_rows_scan(ctx, name, lane, first, count, error) bind(c, name='cotocoa_rows_scan') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      integer(c_int), value :: lane
      integer(c_int64_t), value :: first, count
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_publish_rows(ctx, name, options, error) bind(c, name='cotocoa_publish_rows') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_options), intent(in) :: options
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_positions(message, axis, capacity, values, count, error) &
        bind(c, name='cotocoa_message_positions') result(rc)
      import
      type(c_ptr), value :: message
      integer(c_int), value :: axis
      integer(c_int64_t), value :: capacity
      type(c_ptr), value :: values
      integer(c_int64_t), intent(out) :: count
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_column(message, column) bind(c, name='cotocoa_message_column') result(name)
      import
      type(c_ptr), value :: message
      integer(c_int), value :: column
      type(c_ptr) :: name
    end function
    function c_ids(message, column) bind(c, name='cotocoa_message_ids') result(ids)
      import
      type(c_ptr), value :: message
      integer(c_int), intent(out) :: column
      type(c_ptr) :: ids
    end function
    function ctca_launch_rank() bind(c, name='cotocoa_launch_rank') result(rank)
      import
      integer(c_int) :: rank
    end function
    function ctca_launch_size() bind(c, name='cotocoa_launch_size') result(size)
      import
      integer(c_int) :: size
    end function
    function c_exec(command, error) bind(c, name='cotocoa_launch') result(rc)
      import
      character(c_char), intent(in) :: command(*)
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_export_launch(table, error) bind(c, name='cotocoa_export_launch') result(rc)
      import
      type(c_ptr), value :: table
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_receive(ctx, name, message, error) bind(c, name='cotocoa_receive') result(rc)
      import
      type(c_ptr), value :: ctx
      character(c_char), intent(in) :: name(*)
      type(c_ptr), intent(out) :: message
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_get_view(message, view, error) bind(c, name='cotocoa_message_view') result(rc)
      import
      type(c_ptr), value :: message
      type(c_view), intent(out) :: view
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_get_metadata(message, metadata, error) bind(c, name='cotocoa_message_metadata') result(rc)
      import
      type(c_ptr), value :: message
      type(c_metadata), intent(out) :: metadata
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_complete(message, error) bind(c, name='cotocoa_complete') result(rc)
      import
      type(c_ptr), value :: message
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    subroutine c_release(message) bind(c, name='cotocoa_message_release')
      import
      type(c_ptr), value :: message
    end subroutine
    function c_flush(ctx, error) bind(c, name='cotocoa_flush') result(rc)
      import
      type(c_ptr), value :: ctx
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
  end interface

end module cotocoa_c
