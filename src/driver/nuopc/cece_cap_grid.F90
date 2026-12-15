!> @file cece_cap_grid.F90
!> @brief ESMF parent-grid extraction for the CECE NUOPC cap.
!>
!> The cap must be able to run on any grid a NUOPC parent provides. ESMF
!> coordinate access is Fortran-only, so this module performs the extraction
!> and assembles GLOBAL coordinate arrays across PETs (each PET holds only its
!> DE-local slice; the shared simulation core needs the full arrays). The
!> assembled coordinates are handed to the shared C-ABI facade, which
!> normalizes (longitude wrap, radian conversion), classifies the topology,
!> and validates — the same rules the config-built path runs.
!>
!> Extraction by ESMF source:
!>  - uniform ESMF_Grid with 1-D center coordinates -> rectilinear
!>  - ESMF_Grid with 2-D center coordinates (GRIDSPEC-style) -> curvilinear,
!>    flattened with x fastest to length nx*ny
!>  - ESMF_Mesh -> unstructured, global node coordinates, ny = 1
!> Anything else (non-2-D grid, Cartesian coordSys, 3-D mesh coordinates,
!> factorized coordinate layouts) fails loudly with a diagnostic naming the
!> limitation. There is no fallback to a uniform grid.
!>
!> Surplus PETs (no rows in their DE) contribute zero-count slices; the
!> gathers are collective with zero send counts, which MPI permits, so the
!> assembly never hangs. Slices are placed by global index, so DEs that
!> replicate a coordinate (a grid decomposed in both dimensions) simply write
!> identical values twice.
module cece_cap_grid_mod
  use ESMF
  implicit none
  private

  public :: cece_cap_extract_parent_grid
  public :: cece_cap_extract_local_block
  public :: cece_cap_count_open_corners

  !> Marker of a corner no DE has supplied: the corner-halo field is filled
  !> with it before the halo, and the halo leaves an element without a source
  !> unchanged. No longitude or latitude takes this value.
  real(ESMF_KIND_R8), parameter :: CORNER_WITHOUT_OWNER = huge(1.0_ESMF_KIND_R8)

