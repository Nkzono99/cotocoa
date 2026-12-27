!> [export] of a TOML document as a plan, with every type of value, and what is refused.
program toml_consumer
  use cotocoa_toml, only: ctca_export, ctca_json, ctca_read_export, ctca_status
  use tomlf, only: toml_error, toml_loads, toml_table
  implicit none
  character(len=*), parameter :: nl = new_line('a'), bs = achar(92)
  character(len=*), parameter :: provides = 'grid phi x y z'//nl//'rows particles x vx id'//nl//'input e0'//nl
  character(len=*), parameter :: program_table = &
                                 '[export.programs.viewer]|command = "sh -c '//bs//'"python '//bs//bs//'viewer.py'//bs//'""|'
  character(len=*), parameter :: phi = '[[export.connections]]|from = "phi"|to = "viewer.plane"|'
  character(len=*), parameter :: start = 'COTOCOA_PLAN 1|program sim|program viewer 1|'// &
                                         'connection plane|from sim phi|to viewer plane|'
  type(toml_table), allocatable :: document
  type(ctca_export) :: table
  type(ctca_status) :: status

  call read('[mesh]|nx = 4|')
  call check('nothing to do', status%code == 0 .and. .not. table%given() .and. table%ranks() == 0 .and. table%plan() == '')

  call read('[mesh]|nx = 4|'//program_table//phi)
  call expect('one connection', start//'every 1|')
  call check('ranks', table%ranks() == 1)
  call check('taken out', .not. document%has_key('export') .and. document%has_key('mesh'))
  call read(program_table//phi//'every = 10|selection = {x = [0, -1, 2], z = 3}|')
  call expect('integers', start//'every 10|select x 0 -1 2|select z 3|')
  call read(program_table//phi//'line = {from = [0.5, 1, 0], to = [2.5, 1, 0], count = 3}|')
  call expect('real numbers', start//'every 1|point 0.5 1 0|point 1.5 1 0|point 2.5 1 0|')
  call read(program_table//phi//'trigger = """|max(phi) > 1|  or min(phi) < -5"""|')
  call expect('a text of several lines', start//'every 1|trigger max(phi) > 1 or min(phi) < -5|')

  call read(program_table//phi//'[[export.inputs]]|from = "viewer.wave"|to = "e0"|ahead = 3|')
  call expect('a value for the simulation', start//'every 1|connection e0|from viewer wave|to sim e0|input|ahead 3|')

  call read('text = "a'//bs//'"b'//bs//bs//'c'//bs//'t"|list = [[1, 2.5], []]|empty = {}|no = false|day = 2026-12-27|big = inf|')
  call check('every type of value', ctca_json(document) == '{"text":"a'//bs//'"b'//bs//bs//'c'//bs//'u0009","list":[[1,'// &
             '2.5000000000000000E+000],[]],"empty":{},"no":null,"day":null,"big":null}')

  call read('export = 1|')
  call refuse('must be a table')
  call read(program_table//phi//'every = true|')
  call refuse('every must be a number')
  call read(program_table//phi//phi//'every = 0|')
  call refuse('[export] connection 2 (phi -> viewer.plane): not valid: every 0')
  call read(program_table//phi//'reduce = {op = "max", over = ["w"]}|')
  call refuse("cannot reduce over 'w'; the grid has x, y, z")
  call read(program_table//phi//'points = ['//repeat('[1.5, 2, 3],', 65536)//']|')
  call check('as many points as there may be', status%code == 0 .and. &
             len(table%plan()) == len(start//'every 1|') + 65536*len('point 1.5000000000000000E+000 2 3|'))
  call read(program_table//phi//'reduce = {op = "max", over = ["w"]}|')
  call check('left for the message', document%has_key('export') .and. .not. table%given())
  print '(a)', 'PASS'

contains

  !> A document given as lines with '|' between them.
  subroutine read(text)
    character(len=*), intent(in) :: text
    type(toml_error), allocatable :: error
    call toml_loads(document, replaced(text, '|', nl), error=error)
    if (allocated(error)) error stop 'the test has invalid TOML'
    call ctca_read_export(document, 'sim', provides, table, status)
  end subroutine read

  pure function replaced(text, old, new) result(changed)
    character(len=*), intent(in) :: text
    character(len=1), intent(in) :: old, new
    character(len=len(text)) :: changed
    integer :: i
    changed = text
    do i = 1, len(text)
      if (text(i:i) == old) changed(i:i) = new
    end do
  end function replaced

  subroutine expect(name, plan)
    character(len=*), intent(in) :: name, plan
    if (status%code /= 0) print '(a)', trim(status%message)
    call check(name, replaced(table%plan(), nl, '|') == plan)
  end subroutine expect

  subroutine refuse(reason)
    character(len=*), intent(in) :: reason
    call check(reason, status%code < 0 .and. index(status%message, reason) > 0)
  end subroutine refuse

  subroutine check(name, passed)
    character(len=*), intent(in) :: name
    logical, intent(in) :: passed
    if (passed) return
    print '(2a)', 'FAIL ', name
    print '(a)', replaced(table%plan(), nl, '|'), trim(status%message)
    error stop 1
  end subroutine check
end program toml_consumer
