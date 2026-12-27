!> The [export] table of a simulation's input file as a CoToCoA plan (see cotocoa_export_read in cotocoa.h). Nothing here
!> needs MPI: a simulation reads its input before MPI_Init, and maybe in a build without MPI.
module cotocoa_table
  use, intrinsic :: iso_c_binding
  implicit none
  private
  public :: ctca_export, ctca_status, ctca_export_stop, c_error, set_status, to_c

  type :: ctca_status
    integer :: code = 0
    character(len=512) :: message = ''
  end type

  type, bind(c) :: c_error
    integer(c_int) :: code
    character(c_char) :: message(512)
  end type

  type :: ctca_export
    type(c_ptr), private :: handle = c_null_ptr
  contains
    procedure :: read => export_read
    procedure :: given => export_given
    procedure :: plan => export_plan
    procedure :: ranks => export_ranks
    procedure :: release => export_release
    procedure :: c_handle => export_handle
  end type

  interface
    function c_export_read(program, settings, provides, handle, error) bind(c, name='cotocoa_export_read') result(rc)
      import
      character(c_char), intent(in) :: program(*)
      type(c_ptr), value :: settings, provides
      type(c_ptr), intent(out) :: handle
      type(c_error), intent(out) :: error
      integer(c_int) :: rc
    end function
    function c_export_plan(handle) bind(c, name='cotocoa_export_plan') result(plan)
      import
      type(c_ptr), value :: handle
      type(c_ptr) :: plan
    end function
    function c_export_ranks(handle) bind(c, name='cotocoa_export_ranks') result(ranks)
      import
      type(c_ptr), value :: handle
      integer(c_int) :: ranks
    end function
    subroutine c_export_release(handle) bind(c, name='cotocoa_export_release')
      import
      type(c_ptr), value :: handle
    end subroutine
    subroutine c_export_stop(error) bind(c, name='cotocoa_export_stop')
      import
      type(c_error), intent(in) :: error
    end subroutine
    function c_length(text) bind(c, name='strlen') result(length)
      import
      type(c_ptr), value :: text
      integer(c_size_t) :: length
    end function
  end interface

contains

  !> settings: the table as JSON. program: the name of the simulation in the plan. provides: what it can send, one line
  !> each, `grid PORT AXIS ...` or `rows PORT COLUMN ...`, and what it can take, `input PORT [AXIS ...]`. Without it the
  !> quantities are checked by define, and the values by the first input.
  subroutine export_read(self, program, settings, provides, status)
    class(ctca_export), intent(inout) :: self
    character(len=*), intent(in) :: program, settings
    character(len=*), optional, intent(in) :: provides
    type(ctca_status), intent(out) :: status
    type(c_error) :: error
    character(kind=c_char), allocatable, target :: text(:), quantities(:)
    type(c_ptr) :: list
    integer(c_int) :: rc
    call self%release()
    call to_c(settings, text)
    list = c_null_ptr
    if (present(provides)) then
      call to_c(provides, quantities)
      list = c_loc(quantities)
    end if
    rc = c_export_read(trim(program)//c_null_char, c_loc(text), list, self%handle, error)
    call set_status(rc, error, status)
  end subroutine

  !> A text for C. The temporaries of transfer may be on the stack, which a long table exceeds.
  subroutine to_c(text, characters)
    character(len=*), intent(in) :: text
    character(kind=c_char), allocatable, target, intent(out) :: characters(:)
    integer :: i
    allocate (characters(len(text) + 1))
    do i = 1, len(text)
      characters(i) = text(i:i)
    end do
    characters(len(text) + 1) = c_null_char
  end subroutine

  !> Whether a table has been read.
  function export_given(self) result(given)
    class(ctca_export), intent(in) :: self
    logical :: given
    given = c_associated(self%handle)
  end function

  !> The text for ctca_context%open.
  function export_plan(self) result(plan)
    class(ctca_export), intent(in) :: self
    character(len=:), allocatable :: plan
    character(c_char), pointer :: text(:)
    type(c_ptr) :: address
    integer :: i
    plan = ''
    address = c_export_plan(self%handle)
    if (.not. c_associated(address)) return
    call c_f_pointer(address, text, [c_length(address)])
    deallocate (plan)
    allocate (character(len=size(text)) :: plan)
    do i = 1, size(text)
      plan(i:i) = text(i)
    end do
  end function

  !> The ranks that the programs with a command take from the end of the job.
  function export_ranks(self) result(ranks)
    class(ctca_export), intent(in) :: self
    integer :: ranks
    ranks = c_export_ranks(self%handle)
  end function

  subroutine export_release(self)
    class(ctca_export), intent(inout) :: self
    call c_export_release(self%handle)
    self%handle = c_null_ptr
  end subroutine

  !> For the module cotocoa.
  function export_handle(self) result(handle)
    class(ctca_export), intent(in) :: self
    type(c_ptr) :: handle
    handle = self%handle
  end function

  !> End the program because of an error of read or launch, which every process of the job gets. The message comes from
  !> rank 0; a launcher may end the job with the first process that ends, so the others leave it the time.
  subroutine ctca_export_stop(status)
    type(ctca_status), intent(in) :: status
    type(c_error) :: error
    integer :: i, length
    length = min(len_trim(status%message), size(error%message) - 1)
    error%code = status%code
    error%message = c_null_char
    do i = 1, length
      error%message(i) = status%message(i:i)
    end do
    call c_export_stop(error)
  end subroutine

  subroutine set_status(rc, error, status)
    integer(c_int), intent(in) :: rc
    type(c_error), intent(in) :: error
    type(ctca_status), intent(out) :: status
    integer :: i
    status%code = rc
    status%message = ''
    if (rc >= 0) return
    do i = 1, size(error%message)
      if (error%message(i) == c_null_char) exit
      status%message(i:i) = error%message(i)
    end do
  end subroutine
end module cotocoa_table
