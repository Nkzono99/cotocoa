! A rod that loses heat. Another program may heat it; the settings say which one.
program rod
  use iso_c_binding, only: c_double, c_int64_t
  use mpi
  use cotocoa
  implicit none
  integer, parameter :: n = 40
  type(ctca_context) :: ctx
  real(c_double) :: t(0:n + 1), heater(1)
  integer(c_int64_t) :: step, first(1)
  logical :: given
  integer :: comm, rank, ranks, left, right, ierr

  call ctx%open('rod')
  comm = ctx%comm()
  call MPI_Comm_rank(comm, rank, ierr)
  call MPI_Comm_size(comm, ranks, ierr)
  left = merge(rank - 1, MPI_PROC_NULL, rank > 0)
  right = merge(rank + 1, MPI_PROC_NULL, rank < ranks - 1)

  first = rank*n
  call ctx%define('temperature', [int(n*ranks, c_int64_t)], first, [int(n, c_int64_t)], axes=['x'])
  call ctx%define_input('heater', [1_c_int64_t], [0_c_int64_t], [1_c_int64_t])   ! one number, which every rank needs

  t = 20
  heater = 0
  do step = 1, 200
    call ctx%input('heater', heater, given, step)     ! heater stays 0 if no program gives it

    call MPI_Sendrecv(t(n), 1, MPI_DOUBLE_PRECISION, right, 0, t(0), 1, MPI_DOUBLE_PRECISION, left, 0, comm, MPI_STATUS_IGNORE, ierr)
    call MPI_Sendrecv(t(1), 1, MPI_DOUBLE_PRECISION, left, 1, t(n + 1), 1, MPI_DOUBLE_PRECISION, right, 1, comm, MPI_STATUS_IGNORE, ierr)
    if (rank == 0) t(0) = 0
    if (rank == ranks - 1) t(n + 1) = 0
    t(1:n) = t(1:n) + 0.4d0*(t(0:n - 1) - 2*t(1:n) + t(2:n + 1)) - 0.01d0*t(1:n) + heater(1)

    if (ctx%wants('temperature', step)) call ctx%publish('temperature', t(1:n), step, offset=first)
  end do
  call ctx%close()
end program rod
