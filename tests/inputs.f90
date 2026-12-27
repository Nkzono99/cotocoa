! See inputs.py.
program inputs
  use iso_c_binding
  use mpi
  use cotocoa
  implicit none
  integer, parameter :: first = 7, last = 31
  type(ctca_context) :: ctx
  character(len=16) :: name
  integer :: rank, ierr

  call get_command_argument(1, name)
  call ctx%open(trim(name))
  call MPI_Comm_rank(ctx%comm(), rank, ierr)
  if (name == 'sim') then
    call simulation()
  else
    call model()
  end if
  call ctx%close()

contains

  subroutine require(condition, text)
    logical, intent(in) :: condition
    character(len=*), intent(in) :: text
    if (condition) return
    print *, 'FAIL inputs in Fortran: ', text
    call MPI_Abort(MPI_COMM_WORLD, 1, ierr)
  end subroutine

  elemental real(c_double) function wave(step, x, y, z)
    integer, intent(in) :: step, x, y, z
    wave = step + 100*x + 10*y + z
  end function

  subroutine simulation()
    character(len=6), parameter :: ports(4) = [character(len=6) :: 'now', 'early', 'slow', 'unused']
    real(c_double) :: values(4, 4), rho(2)
    real(c_float), allocatable :: field(:, :, :), cut(:, :, :)
    integer :: step, i, x, y, z, low, planes, asked_for(3), asked_at(3), top
    integer(c_int64_t) :: at, offset(3), points(3)
    logical :: given
    type(ctca_status) :: status

    call ctx%define('rho', [6_c_int64_t], [2_c_int64_t*rank], [2_c_int64_t], axes=['x'])
    do i = 1, 4
      call ctx%define_input(ports(i), [4_c_int64_t], [0_c_int64_t], [4_c_int64_t])
    end do
    low = merge(2, 0, rank == 2)
    planes = merge(0, 4, rank == 1)
    allocate (field(4, 3, planes), cut(4, 3, planes))
    call ctx%define_input('wave', [4_c_int64_t, 3_c_int64_t, 6_c_int64_t], [0_c_int64_t, 0_c_int64_t, int(low, c_int64_t)], &
                          [4_c_int64_t, 3_c_int64_t, int(planes, c_int64_t)], dtype=COTOCOA_FLOAT32, axes=['x', 'y', 'z'], units='V/m')
    call ctx%define_input('cut', [4_c_int64_t, 3_c_int64_t, 6_c_int64_t], [0_c_int64_t, 0_c_int64_t, int(low, c_int64_t)], &
                          [4_c_int64_t, 3_c_int64_t, int(planes, c_int64_t)], dtype=COTOCOA_FLOAT32, axes=['x', 'y', 'z'], units='V/m')
    call ctx%input_range('cut', offset, points)
    call require(all(offset == [1, 0, 1]) .and. all(points == [3, 3, 1]), 'the range of an input')
    call ctx%input_range('unused', offset, points)
    call require(all(points == 0), 'the range of nothing')
    values = 0
    ! Neither a wrong type nor a wrong shape is written to.
    call ctx%input('now', values(:3, 1), given, int(first, c_int64_t), status=status)
    call require(status%code < 0 .and. index(status%message, 'need a float64 array of (4)') > 0, 'the reason: '//trim(status%message))
    do step = first, last
      at = step
      asked_for = [step, step, step/5*5]
      asked_at = [step, max(first, step - 3), max(first, step/5*5 - 7)]
      do i = 1, 4
        call ctx%input(ports(i), values(:, i), given, at, time=0.5_c_double*step, time_step=0.5_c_double)
        call require(given .eqv. (i < 3 .or. (i == 3 .and. (step == first .or. mod(step, 5) == 0))), 'whether there is a new value')
        if (i == 4) exit
        top = merge(100*(asked_at(i) - 1) + 5, -1, asked_at(i) > first)
        call require(all(values(:, i) == [real(c_double) :: asked_for(i), 0.5*asked_for(i), top, max(0, asked_at(i) - 12)]), ports(i))
      end do
      call ctx%input('wave', field, given, at, time=0.5_c_double*step, time_step=0.5_c_double)
      call require(given .eqv. (step == first .or. mod(step, 2) == 0), 'whether there is a new wave')
      do z = 1, planes
        do y = 1, 3
          do x = 1, 4
            call require(field(x, y, z) == wave(step/2*2, x - 1, y - 1, low + z - 1), 'wave')
          end do
        end do
      end do
      cut = -1
      call ctx%input('cut', cut, given, at, time=0.5_c_double*step, time_step=0.5_c_double)
      call require(given .eqv. (step == first .or. mod(step, 2) == 0), 'a new value is one for all ranks')
      if (rank == 0 .and. given) then
        do y = 1, 3
          call require(all(cut(2:, y, 2) == wave(step/2*2, [1, 2, 3], y - 1, 1)), 'the part that is given')
        end do
        cut(2:, :, 2) = -1
      end if
      call require(all(cut == -1), 'nothing else is written')
      rho = 100*step + 2*rank + [0, 1]
      call ctx%publish('rho', rho, at, offset=[2_c_int64_t*rank])
    end do
  end subroutine

  subroutine model()
    type(ctca_message) :: message
    real(c_double), allocatable :: values(:)
    real(c_float) :: grid(4, 3, 6)
    type(ctca_status) :: status
    real(c_double) :: top
    integer :: spikes, x, y, z, step
    logical :: available

    top = -1
    spikes = 0
    do
      call ctx%receive('*', message, available)
      if (.not. available) exit
      step = int(message%step())
      select case (message%port())
      case ('top')
        call message%copy_to(values)
        top = values(1)
      case ('spike')
        spikes = spikes + 1
      case ('wave')
        call require(message%kind() == COTOCOA_INPUT .and. all(message%shape() == [4, 3, 6]), 'what is asked for')
        do z = 1, 6
          do y = 1, 3
            do x = 1, 4
              grid(x, y, z) = real(wave(step, x - 1, y - 1, z - 1), c_float)
            end do
          end do
        end do
        call message%reply(grid)
      case ('cut')
        call require(all(message%shape() == [3, 3]) .and. all(message%grid_shape() == [4, 3, 6]), 'the part that is asked for')
        call require(all(message%positions(1) == [1, 2, 3]) .and. all(message%positions(3) == [1]), 'its positions')
        do y = 1, 3
          grid(:3, y, 1) = real(wave(step, int(message%positions(1)), y - 1, 1), c_float)
        end do
        call message%reply(grid(:3, :, 1))
      case default
        call message%copy_to(values, status)
        call require(status%code /= 0 .and. index(status%message, 'has no data') > 0, 'copy_to of a question')
        call message%reply([real(c_double) :: step, message%time(), top, spikes])
      end select
      call message%complete()
    end do
    if (rank == 0) print *, 'PASS inputs in Fortran'
  end subroutine

end program
