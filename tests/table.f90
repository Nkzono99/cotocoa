!> A simulation with [export] in its input, here as JSON in COTOCOA_TEST_TABLE: the last ranks become tests/table.py.
program table
  use, intrinsic :: iso_c_binding
  use mpi
  use cotocoa
  implicit none
  character(len=*), parameter :: nl = new_line('a')
  character(len=*), parameter :: provides = 'grid wave x'//nl//'rows cells id x slow'//nl//'input drive'//nl
  type(ctca_export) :: export
  type(ctca_context) :: ctx
  type(ctca_status) :: status
  character(len=4096) :: settings
  integer(c_int64_t), target :: id(3)
  real(c_double), target :: x(3), slow(3)
  real(c_double) :: drive(1)
  integer(c_int64_t) :: s
  integer :: rank, ranks, ierr, evaluated, i, asked
  logical :: wanted, given, driven

  call get_environment_variable('COTOCOA_TEST_TABLE', settings)
  call export%read('sim', trim(settings), provides, status)
  if (status%code /= 0) call ctca_export_stop(status)
  call ctca_export_launch(export, status)
  if (status%code /= 0) call ctca_export_stop(status)
  call MPI_Init(ierr)
  call ctx%open('sim', plan=export%plan())
  call export%release()
  call MPI_Comm_rank(ctx%comm(), rank, ierr)
  call MPI_Comm_size(ctx%comm(), ranks, ierr)
  call ctx%define('wave', [3_c_int64_t*ranks], [3_c_int64_t*rank], [3_c_int64_t], axes=['x'])
  call ctx%define_rows('cells', ['id  ', 'x   ', 'slow'], id_column=1)
  call ctx%define_input('drive', [1_c_int64_t], [0_c_int64_t], [1_c_int64_t])
  evaluated = 0
  call get_environment_variable('COTOCOA_TEST_DRIVE', length=i)
  driven = i > 0
  call get_environment_variable('COTOCOA_TEST_STOP', length=i)
  do s = 0, 9
    if (i > 0 .and. s == 5) error stop 'the simulation fails'
    call ctx%input('drive', drive, given, s)
    asked = int(s)/2*2
    if (given .neqv. (driven .and. s == asked)) error stop 'a value without a program that gives it, or not at every second step'
    if (driven .and. drive(1) /= 100*asked + max(0, asked - 3)) error stop 'not the value of this step, or from other data'
    id = [(3*rank + i, i=0, 2)]
    x = id + 0.5_c_double
    slow = -1
    if (ctx%wants('wave', s)) call ctx%publish('wave', x*s, step=s, offset=[3_c_int64_t*rank])
    wanted = ctx%wants('cells', s)
    if (ctx%rows_needs('cells', 1) .and. .not. wanted) error stop 'a column of a step that is not sent'
    if (ctx%rows_needs('cells', 3)) then
      evaluated = evaluated + 1
      slow = 100*x + s
    end if
    if (wanted) then
      call ctx%rows_begin('cells', s, [ctca_column_of(id), ctca_column_of(x), ctca_column_of(slow)])
      call ctx%rows_scan('cells', 0, 1_c_int64_t, 3_c_int64_t)
      call ctx%publish_rows('cells', s)
    end if
  end do
  call ctx%flush()
  if (evaluated /= merge(0, 6, driven)) error stop 'the column was not evaluated at just the steps that need it'
  call ctx%close()
  call MPI_Finalize(ierr)
end program table
