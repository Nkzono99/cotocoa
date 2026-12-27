!> Publishes what tests/export_cases.py describes; arrays are Fortran sections with ghost cells.
program export
  use, intrinsic :: iso_c_binding
  use mpi
  use cotocoa
  implicit none
  type :: particle
    real(c_double) :: x, vz
    integer(c_int32_t) :: species
    integer(c_int64_t) :: id
  end type
  type(ctca_context) :: ctx
  real(c_double), target :: field(2, -1:9, -1:7, -1:5)
  integer(c_int32_t) :: flags(-1:9, -1:7, -1:5)
  real(c_float) :: surface(-1:9, -1:7)
  type(particle), allocatable, target :: p(:)
  integer(c_int64_t), parameter :: offsets(3, 0:4) = reshape([0, 0, 0, 4, 0, 0, 0, 3, 0, 4, 3, 0, 0, 0, 0], [3, 5])
  integer(c_int64_t), parameter :: counts(3, 0:4) = reshape([4, 3, 5, 5, 3, 5, 4, 4, 5, 5, 4, 5, 0, 0, 0], [3, 5])
  integer(c_int64_t), parameter :: grid(3) = [9, 7, 5], corner(3) = -1
  integer(c_int64_t) :: s, l, n, low(3), size_(3)
  integer :: rank, ierr, i, j, k, lane
  real(c_double) :: time

  call ctx%open('sim')
  call MPI_Comm_rank(ctx%comm(), rank, ierr)
  call ctx%define('phi', grid, offsets(:, rank), counts(:, rank), axes=['x', 'y', 'z'], units='V', time_unit='s')
  call ctx%define('rho', grid, offsets(:, rank), counts(:, rank), units='V', time_unit='s')
  call ctx%define('flags', grid, offsets(:, rank), counts(:, rank), dtype=COTOCOA_INT32, units='V', time_unit='s')
  call ctx%define('surface', grid(:2), offsets(:2, rank), counts(:2, rank), dtype=COTOCOA_FLOAT32)
  call ctx%define_rows('particles', ['x ', 'vz', 'id'], id_column=3, time_unit='s')
  do s = 0, 13
    time = s*0.5_c_double
    field = huge(1.0_c_double)
    if (ctx%wants('phi', s)) then
      call ctx%needed('phi', low, size_)
      do concurrent(i=int(low(1)):int(low(1)+size_(1))-1, j=int(low(2)):int(low(2)+size_(2))-1, k=int(low(3)):int(low(3)+size_(3))-1)
        field(1, i, j, k) = 1000.0_c_double*s + 100*i + 10*j + k + 0.25_c_double*mod(i*j*k, 3)
      end do
      call ctx%publish('phi', field(1, :, :, :), step=s, time=time, offset=corner)
    end if
    if (ctx%wants('rho', s)) then
      call ctx%needed('rho', low, size_)
      do concurrent(i=int(low(1)):int(low(1)+size_(1))-1, j=int(low(2)):int(low(2)+size_(2))-1, k=int(low(3)):int(low(3)+size_(3))-1)
        field(2, i, j, k) = mod(s, 4_c_int64_t) + 0.001_c_double*(i + j + k)
      end do
      call ctx%publish('rho', field(2, :, :, :), step=s, time=time, offset=corner)
    end if
    if (ctx%wants('flags', s)) then
      do concurrent(i=-1:9, j=-1:7, k=-1:5)
        flags(i, j, k) = i*j + k + int(s)
      end do
      call ctx%publish('flags', flags, step=s, time=time, offset=corner)
    end if
    if (ctx%wants('surface', s)) then
      do concurrent(i=-1:9, j=-1:7)
        surface(i, j) = i - 0.5*j + s
      end do
      call ctx%publish('surface', surface, step=s, time=time, offset=corner(:2))
    end if
    if (ctx%wants('particles', s)) then
      n = 500*rank + 7*s
      allocate (p(n))
      do l = 1, n
        p(l)%id = 100000*rank + l - 1
        p(l)%x = mod(p(l)%id*37, 901_c_int64_t)/100.0_c_double
        p(l)%vz = (mod(p(l)%id*53, 201_c_int64_t) - 100)/10.0_c_double
        p(l)%species = int(mod(l - 1, 3_c_int64_t), c_int32_t)
        p(l)%id = shiftl(int(rank + 40, c_int64_t), 48) + l - 1   ! More bits than a double has.
      end do
      call ctx%rows_begin('particles', s, [ctca_column_of(p%x), ctca_column_of(p%vz), ctca_column_of(p%id)], &
                          filters=[ctca_row_filter(ctca_column_of(p%species), 1.0_c_double, 1.0_c_double)], lanes=2)
      do lane = 0, 1
        call ctx%rows_scan('particles', lane, 1 + lane*(n/2), merge(n/2, n - n/2, lane == 0))
      end do
      call ctx%publish_rows('particles', s, time=time)
      deallocate (p)
    end if
  end do
  call ctx%flush()
  if (ctx%waited() <= 0 .or. ctx%waited() > 60) error stop 'waited'
  call ctx%close()
end program export
