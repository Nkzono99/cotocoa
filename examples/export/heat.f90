! 熱伝導のシミュレーション。docs/TUTORIAL.md で 1 行ずつ説明している。
program heat
  use iso_c_binding, only: c_double, c_int64_t
  use mpi
  use cotocoa
  implicit none
  integer, parameter :: nx = 60, ny = 40, nz = 10          ! 1プロセスの担当分
  type(ctca_context) :: ctx
  integer(c_int64_t) :: step, grid(3), first(3), owned(3)
  real(c_double) :: t(nx, ny, 0:nz+1)                      ! 温度。zの両端に袖領域が1層ずつある
  integer :: comm, rank, ranks, below, above, ierr, k

  call ctx%open('simulation')
  comm = ctx%comm()                                        ! MPI_COMM_WORLD の代わりに使う
  call MPI_Comm_rank(comm, rank, ierr)
  call MPI_Comm_size(comm, ranks, ierr)
  below = merge(rank - 1, MPI_PROC_NULL, rank > 0)
  above = merge(rank + 1, MPI_PROC_NULL, rank < ranks - 1)

  grid  = [nx, ny, nz*ranks]                               ! 全体の格子
  first = [0, 0, nz*rank]                                  ! 担当分の先頭の格子点（0始まり）
  owned = [nx, ny, nz]                                     ! 担当分の大きさ
  call ctx%define('temperature', grid, first, owned, axes=['x', 'y', 'z'], units='K')

  t = 0
  do k = 1, nz                                             ! 中央に熱い塊を置く
    if (abs(nz*rank + k - 1 - 10) <= 3) t(15:30, 10:20, k) = 100
  end do

  do step = 1, 200
    call MPI_Sendrecv(t(:, :, nz), nx*ny, MPI_DOUBLE_PRECISION, above, 0, &
                      t(:, :, 0), nx*ny, MPI_DOUBLE_PRECISION, below, 0, comm, MPI_STATUS_IGNORE, ierr)
    call MPI_Sendrecv(t(:, :, 1), nx*ny, MPI_DOUBLE_PRECISION, below, 1, &
                      t(:, :, nz+1), nx*ny, MPI_DOUBLE_PRECISION, above, 1, comm, MPI_STATUS_IGNORE, ierr)
    t(2:nx-1, 2:ny-1, 1:nz) = t(2:nx-1, 2:ny-1, 1:nz) + 0.1_c_double * ( &
        t(1:nx-2, 2:ny-1, 1:nz) + t(3:nx, 2:ny-1, 1:nz) + t(2:nx-1, 1:ny-2, 1:nz) + t(2:nx-1, 3:ny, 1:nz) &
        + t(2:nx-1, 2:ny-1, 0:nz-1) + t(2:nx-1, 2:ny-1, 2:nz+1) - 6*t(2:nx-1, 2:ny-1, 1:nz))

    if (ctx%wants('temperature', step)) then
      call ctx%publish('temperature', t(:, :, 1:nz), step, offset=first)
    end if
  end do

  call ctx%close()
end program heat
