!> For simulations that read their input with toml-f: the [export] table of the document as a CoToCoA plan.
module cotocoa_toml
  use, intrinsic :: iso_fortran_env, only: int64, real64
  use cotocoa_table, only: ctca_export, ctca_export_stop, ctca_status
  use tomlf, only: get_value, toml_array, toml_key, toml_keyval, toml_stat, toml_table, toml_value, len
  implicit none
  private
  public :: ctca_export, ctca_status, ctca_read_export, ctca_export_stop, ctca_json

  !> A text that grows by doubling: a table may have thousands of points.
  type :: growing_text
    character(len=:), allocatable :: text
    integer :: used = 0
  contains
    procedure :: add
  end type growing_text

contains

  !> Take [export] out of the document and read it. Without one, table%given() is false and status is 0. Entries that
  !> are the simulation's own have to be taken out of the table before: CoToCoA refuses what it does not know.
  subroutine ctca_read_export(document, program, provides, table, status)
    type(toml_table), intent(inout) :: document
    character(len=*), intent(in) :: program, provides
    type(ctca_export), intent(inout) :: table
    type(ctca_status), intent(out) :: status
    class(toml_value), pointer :: value
    type(growing_text) :: settings

    call table%release()
    if (.not. document%has_key('export')) return
    call document%get('export', value)
    call append_value(settings, value)
    call table%read(program, settings%text(:settings%used), provides, status)
    if (status%code == 0) call document%delete('export')
  end subroutine ctca_read_export

  !> A table as JSON.
  function ctca_json(table) result(text)
    type(toml_table), intent(inout), target :: table
    character(len=:), allocatable :: text
    type(growing_text) :: json

    call append_value(json, table)
    text = json%text(:json%used)
  end function ctca_json

  subroutine add(self, piece)
    class(growing_text), intent(inout) :: self
    character(len=*), intent(in) :: piece
    character(len=:), allocatable :: larger

    if (.not. allocated(self%text)) allocate (character(len=1024) :: self%text)
    if (self%used + len(piece) > len(self%text)) then
      allocate (character(len=2*len(self%text) + len(piece)) :: larger)
      larger(:self%used) = self%text(:self%used)
      call move_alloc(larger, self%text)
    end if
    self%text(self%used + 1:self%used + len(piece)) = piece
    self%used = self%used + len(piece)
  end subroutine add

  recursive subroutine append_value(text, value)
    type(growing_text), intent(inout) :: text
    class(toml_value), intent(inout) :: value
    class(toml_value), pointer :: entry
    type(toml_key), allocatable :: keys(:)
    integer :: i

    select type (value)
    type is (toml_table)
      call value%get_keys(keys)
      call text%add('{')
      do i = 1, size(keys)
        if (i > 1) call text%add(',')
        call append_string(text, keys(i)%key)
        call text%add(':')
        call value%get(keys(i)%key, entry)
        call append_value(text, entry)
      end do
      call text%add('}')
    type is (toml_array)
      call text%add('[')
      do i = 1, len(value)
        if (i > 1) call text%add(',')
        call value%get(i, entry)
        call append_value(text, entry)
      end do
      call text%add(']')
    type is (toml_keyval)
      call append_scalar(text, value)
    end select
  end subroutine append_value

  !> Dates, true and false, inf and nan have no meaning in [export]; as null they are refused with their key.
  subroutine append_scalar(text, value)
    type(growing_text), intent(inout) :: text
    type(toml_keyval), intent(in) :: value
    character(len=:), allocatable :: string
    character(len=32) :: buffer
    integer(int64) :: whole
    real(real64) :: number
    integer :: stat

    call get_value(value, string, stat=stat)
    if (stat == toml_stat%success .and. allocated(string)) then
      call append_string(text, string)
      return
    end if
    call get_value(value, whole, stat=stat)
    if (stat == toml_stat%success) then
      write (buffer, '(i0)') whole
      call text%add(trim(buffer))
      return
    end if
    call get_value(value, number, stat=stat)
    if (stat == toml_stat%success) then
      if (abs(number) <= huge(number)) then
        write (buffer, '(es24.16e3)') number
        call text%add(trim(adjustl(buffer)))
        return
      end if
    end if
    call text%add('null')
  end subroutine append_scalar

  subroutine append_string(text, string)
    type(growing_text), intent(inout) :: text
    character(len=*), intent(in) :: string
    character(len=4) :: code
    integer :: i

    call text%add('"')
    do i = 1, len(string)
      if (string(i:i) == '"' .or. string(i:i) == achar(92)) then
        call text%add(achar(92)//string(i:i))
      else if (iachar(string(i:i)) < 32) then
        write (code, '(z4.4)') iachar(string(i:i))
        call text%add(achar(92)//'u'//code)
      else
        call text%add(string(i:i))
      end if
    end do
    call text%add('"')
  end subroutine append_string
end module cotocoa_toml