contains

  !> @brief Extract this PET's DE block of a multi-tile parent ESMF Grid.
  !>
  !> The multi-tile path hands the core no global coordinates at all: each
  !> PET's single DE (a block of one tile) becomes the core's whole local
  !> grid, with the block's true cell corners taken from the grid's CORNER
  !> stagger. Returned arrays are flattened x fastest: centres nx*ny, corners
  !> (nx+1)*(ny+1). tile is the tile the DE lies on (1-based, ESMF_GridGet
  !> localDE/tile), i0/j0 the tile-global index of the block's first cell
  !> (ESMF_DistGridGet minIndexPDe), de the DE's id (0-based).
  !>
  !> The corner ring. ESMF pads the CORNER stagger by one element on a tile's
  !> upper edges only (ESMF_refdoc 32.3.19), so a DE owns the closed
  !> (nx+1) x (ny+1) ring only when it reaches both upper edges of its tile.
  !> Any other DE is missing its last corner row, its last corner column or
  !> both, which are the first row and column of its neighbours. They are
  !> fetched with one ESMF halo of a CORNER-stagger field that has an upper
  !> halo width of one (ESMF_FieldCreate totalUWidth, ESMF_FieldHaloStore,
  !> ESMF_FieldHalo: ESMF_refdoc 27.6.10, 27.6.60, 27.6.58). The parent grid's
  !> own coordinate arrays cannot be haloed (a Grid's total region is its
  !> exclusive region), so the corners are copied into the field first. The
  !> grid must carry the CORNER stagger with ESMF's default padding; any
  !> regDecompPTile with one DE per PET is supported.
  !>
  !> Failures are collective. A check that fails on this PET alone (more or
  !> fewer than one DE, a grid that is not a 2-D spherical grid with 2-D centre
  !> coordinates, no CORNER stagger, a corner without an owner after the halo)
  !> is reduced over the VM before the routine returns, so every PET returns
  !> the error together and none is left waiting in a later collective call.
  !> The PETs that failed log their own reason, the others that they stop with
  !> them. No fallback.
  subroutine cece_cap_extract_local_block(grid, vm, tile_count, tile, i0, j0, nx, ny, &
      is_rad, lon, lat, corner_lon, corner_lat, de, rc)
    type(ESMF_Grid), intent(in)  :: grid
    type(ESMF_VM),   intent(in)  :: vm
    integer,         intent(out) :: tile_count
    integer,         intent(out) :: tile
    integer,         intent(out) :: i0
    integer,         intent(out) :: j0
    integer,         intent(out) :: nx
    integer,         intent(out) :: ny
    integer,         intent(out) :: is_rad
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: corner_lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: corner_lat(:)
    integer,         intent(out) :: de
    integer,         intent(out) :: rc

    integer :: localrc, n_owned, n_open, n_ring
    type(ESMF_Field) :: field
    type(ESMF_RouteHandle) :: handle
    real(ESMF_KIND_R8), pointer :: pklon(:, :), pklat(:, :), pfield(:, :, :)
    real(ESMF_KIND_R8), allocatable :: ring(:, :, :)
    integer :: elb(3), tub(3)
    character(len=700) :: wmsg

    rc = ESMF_SUCCESS
    allocate(corner_lon(0), corner_lat(0))

    ! This PET's block and its own corners; every check in there is local.
    call extract_local_block(grid, tile_count, tile, i0, j0, nx, ny, is_rad, lon, lat, &
      pklon, pklat, de, localrc)
    call collective_gate(vm, localrc /= ESMF_SUCCESS, 'rejected the parent grid', rc)
    if (rc /= ESMF_SUCCESS) return

    ! The corner field with room for the neighbours' corners, holding this DE's own.
    call fill_corner_field(grid, pklon, pklat, field, pfield, elb, tub, localrc)
    call collective_gate(vm, localrc /= ESMF_SUCCESS, 'could not build the corner-halo field', rc)
    if (rc /= ESMF_SUCCESS) return

    ! Collective: every PET is here, and fails or succeeds with the others.
    call ESMF_FieldHaloStore(field, routehandle=handle, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return
    call ESMF_FieldHalo(field, routehandle=handle, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return
    call ESMF_FieldHaloRelease(routehandle=handle, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return

    ! The ring: (nx+1) x (ny+1) from the exclusive lower bound. Whatever the
    ! halo put beyond it (the extra element of a DE on a tile's upper edge,
    ! filled from another tile) is not read.
    allocate(ring(nx + 1, ny + 1, 2))
    ring = CORNER_WITHOUT_OWNER
    ring(1:min(nx + 1, tub(1) - elb(1) + 1), 1:min(ny + 1, tub(2) - elb(2) + 1), :) = &
      pfield(elb(1):min(elb(1) + nx, tub(1)), elb(2):min(elb(2) + ny, tub(2)), :)
    n_ring = (nx + 1) * (ny + 1)
    n_open = cece_cap_count_open_corners(ring)
    n_owned = min(size(pklon, 1), nx + 1) * min(size(pklon, 2), ny + 1)
    call ESMF_FieldDestroy(field, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return
    if (n_open > 0) then
      write(wmsg, '(A,I0,A,I0,A,I0,A,I0,A,I0,A)') '[CapGrid] DE on tile ', tile, &
        ' owns an open corner ring after the corner halo (', n_open, ' of ', n_ring, &
        ' corners of its ', nx, 'x', ny, ' cells have no owner): the parent grid must carry'// &
        ' the CORNER stagger with the default padding (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=localrc)
    end if
    call collective_gate(vm, n_open > 0, 'hold an open corner ring', rc)
    if (rc /= ESMF_SUCCESS) return

    write(wmsg, '(A,I0,A,I0,A)') '[CapGrid] corner ring: ', n_owned, ' corners owned, ', &
      n_ring - n_owned, ' from neighbouring DEs'
    call ESMF_LogWrite(trim(wmsg), ESMF_LOGMSG_INFO)

    deallocate(corner_lon, corner_lat)
    allocate(corner_lon(n_ring), corner_lat(n_ring))
    ! Fortran memory order is x fastest: the flattened layout the core expects.
    corner_lon = reshape(ring(:, :, 1), [n_ring])
    corner_lat = reshape(ring(:, :, 2), [n_ring])
  end subroutine cece_cap_extract_local_block

  !> @brief Number of corners of a ring that no DE supplied.
  !>
  !> ring is (nx+1) x (ny+1) x 2 (longitude, latitude). A corner counts as
  !> open when either coordinate still holds the marker the corner field was
  !> filled with before the halo: ESMF leaves a halo element without a source
  !> element unchanged (ESMF_refdoc 27.6.60).
  pure integer function cece_cap_count_open_corners(ring) result(n_open)
    real(ESMF_KIND_R8), intent(in) :: ring(:, :, :)

    n_open = count(any(ring == CORNER_WITHOUT_OWNER, dim=3))
  end function cece_cap_count_open_corners

  !> @brief Turn one PET's failure into every PET's failure.
  !>
  !> Collective over vm. When any PET reports local_failed, rc is ESMF_FAILURE
  !> on all of them; a PET that did not fail itself logs how many did. context
  !> completes the sentence "<n> PET(s) <context>".
  subroutine collective_gate(vm, local_failed, context, rc)
    type(ESMF_VM),    intent(in)  :: vm
    logical,          intent(in)  :: local_failed
    character(len=*), intent(in)  :: context
    integer,          intent(out) :: rc

    integer :: localrc
    integer(ESMF_KIND_I4) :: flag(1), failed
    character(len=300) :: wmsg

    rc = ESMF_SUCCESS
    flag(1) = merge(1, 0, local_failed)
    call ESMF_VMAllFullReduce(vm, flag, failed, 1, ESMF_REDUCE_SUM, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return
    if (failed == 0) return
    if (local_failed) then
      rc = ESMF_FAILURE
      return
    end if
    write(wmsg, '(A,I0,A)') '[CapGrid] ', failed, ' PET(s) '//context// &
      '; this PET stops with them (see their logs; no fallback).'
    call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
      line=__LINE__, file=__FILE__, rcToReturn=rc)
  end subroutine collective_gate

  !> @brief A CORNER-stagger field holding this DE's own corner coordinates.
  !>
  !> The field has two ungridded components (longitude, latitude) and an upper
  !> halo width of one in both gridded dimensions. Its whole local allocation
  !> is first set to CORNER_WITHOUT_OWNER, then the DE's exclusive region is
  !> filled from the grid's corner arrays, matched by offset from each array's
  !> own lower bound. elb is the exclusive lower bound and tub the total upper
  !> bound of pfield. Every failure here is local to the PET.
  subroutine fill_corner_field(grid, pklon, pklat, field, pfield, elb, tub, rc)
    type(ESMF_Grid),             intent(in)  :: grid
    real(ESMF_KIND_R8), pointer              :: pklon(:, :), pklat(:, :)
    type(ESMF_Field),            intent(out) :: field
    real(ESMF_KIND_R8), pointer              :: pfield(:, :, :)
    integer,                     intent(out) :: elb(3)
    integer,                     intent(out) :: tub(3)
    integer,                     intent(out) :: rc

    integer :: localrc, eub(3), kx, ky
    character(len=300) :: wmsg

    rc = ESMF_SUCCESS
    nullify(pfield)
    elb = 0
    tub = 0
    field = ESMF_FieldCreate(grid, typekind=ESMF_TYPEKIND_R8, &
      staggerloc=ESMF_STAGGERLOC_CORNER, ungriddedLBound=(/1/), ungriddedUBound=(/2/), &
      totalUWidth=(/1, 1/), name='cece_corner_ring', rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return
    call ESMF_FieldGet(field, localDe=0, farrayPtr=pfield, exclusiveLBound=elb, &
      exclusiveUBound=eub, totalUBound=tub, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__, rcToReturn=rc)) return
    kx = size(pklon, 1)
    ky = size(pklon, 2)
    if (eub(1) - elb(1) + 1 /= kx .or. eub(2) - elb(2) + 1 /= ky .or. &
        size(pklat, 1) /= kx .or. size(pklat, 2) /= ky) then
      write(wmsg, '(A,I0,A,I0,A,I0,A,I0,A)') '[CapGrid] The corner-halo field owns ', &
        eub(1) - elb(1) + 1, 'x', eub(2) - elb(2) + 1, ' corners on this DE but the grid ', &
        kx, 'x', ky, ' (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    pfield = CORNER_WITHOUT_OWNER
    pfield(elb(1):eub(1), elb(2):eub(2), 1) = pklon
    pfield(elb(1):eub(1), elb(2):eub(2), 2) = pklat
  end subroutine fill_corner_field

  !> @brief The local part of cece_cap_extract_local_block: this PET's DE,
  !> its centre coordinates and pointers to the corners it owns.
  !>
  !> Nothing here is collective. pklon/pklat point at the grid's own CORNER
  !> coordinate arrays of the local DE (nx or nx+1 by ny or ny+1 elements).
  subroutine extract_local_block(grid, tile_count, tile, i0, j0, nx, ny, is_rad, lon, lat, &
      pklon, pklat, de, rc)
    type(ESMF_Grid), intent(in)  :: grid
    integer,         intent(out) :: tile_count
    integer,         intent(out) :: tile
    integer,         intent(out) :: i0
    integer,         intent(out) :: j0
    integer,         intent(out) :: nx
    integer,         intent(out) :: ny
    integer,         intent(out) :: is_rad
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    real(ESMF_KIND_R8), pointer  :: pklon(:, :), pklat(:, :)
    integer,         intent(out) :: de
    integer,         intent(out) :: rc

    integer :: localrc, dim_count, local_de_count, de_count
    type(ESMF_CoordSys_Flag) :: cs
    type(ESMF_DistGrid) :: distgrid
    logical :: corners_present
    integer, allocatable :: min_pde(:, :), local_de_to_de(:)
    real(ESMF_KIND_R8), pointer :: pclon(:, :), pclat(:, :)
    character(len=700) :: wmsg

    rc = ESMF_SUCCESS
    tile_count = 0
    de = -1
    tile = 0
    i0 = 0
    j0 = 0
    nx = 0
    ny = 0
    is_rad = 0
    allocate(lon(0), lat(0))
    nullify(pklon, pklat)

    call ESMF_GridGet(grid, dimCount=dim_count, coordSys=cs, tileCount=tile_count, &
      localDECount=local_de_count, distgrid=distgrid, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    if (dim_count /= 2) then
      write(wmsg, '(A,I0,A)') '[CapGrid] Parent ESMF Grid has dimCount=', dim_count, &
        '; the host-block path supports only 2-D grids (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    if (local_de_count /= 1) then
      write(wmsg, '(A,I0,A)') '[CapGrid] This PET holds ', local_de_count, &
        ' DEs of the parent grid; the host-block path needs exactly one DE per PET (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    if (cs == ESMF_COORDSYS_SPH_RAD) then
      is_rad = 1
    else if (cs == ESMF_COORDSYS_SPH_DEG) then
      is_rad = 0
    else
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] Parent ESMF Grid uses a Cartesian (or unrecognized)'// &
        ' coordinate system; CECE requires lat/lon on the sphere (no fallback).', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if

    ! The DE's tile and its tile-global origin (ESMF_refdoc 32.6.37, 37.6.15).
    call ESMF_GridGet(grid, localDE=0, tile=tile, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    call ESMF_DistGridGet(distgrid, deCount=de_count, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    allocate(min_pde(dim_count, de_count), local_de_to_de(0:0))
    call ESMF_DistGridGet(distgrid, minIndexPDe=min_pde, localDeToDeMap=local_de_to_de, &
      rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    de = local_de_to_de(0)
    i0 = min_pde(1, de + 1)
    j0 = min_pde(2, de + 1)

    ! Centres: 2-D coordinate arrays of the local DE (ESMF_refdoc 32.6.41).
    nullify(pclon, pclat)
    call ESMF_GridGetCoord(grid, coordDim=1, staggerLoc=ESMF_STAGGERLOC_CENTER, &
      localDE=0, farrayPtr=pclon, rc=localrc)
    if (localrc /= ESMF_SUCCESS) then
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] The parent grid has no 2-D centre longitude array on this DE;'// &
        ' the host-block path supports curvilinear centre coordinates only (no fallback).', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    call ESMF_GridGetCoord(grid, coordDim=2, staggerLoc=ESMF_STAGGERLOC_CENTER, &
      localDE=0, farrayPtr=pclat, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    nx = size(pclon, 1)
    ny = size(pclon, 2)
    if (nx <= 0 .or. ny <= 0 .or. size(pclat, 1) /= nx .or. size(pclat, 2) /= ny) then
      write(wmsg, '(A,I0,A,I0,A,I0,A,I0,A)') &
        '[CapGrid] Centre coordinate blocks disagree on this DE: lon ', nx, 'x', ny, &
        ', lat ', size(pclat, 1), 'x', size(pclat, 2), ' (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if

    ! Corners: the CORNER stagger must exist; the ring is closed by the caller.
    call ESMF_GridGetCoord(grid, staggerloc=ESMF_STAGGERLOC_CORNER, &
      isPresent=corners_present, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    if (.not. corners_present) then
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] The parent grid carries no CORNER stagger coordinates; the'// &
        ' host-block path needs the true cell corners (create the grid with'// &
        ' staggerLocList CENTER and CORNER; no fallback).', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    call ESMF_GridGetCoord(grid, coordDim=1, staggerLoc=ESMF_STAGGERLOC_CORNER, &
      localDE=0, farrayPtr=pklon, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    call ESMF_GridGetCoord(grid, coordDim=2, staggerLoc=ESMF_STAGGERLOC_CORNER, &
      localDE=0, farrayPtr=pklat, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    if (size(pklat, 1) /= size(pklon, 1) .or. size(pklat, 2) /= size(pklon, 2)) then
      write(wmsg, '(A,I0,A,I0,A,I0,A,I0,A)') &
        '[CapGrid] Corner coordinate blocks disagree on this DE: lon ', size(pklon, 1), 'x', &
        size(pklon, 2), ', lat ', size(pklat, 1), 'x', size(pklat, 2), ' (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if

    deallocate(lon, lat)
    allocate(lon(nx*ny), lat(nx*ny))
    ! Fortran memory order is x fastest: the flattened layout the core expects.
    lon = reshape(pclon, [nx*ny])
    lat = reshape(pclat, [nx*ny])
  end subroutine extract_local_block

  !> @brief Extract the GLOBAL coordinate arrays of a parent ESMF Grid or Mesh.
  !>
  !> Exactly one of @p grid / @p mesh must be provided (the cap queries
  !> gridIsPresent / meshIsPresent and passes the present object). On success
  !> nx/ny describe the grid (ny == 1 for meshes; 2-D coordinate grids keep
  !> their true nx, ny with flattened coordinates), is_rad is 1 when the ESMF
  !> object declares spherical coordinates in radians, and lon/lat carry the
  !> assembled global coordinates. On failure rc /= ESMF_SUCCESS with a named
  !> diagnostic and zero-sized lon/lat.
  subroutine cece_cap_extract_parent_grid(grid, mesh, vm, nx, ny, is_rad, lon, lat, rc)
    type(ESMF_Grid), intent(in), optional  :: grid
    type(ESMF_Mesh), intent(in), optional  :: mesh
    type(ESMF_VM),   intent(in)            :: vm
    integer,         intent(out)           :: nx
    integer,         intent(out)           :: ny
    integer,         intent(out)           :: is_rad
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    integer,         intent(out)           :: rc

    integer :: localrc
    logical :: have_grid, have_mesh

    have_grid = present(grid)
    have_mesh = present(mesh)

    rc = ESMF_SUCCESS
    nx = 0
    ny = 0
    is_rad = 0
    allocate(lon(0), lat(0))

    if (have_grid .and. have_mesh) then
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] Both an ESMF Grid and an ESMF Mesh were provided;'// &
        ' the cap cannot choose between them.', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    if (.not. have_grid .and. .not. have_mesh) then
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] No parent ESMF Grid or Mesh supplied for grid extraction.', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if

    localrc = ESMF_SUCCESS
    if (have_grid) then
      call extract_from_grid(grid, vm, nx, ny, is_rad, lon, lat, localrc)
    else
      call extract_from_mesh(mesh, vm, nx, ny, is_rad, lon, lat, localrc)
    end if

    if (localrc /= ESMF_SUCCESS) then
      nx = 0
      ny = 0
      is_rad = 0
      allocate(lon(0), lat(0))
      rc = ESMF_FAILURE
    end if
  end subroutine cece_cap_extract_parent_grid

  !> @brief Assemble global coordinates from a 2-D ESMF Grid. The coordinate
  !> rank (1-D rectilinear vs 2-D curvilinear) is read from the center
  !> coordinate Arrays.
  subroutine extract_from_grid(grid, vm, nx, ny, is_rad, lon, lat, rc)
    type(ESMF_Grid), intent(in)  :: grid
    type(ESMF_VM),   intent(in)  :: vm
    integer,         intent(out) :: nx
    integer,         intent(out) :: ny
    integer,         intent(out) :: is_rad
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    integer,         intent(out) :: rc

    integer :: localrc
    integer :: dimCount, gmax(2), cdc(2), i
    type(ESMF_CoordSys_Flag) :: cs
    type(ESMF_Array) :: carr
    integer :: cdc1, cdc2
    character(len=700) :: wmsg

    rc = ESMF_SUCCESS

    call ESMF_GridGet(grid, dimCount=dimCount, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    call ESMF_GridGet(grid, coordSys=cs, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    call ESMF_GridGet(grid, tile=1, staggerloc=ESMF_STAGGERLOC_CENTER, &
      maxIndex=gmax, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    ! Coordinate-array rank (rectilinear 1-D vs curvilinear 2-D) is read
    ! from the center coordinate Arrays themselves: ESMF 8.9 does not
    ! expose coordDimCount through ESMF_GridGet, so the Array objects are
    ! fetched and queried for their rank.
    do i = 1, 2
      call ESMF_GridGetCoord(grid, coordDim=i, &
        staggerLoc=ESMF_STAGGERLOC_CENTER, array=carr, rc=localrc)
      if (localrc /= ESMF_SUCCESS) then
        write(wmsg, '(A,I0,A,I0)') '[CapGrid] ESMF_GridGetCoord(dim=', i, &
          ') center coordinate array is unavailable on the parent grid rc=', localrc
        call ESMF_LogSetError(rcToCheck=localrc, msg=trim(wmsg), &
          line=__LINE__, file=__FILE__, rcToReturn=rc)
        return
      end if
      call ESMF_ArrayGet(carr, rank=cdc(i), rc=localrc)
      if (localrc /= ESMF_SUCCESS) then
        write(wmsg, '(A,I0,A,I0)') '[CapGrid] ESMF_ArrayGet(rank) failed for', &
          ' coordinate dim ', i, ' rc=', localrc
        call ESMF_LogSetError(rcToCheck=localrc, msg=trim(wmsg), &
          line=__LINE__, file=__FILE__, rcToReturn=rc)
        return
      end if
      ! NOTE: carr is a reference to the grid's own internal coordinate
      ! Array (ESMF_GridGetCoord's array= variant hands back the stored
      ! pointer, it does not allocate a copy). The grid owns it and frees it
      ! with itself, so the cap must NOT destroy it here.
    end do
    cdc1 = cdc(1)
    cdc2 = cdc(2)
    if (dimCount /= 2) then
      write(wmsg, '(A,I0)') '[CapGrid] Parent ESMF Grid has dimCount=', dimCount, &
        '; CECE supports only 2-D grids (unsupported topology, no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    if (cs == ESMF_COORDSYS_SPH_RAD) then
      is_rad = 1
    else if (cs == ESMF_COORDSYS_SPH_DEG) then
      is_rad = 0
    else
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] Parent ESMF Grid uses a Cartesian (or unrecognized)'// &
        ' coordinate system; CECE requires lat/lon on the sphere'// &
        ' (unsupported grid type, no fallback).', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if

    nx = gmax(1)
    ny = gmax(2)

    if (cdc1 == 1 .and. cdc2 == 1) then
      call gather_rectilinear(grid, vm, nx, ny, lon, lat, localrc)
    else if (cdc1 == 2 .and. cdc2 == 2) then
      call gather_curvilinear(grid, vm, nx, ny, lon, lat, localrc)
    else
      write(wmsg, '(A,I0,A,I0)') '[CapGrid] Parent ESMF Grid coordinate arrays', &
        ' have ranks (', cdc1, ',', cdc2, '); CECE supports only 1-D', &
        ' (rectilinear) or 2-D (curvilinear) center coordinates (no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    if (localrc /= ESMF_SUCCESS) then
      rc = ESMF_FAILURE
    end if
  end subroutine extract_from_grid

  !> @brief Gather 1-D lon/lat coordinate slices into global arrays.
  !> Each PET exchanges its (global start, count) pair, then all coordinate
  !> values are assembled by placement at the global start index.
  !>
  !> Memory: ESMF_VMAllGatherV delivers the full coordinate vector to every
  !> PET (this is a replication, not a gather onto one rank), so each PET
  !> transiently holds send + receive buffers of O(nx) and O(ny) doubles —
  !> the same layout as the global arrays the facade needs anyway. Even at
  !> extreme resolutions this is tiny next to the per-PET field storage
  !> (nx*ny*nz), because 1-D coordinates scale with the grid's linear
  !> dimensions, not its area.
  subroutine gather_rectilinear(grid, vm, nx, ny, lon, lat, rc)
    type(ESMF_Grid), intent(in)  :: grid
    type(ESMF_VM),   intent(in)  :: vm
    integer,         intent(in)  :: nx
    integer,         intent(in)  :: ny
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    integer,         intent(out) :: rc

    integer :: localrc, petCount, p, i
    integer :: lbnd(2), ubnd(2)
    integer :: local_count
    real(ESMF_KIND_R8), pointer :: ptr(:)
    integer, allocatable :: meta(:)     ! 2 per PET: start, count
    integer, allocatable :: counts(:), offsets(:)
    real(ESMF_KIND_R8), allocatable :: sendbuf(:), recvbuf(:)
    integer :: start_p, count_p
    character(len=700) :: wmsg

    rc = ESMF_SUCCESS
    call ESMF_VMGet(vm, petCount=petCount, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if

    allocate(lon(nx), lat(ny))
    lon = 0.0d0
    lat = 0.0d0
    allocate(meta(0:2*petCount-1), counts(0:petCount-1), offsets(0:petCount-1))

    do i = 1, 2
      nullify(ptr)
      call ESMF_GridGetCoord(grid, coordDim=i, localDE=0, &
        staggerLoc=ESMF_STAGGERLOC_CENTER, &
        computationalLBound=lbnd, computationalUBound=ubnd, &
        farrayPtr=ptr, rc=localrc)
      if (localrc /= ESMF_SUCCESS) then
        write(wmsg, '(A,I0,A,I0)') '[CapGrid] ESMF_GridGetCoord(dim=', i, &
          ') failed for a rectilinear parent grid rc=', localrc
        call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
          line=__LINE__, file=__FILE__, rcToReturn=rc)
        return
      end if
      local_count = ubnd(1) - lbnd(1) + 1
      if (local_count < 0) local_count = 0

      call exchange_int_meta(vm, (/lbnd(1), local_count/), meta, localrc)
      if (localrc /= ESMF_SUCCESS) then
        rc = ESMF_FAILURE
        return
      end if

      allocate(sendbuf(0:max(local_count, 0)-1))
      if (local_count > 0) sendbuf(0:local_count-1) = ptr(lbnd(1):ubnd(1))

      do p = 0, petCount-1
        counts(p) = meta(2*p+1)
      end do
      offsets(0) = 0
      do p = 1, petCount-1
        offsets(p) = offsets(p-1) + counts(p-1)
      end do

      allocate(recvbuf(0:max(sum(counts), 0)-1))
      call ESMF_VMAllGatherV(vm, sendData=sendbuf, sendCount=local_count, &
        recvData=recvbuf, recvCounts=counts, recvOffsets=offsets, rc=localrc)
      if (localrc /= ESMF_SUCCESS) then
        deallocate(sendbuf, recvbuf)
        rc = ESMF_FAILURE
        return
      end if
      do p = 0, petCount-1
        start_p = meta(2*p+0)
        count_p = meta(2*p+1)
        if (count_p > 0) then
          if (i == 1) then
            lon(start_p:start_p+count_p-1) = &
              recvbuf(offsets(p):offsets(p)+count_p-1)
          else
            lat(start_p:start_p+count_p-1) = &
              recvbuf(offsets(p):offsets(p)+count_p-1)
          end if
        end if
      end do
      deallocate(sendbuf, recvbuf)
    end do
  end subroutine gather_rectilinear

  !> @brief Gather 2-D lon/lat coordinate blocks into flattened global arrays
  !> (x fastest), matching the C++ curvilinear convention. Each PET exchanges
  !> (i0, j0, ix, jy) — the global origin and shape of its computational
  !> block — so placement is exact regardless of DE decomposition.
  !>
  !> Memory: like the rectilinear path, ESMF_VMAllGatherV replicates the full
  !> coordinate set onto every PET (not onto a single rank), here O(nx*ny)
  !> doubles per coordinate. That is the size the shared facade's GridSpec
  !> must hold globally anyway; the transient send/receive buffers are the
  !> only extra cost, and they are released when the gather returns.
  subroutine gather_curvilinear(grid, vm, nx, ny, lon, lat, rc)
    type(ESMF_Grid), intent(in)  :: grid
    type(ESMF_VM),   intent(in)  :: vm
    integer,         intent(in)  :: nx
    integer,         intent(in)  :: ny
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    integer,         intent(out) :: rc

    integer :: localrc, petCount, p, i, gi, gj
    integer :: lbnd(2), ubnd(2)
    integer :: local_ix, local_jy, local_count
    real(ESMF_KIND_R8), pointer :: ptr(:,:)
    integer, allocatable :: meta(:)     ! 4 per PET: i0, j0, ix, jy
    integer, allocatable :: counts(:), offsets(:)
    real(ESMF_KIND_R8), allocatable :: sendbuf(:), recvbuf(:)
    integer :: i0, j0, ix, jy, src
    character(len=700) :: wmsg

    rc = ESMF_SUCCESS
    call ESMF_VMGet(vm, petCount=petCount, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if

    allocate(lon(nx*ny), lat(nx*ny))
    lon = 0.0d0
    lat = 0.0d0
    allocate(meta(0:4*petCount-1), counts(0:petCount-1), offsets(0:petCount-1))

    do i = 1, 2
      nullify(ptr)
      call ESMF_GridGetCoord(grid, coordDim=i, localDE=0, &
        staggerLoc=ESMF_STAGGERLOC_CENTER, &
        computationalLBound=lbnd, computationalUBound=ubnd, &
        farrayPtr=ptr, rc=localrc)
      if (localrc /= ESMF_SUCCESS) then
        write(wmsg, '(A,I0,A,I0)') '[CapGrid] ESMF_GridGetCoord(dim=', i, &
          ') failed for a curvilinear parent grid rc=', localrc
        call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
          line=__LINE__, file=__FILE__, rcToReturn=rc)
        return
      end if
      local_ix = ubnd(1) - lbnd(1) + 1
      local_jy = ubnd(2) - lbnd(2) + 1
      if (local_ix < 0 .or. local_jy < 0) then
        local_ix = 0
        local_jy = 0
      end if
      local_count = local_ix * local_jy

      call exchange_int_meta(vm, (/lbnd(1), lbnd(2), local_ix, local_jy/), meta, localrc)
      if (localrc /= ESMF_SUCCESS) then
        rc = ESMF_FAILURE
        return
      end if

      allocate(sendbuf(0:max(local_count, 0)-1))
      if (local_count > 0) then
        ! Fortran pointer memory order is x-fastest: matches the flattened
        ! curvilinear convention expected by the shared C++ grid code.
        sendbuf(0:local_count-1) = &
          reshape(ptr(lbnd(1):ubnd(1), lbnd(2):ubnd(2)), [local_count])
      end if

      do p = 0, petCount-1
        counts(p) = meta(4*p+2) * meta(4*p+3)
      end do
      offsets(0) = 0
      do p = 1, petCount-1
        offsets(p) = offsets(p-1) + counts(p-1)
      end do

      allocate(recvbuf(0:max(sum(counts), 0)-1))
      call ESMF_VMAllGatherV(vm, sendData=sendbuf, sendCount=local_count, &
        recvData=recvbuf, recvCounts=counts, recvOffsets=offsets, rc=localrc)
      if (localrc /= ESMF_SUCCESS) then
        deallocate(sendbuf, recvbuf)
        rc = ESMF_FAILURE
        return
      end if

      do p = 0, petCount-1
        i0 = meta(4*p+0)
        j0 = meta(4*p+1)
        ix = meta(4*p+2)
        jy = meta(4*p+3)
        do gj = 0, jy-1
          do gi = 0, ix-1
            src = offsets(p) + gj*ix + gi
            ! flattened x-fastest global index (1-based output)
            if (i == 1) then
              lon(((j0-1)+gj)*nx + ((i0-1)+gi) + 1) = recvbuf(src)
            else
              lat(((j0-1)+gj)*nx + ((i0-1)+gi) + 1) = recvbuf(src)
            end if
          end do
        end do
      end do
      deallocate(sendbuf, recvbuf)
    end do
  end subroutine gather_curvilinear

  !> @brief Assemble global node coordinates from an ESMF Mesh (unstructured).
  !> ESMF_MeshGet returns the full node set replicated on every PET, so no
  !> cross-PET assembly is needed for meshes.
  subroutine extract_from_mesh(mesh, vm, nx, ny, is_rad, lon, lat, rc)
    type(ESMF_Mesh), intent(in)  :: mesh
    type(ESMF_VM),   intent(in)  :: vm
    integer,         intent(out) :: nx
    integer,         intent(out) :: ny
    integer,         intent(out) :: is_rad
    real(ESMF_KIND_R8), allocatable, intent(out) :: lon(:)
    real(ESMF_KIND_R8), allocatable, intent(out) :: lat(:)
    integer,         intent(out) :: rc

    integer :: localrc, sdim, nodeCount, k
    type(ESMF_CoordSys_Flag) :: cs
    integer, allocatable :: ids(:)
    real(ESMF_KIND_R8), allocatable :: coords(:)
    character(len=700) :: wmsg

    rc = ESMF_SUCCESS

    call ESMF_MeshGet(mesh, spatialDim=sdim, coordSys=cs, nodeCount=nodeCount, &
      rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    if (sdim /= 2) then
      write(wmsg, '(A,I0)') '[CapGrid] Parent ESMF Mesh has spatialDim=', sdim, &
        '; CECE supports only 2-D (lat/lon) meshes (unsupported mesh type, no fallback).'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    if (cs == ESMF_COORDSYS_SPH_RAD) then
      is_rad = 1
    else if (cs == ESMF_COORDSYS_SPH_DEG) then
      is_rad = 0
    else
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, &
        msg='[CapGrid] Parent ESMF Mesh uses a Cartesian (or unrecognized)'// &
        ' coordinate system; CECE requires lat/lon on the sphere'// &
        ' (unsupported mesh type, no fallback).', &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if

    nx = nodeCount
    ny = 1
    allocate(lon(max(nx, 0)), lat(max(nx, 0)))
    if (nx <= 0) return
    lon = 0.0d0
    lat = 0.0d0

    allocate(ids(nodeCount), coords(2*nodeCount))
    call ESMF_MeshGet(mesh, nodeIds=ids, nodeCoords=coords, rc=localrc)
    if (ESMF_LogFoundError(rcToCheck=localrc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) then
      rc = ESMF_FAILURE
      return
    end if
    do k = 1, nodeCount
      if (ids(k) < 1 .or. ids(k) > nx) then
        write(wmsg, '(A,I0)') '[CapGrid] Mesh node id out of range: ', ids(k)
        call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
          line=__LINE__, file=__FILE__, rcToReturn=rc)
        return
      end if
      lon(ids(k)) = coords(2*k-1)
      lat(ids(k)) = coords(2*k)
    end do
  end subroutine extract_from_mesh

  !> @brief AllGather a fixed-size integer metadata vector on every PET.
  !> @p recv_all uses the ESMF VM-collective 0-based layout: PET p's values
  !> land in recv_all(n*p : n*(p+1)-1).
  subroutine exchange_int_meta(vm, send_vals, recv_all, rc)
    type(ESMF_VM), intent(in)  :: vm
    integer, intent(in)        :: send_vals(:)
    integer, intent(out)       :: recv_all(0:)
    integer, intent(out)       :: rc

    integer :: localrc, petCount, n
    character(len=700) :: wmsg

    call ESMF_VMGet(vm, petCount=petCount, rc=localrc)
    if (localrc /= ESMF_SUCCESS) then
      rc = localrc
      return
    end if
    n = size(send_vals)
    if (size(recv_all) < n*petCount) then
      wmsg = '[CapGrid] internal gather buffer too small'
      call ESMF_LogSetError(rcToCheck=ESMF_FAILURE, msg=trim(wmsg), &
        line=__LINE__, file=__FILE__, rcToReturn=rc)
      return
    end if
    call ESMF_VMAllGather(vm, sendData=send_vals, recvData=recv_all, count=n, &
      rc=localrc)
    if (localrc /= ESMF_SUCCESS) then
      rc = localrc
      return
    end if
    rc = ESMF_SUCCESS
  end subroutine exchange_int_meta

end module cece_cap_grid_mod
