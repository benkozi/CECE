!> @file test_cap_corner_ring.F90
!> @brief The corner ring the cap hands the core on a multi-tile parent grid.
!>
!> cece_cap_extract_local_block must give every DE of a six-tile grid a closed
!> (nx+1) x (ny+1) corner ring, whatever the per-tile decomposition, and must
!> fail on every PET together when it fails at all. Modes:
!>
!>   test_cap_corner_ring [--decomp <a> <b>] [--tile-size <n>] [--dump <dir>]
!>     On petCount ranks: an ESMF cubed sphere with a x b DEs per tile (default
!>     1 x 1), the extraction on every PET, then
!>       - the ring is (nx+1) x (ny+1) on every PET;
!>       - the great-circle area of all cells, summed over the PETs, is 4 pi
!>         (a ring row or column taken from the wrong place breaks closure).
!>     --dump writes each PET's ring to <dir>/ring_pet<p>.bin (a block dump:
!>     six integers tile, i0, j0, n1, n2, ncomp, then ncomp arrays of n1 x n2
!>     reals, i fastest; for a ring n1 x n2 is (nx+1) x (ny+1) and the two
!>     components are longitude and latitude).
!>     When the extraction fails, the failure must be on every PET: the run
!>     then prints "stopped together" and exits 1. A partial failure is the
!>     defect this guards against (the PETs that passed would wait in the
!>     core's collective calls).
!>   test_cap_corner_ring --compare <dirA> <dirB> [--stem <name>]
!>     One rank: every point of dirB's block dumps <name>_pet<p>.bin (default
!>     name: ring), keyed by tile and index, has the bits it has in dirA, blocks
!>     of one run that share a point agree, and both runs hold the same set of
!>     points. The coupling harness uses it on the sink's export dumps.
!>   test_cap_corner_ring --unit
!>     One rank: cece_cap_count_open_corners on a hand-made ring.
!>
!> Every mode ends with a "corner_ring: PASS" or "corner_ring: FAIL" line on
!> PET 0 and the matching exit status.
program test_cap_corner_ring
  use ESMF
  use cece_cap_grid_mod, only: cece_cap_extract_local_block, cece_cap_count_open_corners
  implicit none

  integer, parameter :: N_TILES = 6
  real(ESMF_KIND_R8), parameter :: PI = 3.14159265358979323846_ESMF_KIND_R8
  !> ESMF's analytic cubed sphere closes to 8.2e-9 at tile size 8, the same at
  !> every decomposition (measured; a property of its coordinates). A ring row
  !> or column from the wrong place is an error of the order of 1 / tile size.
  real(ESMF_KIND_R8), parameter :: AREA_RTOL = 1.0e-6_ESMF_KIND_R8

  type(ESMF_VM) :: vm
  integer :: rc, pet_count, local_pet, n_args, k, ios
  integer :: decomp(2), tile_size
  character(len=ESMF_MAXPATHLEN) :: arg, dump_dir, dir_a, dir_b, stem
  character(len=16) :: mode
  logical :: ok

  call ESMF_Initialize(defaultCalKind=ESMF_CALKIND_GREGORIAN, &
    logkindflag=ESMF_LOGKIND_MULTI, vm=vm, rc=rc)
  if (rc /= ESMF_SUCCESS) error stop "corner_ring: ESMF_Initialize failed"
  call ESMF_VMGet(vm, petCount=pet_count, localPet=local_pet, rc=rc)
  if (rc /= ESMF_SUCCESS) error stop "corner_ring: ESMF_VMGet failed"

  mode = "ring"
  decomp = 1
  tile_size = 8
  dump_dir = ""
  dir_a = ""
  dir_b = ""
  stem = "ring"
  n_args = command_argument_count()
  k = 1
  do while (k <= n_args)
    call get_command_argument(k, arg)
    select case (trim(arg))
    case ("--decomp")
      call int_argument(k + 1, decomp(1))
      call int_argument(k + 2, decomp(2))
      k = k + 2
    case ("--tile-size")
      call int_argument(k + 1, tile_size)
      k = k + 1
    case ("--dump")
      call get_command_argument(k + 1, dump_dir)
      k = k + 1
    case ("--compare")
      mode = "compare"
      call get_command_argument(k + 1, dir_a)
      call get_command_argument(k + 2, dir_b)
      k = k + 2
    case ("--stem")
      call get_command_argument(k + 1, stem)
      k = k + 1
    case ("--unit")
      mode = "unit"
    case default
      call finish(.false., "unknown argument "//trim(arg))
    end select
    k = k + 1
  end do

  select case (trim(mode))
  case ("unit")
    call run_unit(ok)
  case ("compare")
    call run_compare(trim(dir_a), trim(dir_b), ok)
  case default
    call run_ring(ok)
  end select
  call finish(ok, "")

contains

  !> The extraction on every PET, the ring size, the area closure, the dump.
  subroutine run_ring(ok)
    logical, intent(out) :: ok

    type(ESMF_Grid) :: grid
    integer :: reg_decomp(2, N_TILES), t, tile_count, tile, i0, j0, nx, ny, is_rad, de
    integer :: block_rc, unit
    integer(ESMF_KIND_I4) :: flag(1), n_failed, n_wrong_size
    real(ESMF_KIND_R8), allocatable :: lon(:), lat(:), corner_lon(:), corner_lat(:)
    real(ESMF_KIND_R8) :: area(1), area_total, scale
    character(len=ESMF_MAXPATHLEN) :: name
    character(len=256) :: line

    ok = .false.
    do t = 1, N_TILES
      reg_decomp(:, t) = decomp
    end do
    grid = ESMF_GridCreateCubedSphere(tileSize=tile_size, regDecompPTile=reg_decomp, &
      staggerLocList=(/ESMF_STAGGERLOC_CENTER, ESMF_STAGGERLOC_CORNER/), &
      coordSys=ESMF_COORDSYS_SPH_DEG, name="corner_ring", rc=rc)
    if (rc /= ESMF_SUCCESS) then
      call say("corner_ring: ESMF_GridCreateCubedSphere failed")
      return
    end if

    call cece_cap_extract_local_block(grid, vm, tile_count, tile, i0, j0, nx, ny, is_rad, &
      lon, lat, corner_lon, corner_lat, de, block_rc)

    ! Collective by construction: whatever the extraction returned, every PET
    ! reduces its own status, so a partial failure is seen instead of hanging.
    flag(1) = merge(1, 0, block_rc /= ESMF_SUCCESS)
    call ESMF_VMAllFullReduce(vm, flag, n_failed, 1, ESMF_REDUCE_SUM, rc=rc)
    if (rc /= ESMF_SUCCESS) return
    if (n_failed == pet_count) then
      write(line, '(A,I0,A)') "corner_ring: the extraction failed and all ", pet_count, &
        " PETs stopped together"
      call say(line)
      return
    else if (n_failed > 0) then
      write(line, '(A,I0,A,I0,A)') "corner_ring: the extraction failed on ", n_failed, " of ", &
        pet_count, " PETs only (not collective)"
      call say(line)
      return
    end if

    flag(1) = merge(1, 0, size(corner_lon) /= (nx + 1) * (ny + 1) .or. &
                    size(corner_lat) /= (nx + 1) * (ny + 1) .or. size(lon) /= nx * ny)
    call ESMF_VMAllFullReduce(vm, flag, n_wrong_size, 1, ESMF_REDUCE_SUM, rc=rc)
    if (rc /= ESMF_SUCCESS) return
    if (n_wrong_size > 0) then
      write(line, '(A,I0,A)') "corner_ring: ", n_wrong_size, &
        " PET(s) did not get an (nx+1) x (ny+1) ring"
      call say(line)
      return
    end if

    scale = merge(1.0_ESMF_KIND_R8, PI / 180.0_ESMF_KIND_R8, is_rad == 1)
    area(1) = block_area(nx, ny, corner_lon * scale, corner_lat * scale)
    call ESMF_VMAllFullReduce(vm, area, area_total, 1, ESMF_REDUCE_SUM, rc=rc)
    if (rc /= ESMF_SUCCESS) return
    write(line, '(A,I0,A,I0,A,I0,A,I0,A,ES23.16)') "corner_ring: ", decomp(1), " x ", decomp(2), &
      " DEs per tile on ", pet_count, " PETs, tile size ", tile_size, ", area / 4 pi = ", &
      area_total / (4.0_ESMF_KIND_R8 * PI)
    call say(line)
    if (abs(area_total / (4.0_ESMF_KIND_R8 * PI) - 1.0_ESMF_KIND_R8) > AREA_RTOL) then
      call say("corner_ring: the cells of all rings do not cover the sphere once")
      return
    end if

    if (len_trim(dump_dir) > 0) then
      write(name, '(A,A,I0,A)') trim(dump_dir), "/ring_pet", local_pet, ".bin"
      open(newunit=unit, file=trim(name), access="stream", form="unformatted", &
        status="replace", action="write", iostat=ios)
      if (ios /= 0) then
        call say("corner_ring: cannot write "//trim(name))
        flag(1) = 1
      else
        write(unit) tile, i0, j0, nx + 1, ny + 1, 2
        write(unit) corner_lon, corner_lat
        close(unit)
        flag(1) = 0
      end if
      call ESMF_VMAllFullReduce(vm, flag, n_failed, 1, ESMF_REDUCE_SUM, rc=rc)
      if (rc /= ESMF_SUCCESS .or. n_failed > 0) return
    end if
    write(line, '(A,I0,A)') "corner_ring: closed on all ", pet_count, " PETs"
    call say(line)
    ok = .true.
  end subroutine run_ring

  !> Great-circle area of the block's cells on the unit sphere (radians in).
  function block_area(nx, ny, klon, klat) result(total)
    integer, intent(in) :: nx, ny
    real(ESMF_KIND_R8), intent(in) :: klon((nx + 1) * (ny + 1)), klat((nx + 1) * (ny + 1))
    real(ESMF_KIND_R8) :: total
    real(ESMF_KIND_R8) :: p(3, 4)
    integer :: i, j, c, idx(4)

    total = 0.0_ESMF_KIND_R8
    do j = 1, ny
      do i = 1, nx
        idx = (/i + (j - 1) * (nx + 1), i + 1 + (j - 1) * (nx + 1), &
                i + 1 + j * (nx + 1), i + j * (nx + 1)/)
        do c = 1, 4
          p(:, c) = (/cos(klat(idx(c))) * cos(klon(idx(c))), &
                      cos(klat(idx(c))) * sin(klon(idx(c))), sin(klat(idx(c)))/)
        end do
        total = total + triangle_area(p(:, 1), p(:, 2), p(:, 3)) + &
                triangle_area(p(:, 1), p(:, 3), p(:, 4))
      end do
    end do
  end function block_area

  !> Solid angle of a spherical triangle (Van Oosterom and Strackee, 1983).
  pure function triangle_area(a, b, c) result(omega)
    real(ESMF_KIND_R8), intent(in) :: a(3), b(3), c(3)
    real(ESMF_KIND_R8) :: omega, triple

    triple = a(1) * (b(2) * c(3) - b(3) * c(2)) - a(2) * (b(1) * c(3) - b(3) * c(1)) + &
             a(3) * (b(1) * c(2) - b(2) * c(1))
    omega = 2.0_ESMF_KIND_R8 * atan2(abs(triple), 1.0_ESMF_KIND_R8 + dot_product(a, b) + &
                                     dot_product(b, c) + dot_product(c, a))
  end function triangle_area

  !> Two sets of block dumps hold the same points with the same bits.
  subroutine run_compare(a, b, ok)
    character(len=*), intent(in) :: a, b
    logical, intent(out) :: ok

    real(ESMF_KIND_R8), allocatable :: ref(:, :, :, :), other(:, :, :, :)
    logical, allocatable :: have_ref(:, :, :), have_other(:, :, :)
    integer :: n_a, n_b, shared_a, shared_b, extent_a(3), extent_b(3), n_differ, n_only_one
    character(len=256) :: line

    ok = .false.
    call dump_extent(a, extent_a, n_a)
    call dump_extent(b, extent_b, n_b)
    if (n_a == 0) then
      call say("corner_ring: no "//trim(stem)//"_pet*.bin in "//a)
      return
    else if (n_b == 0) then
      call say("corner_ring: no "//trim(stem)//"_pet*.bin in "//b)
      return
    else if (extent_a(3) /= extent_b(3)) then
      call say("corner_ring: the two runs hold different numbers of components")
      return
    end if
    extent_a = max(extent_a, extent_b)
    allocate(ref(extent_a(3), extent_a(1), extent_a(2), N_TILES), &
             other(extent_a(3), extent_a(1), extent_a(2), N_TILES))
    allocate(have_ref(extent_a(1), extent_a(2), N_TILES), have_other(extent_a(1), extent_a(2), N_TILES))
    call read_dump(a, n_a, ref, have_ref, shared_a)
    call read_dump(b, n_b, other, have_other, shared_b)
    n_only_one = count(have_ref .neqv. have_other)
    n_differ = count(have_ref .and. have_other .and. any(ref /= other, dim=1))
    write(line, '(A,I0,A,I0,A,A,A,I0,A,I0,A,I0,A,I0,A,I0,A,I0,A)') "corner_ring: ", n_a, " and ", &
      n_b, " ", trim(stem), " blocks, ", count(have_ref), " points of ", extent_a(3), &
      " component(s): ", n_differ, " differ, ", n_only_one, " in one run only, ", shared_a, &
      " and ", shared_b, " shared points differ between blocks"
    call say(line)
    ok = n_differ == 0 .and. n_only_one == 0 .and. shared_a == 0 .and. shared_b == 0 .and. &
         count(have_ref) > 0
  end subroutine run_compare

  !> Largest point indices and the component count over a run's block dumps,
  !> and the number of dumps.
  subroutine dump_extent(dir, extent, n_blocks)
    character(len=*), intent(in) :: dir
    integer, intent(out) :: extent(3), n_blocks

    integer :: unit, header(6)
    character(len=ESMF_MAXPATHLEN) :: name

    extent = 0
    n_blocks = 0
    do
      write(name, '(A,A,A,A,I0,A)') dir, "/", trim(stem), "_pet", n_blocks, ".bin"
      open(newunit=unit, file=trim(name), access="stream", form="unformatted", &
        status="old", action="read", iostat=ios)
      if (ios /= 0) exit
      read(unit) header
      close(unit)
      extent = max(extent, (/header(2) + header(4) - 1, header(3) + header(5) - 1, header(6)/))
      n_blocks = n_blocks + 1
    end do
  end subroutine dump_extent

  !> A run's points by component, index and tile; shared counts points two
  !> blocks hold with different bits.
  subroutine read_dump(dir, n_blocks, values, have, shared)
    character(len=*), intent(in) :: dir
    integer, intent(in) :: n_blocks
    real(ESMF_KIND_R8), intent(out) :: values(:, :, :, :)
    logical, intent(out) :: have(:, :, :)
    integer, intent(out) :: shared

    integer :: unit, header(6), p, a, b, i, j, tile, n1, n2
    real(ESMF_KIND_R8), allocatable :: block(:, :, :)
    character(len=ESMF_MAXPATHLEN) :: name

    values = 0.0_ESMF_KIND_R8
    have = .false.
    shared = 0
    do p = 0, n_blocks - 1
      write(name, '(A,A,A,A,I0,A)') dir, "/", trim(stem), "_pet", p, ".bin"
      open(newunit=unit, file=trim(name), access="stream", form="unformatted", &
        status="old", action="read")
      read(unit) header
      tile = header(1)
      n1 = header(4)
      n2 = header(5)
      allocate(block(n1, n2, header(6)))
      read(unit) block
      close(unit)
      do b = 1, n2
        do a = 1, n1
          i = header(2) + a - 1
          j = header(3) + b - 1
          if (have(i, j, tile)) then
            if (any(values(:, i, j, tile) /= block(a, b, :))) shared = shared + 1
          else
            have(i, j, tile) = .true.
            values(:, i, j, tile) = block(a, b, :)
          end if
        end do
      end do
      deallocate(block)
    end do
  end subroutine read_dump

  !> cece_cap_count_open_corners: a corner is open when either coordinate
  !> still holds the marker.
  subroutine run_unit(ok)
    logical, intent(out) :: ok

    real(ESMF_KIND_R8) :: ring(3, 4, 2)
    real(ESMF_KIND_R8), parameter :: marker = huge(1.0_ESMF_KIND_R8)

    ring = 1.0_ESMF_KIND_R8
    ok = cece_cap_count_open_corners(ring) == 0
    ring(3, :, 1) = marker   ! a missing last column: 4 corners, longitude only
    ok = ok .and. cece_cap_count_open_corners(ring) == 4
    ring(3, 4, 2) = marker   ! the same corner in both coordinates counts once
    ok = ok .and. cece_cap_count_open_corners(ring) == 4
    ring(1, 4, 2) = marker   ! latitude only
    ok = ok .and. cece_cap_count_open_corners(ring) == 5
    ring = marker
    ok = ok .and. cece_cap_count_open_corners(ring) == 12
    if (ok) call say("corner_ring: open corners are counted once each")
  end subroutine run_unit

  subroutine int_argument(position, value)
    integer, intent(in) :: position
    integer, intent(out) :: value
    character(len=32) :: text

    value = 0
    call get_command_argument(position, text)
    read(text, *, iostat=ios) value
    if (ios /= 0 .or. value < 1) call finish(.false., "expected a positive integer, got "//trim(text))
  end subroutine int_argument

  !> One line on PET 0's stdout (and in every PET's log).
  subroutine say(text)
    character(len=*), intent(in) :: text

    call ESMF_LogWrite(trim(text), ESMF_LOGMSG_INFO)
    if (local_pet == 0) then
      print '(A)', trim(text)
      flush(6)
    end if
  end subroutine say

  subroutine finish(passed, reason)
    logical, intent(in) :: passed
    character(len=*), intent(in) :: reason
    integer :: ignore

    if (len_trim(reason) > 0) call say("corner_ring: "//trim(reason))
    if (passed) then
      call say("corner_ring: PASS")
      call ESMF_Finalize(rc=ignore)
      stop
    end if
    call say("corner_ring: FAIL")
    call ESMF_Finalize(rc=ignore)
    error stop 1
  end subroutine finish

end program test_cap_corner_ring
