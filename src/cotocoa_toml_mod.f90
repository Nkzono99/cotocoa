!> For simulations that read their input with toml-f: the [export] table of the document as a CoToCoA plan.
module cotocoa_toml
  use, intrinsic :: iso_fortran_env, only: int64, real64
  use cotocoa_table, only: ctca_export, ctca_export_stop, ctca_status
  use tomlf, only: get_value, toml_array, toml_key, toml_keyval, toml_stat, toml_table, toml_value, len
  implicit none
  private
  public :: ctca_export, ctca_status, ctca_read_export, ctca_export_stop, ctca_json

contains

  !> Take [export] out of the document and read it. Without one, table%given() is false and status is 0. Entries that
  !> are the simulation's own have to be taken out of the table before: CoToCoA refuses what it does not know.
  subroutine ctca_read_export(document, program, provides, table, status)
    type(toml_table), intent(inout) :: document
    character(len=*), intent(in) :: program, provides
    type(ctca_export), intent(inout) :: table
    type(ctca_status), intent(out) :: status
    class(toml_value), pointer :: value
    character(len=:), allocatable :: settings

    call table%release()
    if (.not. document%has_key('export')) return
    call document%get('export', value)
    settings = ''
    call append_value(settings, value)
    call table%read(program, settings, provides, status)
    if (status%code == 0) call document%delete('export')
  end subroutine ctca_read_export

  !> A table as JSON.
  function ctca_json(table) result(text)
    type(toml_table), intent(inout), target :: table
    character(len=:), allocatable :: text

    text = ''
    call append_value(text, table)
  end function ctca_json

  recursive subroutine append_value(text, value)
    character(len=:), allocatable, intent(inout) :: text
    class(toml_value), intent(inout) :: value
    class(toml_value), pointer :: entry
    type(toml_key), allocatable :: keys(:)
    integer :: i

    select type (value)
    type is (toml_table)
      call value%get_keys(keys)
      text = text//'{'
      do i = 1, size(keys)
        if (i > 1) text = text//','
        call append_string(text, keys(i)%key)
        text = text//':'
        call value%get(keys(i)%key, entry)
        call append_value(text, entry)
      end do
      text = text//'}'
    type is (toml_array)
      text = text//'['
      do i = 1, len(value)
        if (i > 1) text = text//','
        call value%get(i, entry)
        call append_value(text, entry)
      end do
      text = text//']'
    type is (toml_keyval)
      call append_scalar(text, value)
    end select
  end subroutine append_value

  !> Dates, true and false, inf and nan have no meaning in [export]; as null they are refused with their key.
  subroutine append_scalar(text, value)
    character(len=:), allocatable, intent(inout) :: text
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
      text = text//trim(buffer)
      return
    end if
    call get_value(value, number, stat=stat)
    if (stat == toml_stat%success) then
      if (abs(number) <= huge(number)) then
        write (buffer, '(es24.16e3)') number
        text = text//trim(adjustl(buffer))
        return
      end if
    end if
    text = text//'null'
  end subroutine append_scalar

  subroutine append_string(text, string)
    character(len=:), allocatable, intent(inout) :: text
    character(len=*), intent(in) :: string
    character(len=4) :: code
    integer :: i

    text = text//'"'
    do i = 1, len(string)
      if (string(i:i) == '"' .or. string(i:i) == achar(92)) then
        text = text//achar(92)//string(i:i)
      else if (iachar(string(i:i)) < 32) then
        write (code, '(z4.4)') iachar(string(i:i))
        text = text//achar(92)//'u'//code
      else
        text = text//string(i:i)
      end if
    end do
    text = text//'"'
  end subroutine append_string
end module cotocoa_toml
