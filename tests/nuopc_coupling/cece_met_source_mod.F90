!> @file cece_met_source_mod.F90
!> @brief Minimal NUOPC Model peer that supplies a constant meteorology field
!> to CECE, for the import-coupling integration test.
!>
!> The met source is the provider side of a met-source -> CECE connection. It
!> owns a uniform latitude-longitude grid matching the coupled fixture and
!> advertises one export (air temperature) offering its own geometry
!> ("will provide") with reference sharing requested on its side. Because the
!> grid geometry and row decomposition are identical to CECE's, the NUOPC
!> Connector aliases this export's storage directly into CECE's import
!> (no FieldBundle, so no regrid and no coordinate interpolation).
!>
!> Each Advance fills the export field's own storage with a constant value
!> through its farrayPtr. The export timestamp is left to the framework default
!> (step end); the run sequence runs the met -> CECE connector before this
!> component advances, so CECE receives the previous step-end stamp, which
!> equals its own step start and satisfies the default import-time check.
!>
!> The grid geometry mirrors the coupled fixture (a 72x36 global regular
!> lat-lon) and the decomposition splits latitude rows across PETs the same
!> way CECE's bands do, so the two components share identical data
!> distributions at any PET count — the precondition for reference sharing.
module cece_met_source_mod

  use ESMF
  use NUOPC
  use NUOPC_Model, modelSS => SetServices
  use NUOPC_Model, only: &
    label_Advertise, &
    label_RealizeProvided, &
    model_label_Advance => label_Advance, &
    model_label_Finalize => label_Finalize

  implicit none

  private

  public :: CECE_MET_SOURCE_SetServices
  public :: met_source_set_value, met_source_set_hostgeom, met_source_set_hostgeom_decomp
  public :: met_source_host_field

  !> @brief Standard name, state-item name, and units of the single export.
  character(len=*), parameter :: g_std_name = "air_temperature"
  character(len=*), parameter :: g_item_name = "temperature"
  character(len=*), parameter :: g_units = "K"

  !> @brief Host-geometry mode ("" = off, "uniform" or "cubed"). In this mode
  !> the component plays the host of CECE_SetHostGeometry: instead of the met
  !> export it realizes one rank-4 tracer field (two ungridded dimensions, the
  !> shape of a host model's tracer array) on its own grid, and CECE takes its
  !> export grid from that field. "uniform" is the fixture's lat-lon grid;
  !> "cubed" is a six-tile cubed sphere with CENTER and CORNER coordinates and
  !> one DE per tile, which needs six PETs.
  character(len=16), save :: g_hostgeom = ""

  !> @brief Name (standard name and state item) of the host-geometry field.
  character(len=*), parameter :: met_source_host_field = "inst_tracer_mass_frac"

  !> @brief Tile size of the "cubed" host grid and the tracer field's ungridded extents.
  integer, parameter :: g_cubed_tile_size = 8

  !> @brief DEs per tile of the cubed host grid along i and j (run on six times
  !> their product PETs). 1 x 1 gives every DE its whole corner ring; any other
  !> layout makes the cap fetch part of it through the corner halo.
  integer, save :: g_cubed_decomp(2) = 1
  integer, parameter :: g_host_levels = 2
  integer, parameter :: g_host_tracers = 3

  !> @brief Constant value written into the export field every Advance.
  real(esmf_kind_r8), save :: g_value = 310.0_esmf_kind_r8

  !> @brief Uniform grid geometry mirroring the coupled fixture. Longitude is
  !> whole; latitude is split into one balanced tile per PET, matching the
  !> row-band decomposition CECE uses so the connector copy needs no remap.
  integer, save :: g_nx = 72
  integer, save :: g_ny = 36
  real(esmf_kind_r8), save :: g_lon_min = -180.0_esmf_kind_r8
  real(esmf_kind_r8), save :: g_lon_max = 180.0_esmf_kind_r8
  real(esmf_kind_r8), save :: g_lat_min = -90.0_esmf_kind_r8
  real(esmf_kind_r8), save :: g_lat_max = 90.0_esmf_kind_r8

  !> @brief Monotonic Advance counter, used only to label the log message.
  integer, save :: g_step = 0

contains

  !> @brief Override the constant forcing value (default 310 K).
  subroutine met_source_set_value(value)
    real(esmf_kind_r8), intent(in) :: value
    g_value = value
  end subroutine met_source_set_value

  !> @brief Select the host-geometry mode ("uniform" or "cubed"; "" turns it off).
  subroutine met_source_set_hostgeom(kind)
    character(len=*), intent(in) :: kind
    g_hostgeom = kind
  end subroutine met_source_set_hostgeom

  !> @brief Set the per-tile decomposition of the cubed host grid.
  subroutine met_source_set_hostgeom_decomp(de_i, de_j)
    integer, intent(in) :: de_i, de_j
    g_cubed_decomp = (/de_i, de_j/)
  end subroutine met_source_set_hostgeom_decomp

  !> @brief SetServices for the met source component.
  subroutine CECE_MET_SOURCE_SetServices(gcomp, rc)
    type(ESMF_GridComp) :: gcomp
    integer, intent(out) :: rc

    rc = ESMF_SUCCESS

    call NUOPC_CompDerive(gcomp, modelSS, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    call NUOPC_CompSpecialize(gcomp, specLabel=label_Advertise, &
      specRoutine=Advertise, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    ! The met source only provides an export; it owns the geometry, so the
    ! field is realized in the provided phase on its own grid.
    call NUOPC_CompSpecialize(gcomp, specLabel=label_RealizeProvided, &
      specRoutine=RealizeProvided, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    call NUOPC_CompSpecialize(gcomp, specLabel=model_label_Advance, &
      specRoutine=Advance, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    ! The export timestamp is left to the framework default (step-end), and no
    ! TimestampExport specialization is registered. The run sequence executes
    ! the met -> CECE connector BEFORE this component advances, so CECE reads
    ! the met source's PREVIOUS step-end stamp, which equals CECE's own step
    ! start and satisfies the consumer's default import-time check. This is the
    ! reference AtmOcnProto convention: a provider that runs after its outgoing
    ! connector needs no user-side stamping at all.

    call NUOPC_CompSpecialize(gcomp, specLabel=model_label_Finalize, &
      specRoutine=Finalize, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
  end subroutine CECE_MET_SOURCE_SetServices

  !> @brief Advertise the single export, offering this component's geometry.
  subroutine Advertise(gcomp, rc)
    type(ESMF_GridComp) :: gcomp
    integer, intent(out) :: rc

    type(ESMF_State) :: exportState
    character(len=ESMF_MAXSTR) :: msg

    rc = ESMF_SUCCESS

    call NUOPC_ModelGet(gcomp, exportState=exportState, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    if (len_trim(g_hostgeom) > 0) then
      ! Host-geometry mode: the one export is the tracer field CECE reads its
      ! grid from. Nothing consumes it; NUOPC leaves a model's unconnected
      ! exports in place, so it is realized all the same.
      call NUOPC_Advertise(exportState, StandardName=met_source_host_field, &
        name=met_source_host_field, TransferOfferGeomObject='will provide', &
        SharePolicyField='share', SharePolicyGeomObject='share', rc=rc)
      if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
        line=__LINE__, file=__FILE__)) return  ! bail out
      call ESMF_LogWrite('[MetSource] Advertised host-geometry export "'// &
        met_source_host_field//'" ('//trim(g_hostgeom)//' grid)', ESMF_LOGMSG_INFO)
      return
    end if

    ! "will provide" with reference sharing requested. NUOPC_Advertise
    ! defaults the share policies to "not share", which would make the
    ! Connector regrid the grid instead of aliasing storage; sharing is
    ! requested explicitly so the identical-geometry import is a direct alias.
    call NUOPC_Advertise(exportState, StandardName=trim(g_std_name), &
      name=trim(g_item_name), Units=trim(g_units), &
      TransferOfferGeomObject='will provide', &
      SharePolicyField='share', SharePolicyGeomObject='share', rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    msg = '[MetSource] Advertised export "' // trim(g_item_name) // &
      '" (' // trim(g_std_name) // ')'
    call ESMF_LogWrite(trim(msg), ESMF_LOGMSG_INFO, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
  end subroutine Advertise

  !> @brief Build the uniform grid and realize the export field on it.
  subroutine RealizeProvided(gcomp, rc)
    type(ESMF_GridComp) :: gcomp
    integer, intent(out) :: rc

    type(ESMF_State) :: exportState
    type(ESMF_Grid) :: grid
    type(ESMF_Field) :: field
    type(ESMF_VM) :: vm
    integer :: pet_count
    integer :: reg_decomp(2, 6)
    character(len=ESMF_MAXSTR) :: msg

    rc = ESMF_SUCCESS

    call NUOPC_ModelGet(gcomp, exportState=exportState, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    if (trim(g_hostgeom) == "cubed") then
      ! Six tiles with g_cubed_decomp DEs each (one DE per PET), with the cell
      ! corners CECE's host-block path needs.
      reg_decomp(1, :) = g_cubed_decomp(1)
      reg_decomp(2, :) = g_cubed_decomp(2)
      grid = ESMF_GridCreateCubedSphere(tileSize=g_cubed_tile_size, &
        regDecompPTile=reg_decomp, &
        staggerLocList=(/ESMF_STAGGERLOC_CENTER, ESMF_STAGGERLOC_CORNER/), &
        coordSys=ESMF_COORDSYS_SPH_DEG, rc=rc)
      if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
        line=__LINE__, file=__FILE__)) return  ! bail out
      call realize_host_field(exportState, grid, rc)
      if (rc /= ESMF_SUCCESS) return  ! bail out
      call ESMF_LogWrite('[MetSource] Realized host-geometry export on a'// &
        ' six-tile cubed sphere', ESMF_LOGMSG_INFO)
      return
    end if

    ! Split latitude across the component's PETs so each rank's local slab
    ! matches the row band CECE owns; the connector then copies band-to-band
    ! with no remap. ESMF's balanced division of one dimension matches the
    ! band formula CECE uses, so petCount tiles reproduce the geometry.
    pet_count = 1
    call ESMF_GridCompGet(gcomp, vm=vm, rc=rc)
    if (rc == ESMF_SUCCESS) then
      call ESMF_VMGet(vm, petCount=pet_count, rc=rc)
      if (rc /= ESMF_SUCCESS) pet_count = 1
      rc = ESMF_SUCCESS
    end if
    if (pet_count < 1) pet_count = 1

    if (trim(g_hostgeom) == "uniform") then
      ! As the host of CECE's grid the uniform grid must carry its centre
      ! coordinates: the constructor fills a stagger only when asked to. The
      ! extents are the first and the last cell centre, as in the fixture.
      grid = ESMF_GridCreateNoPeriDimUfrm(maxIndex=(/g_nx, g_ny/), &
        minCornerCoord=(/g_lon_min, g_lat_min/), &
        maxCornerCoord=(/g_lon_max, g_lat_max/), &
        regDecomp=(/1, pet_count/), &
        coordSys=ESMF_COORDSYS_SPH_DEG, &
        staggerLocList=(/ESMF_STAGGERLOC_CENTER/), rc=rc)
    else
      grid = ESMF_GridCreateNoPeriDimUfrm(maxIndex=(/g_nx, g_ny/), &
        minCornerCoord=(/g_lon_min, g_lat_min/), &
        maxCornerCoord=(/g_lon_max, g_lat_max/), &
        regDecomp=(/1, pet_count/), &
        coordSys=ESMF_COORDSYS_SPH_DEG, rc=rc)
    end if
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    ! Reference sharing means the Connector never converts this grid to a
    ! mesh, so no corner coordinates are needed: the center-stagger
    ! coordinates the uniform-grid constructor already filled are sufficient.
    call ESMF_GridCompSet(gcomp, grid=grid, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    if (trim(g_hostgeom) == "uniform") then
      call realize_host_field(exportState, grid, rc)
      if (rc /= ESMF_SUCCESS) return  ! bail out
      call ESMF_LogWrite('[MetSource] Realized host-geometry export on the'// &
        ' uniform grid', ESMF_LOGMSG_INFO)
      return
    end if

    ! Plain 2-D grid field (both grid dimensions map to the field, no
    ! ungridded vertical) — the shape CECE realizes its 2-D met import to.
    field = ESMF_FieldCreate(grid, typekind=ESMF_TYPEKIND_R8, &
      staggerloc=ESMF_STAGGERLOC_CENTER, name=trim(g_item_name), rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    call NUOPC_Realize(exportState, field=field, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    write(msg, '(A,A,A,I0,A,I0,A)') '[MetSource] Realized export "', &
      trim(g_item_name), '" on a ', g_nx, 'x', g_ny, ' uniform grid'
    call ESMF_LogWrite(trim(msg), ESMF_LOGMSG_INFO, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
  end subroutine RealizeProvided

  !> @brief Create and realize the rank-4 host-geometry field on @p grid.
  subroutine realize_host_field(exportState, grid, rc)
    type(ESMF_State), intent(inout) :: exportState
    type(ESMF_Grid), intent(in) :: grid
    integer, intent(out) :: rc

    type(ESMF_Field) :: field
    real(esmf_kind_r8), pointer :: p4(:,:,:,:)

    rc = ESMF_SUCCESS
    field = ESMF_FieldCreate(grid, typekind=ESMF_TYPEKIND_R8, &
      staggerloc=ESMF_STAGGERLOC_CENTER, ungriddedLBound=(/1, 1/), &
      ungriddedUBound=(/g_host_levels, g_host_tracers/), &
      name=met_source_host_field, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
    nullify(p4)
    call ESMF_FieldGet(field, farrayPtr=p4, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
    if (associated(p4)) p4 = 0.0_esmf_kind_r8
    call NUOPC_Realize(exportState, field=field, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
  end subroutine realize_host_field

  !> @brief Fill the export field with the constant forcing value.
  subroutine Advance(gcomp, rc)
    type(ESMF_GridComp) :: gcomp
    integer, intent(out) :: rc

    type(ESMF_State) :: exportState
    type(ESMF_Field) :: field
    real(esmf_kind_r8), pointer :: fptr(:,:)
    character(len=ESMF_MAXSTR) :: msg

    rc = ESMF_SUCCESS

    ! Host-geometry mode: the tracer field only lends its grid; nothing to fill.
    if (len_trim(g_hostgeom) > 0) then
      g_step = g_step + 1
      return
    end if

    call NUOPC_ModelGet(gcomp, exportState=exportState, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    call ESMF_StateGet(exportState, trim(g_item_name), field, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    nullify(fptr)
    call ESMF_FieldGet(field, farrayPtr=fptr, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    ! A PET that owns no rows gets a zero-size local slab; filling it is a
    ! no-op, and the framework still timestamps the field on exit.
    if (associated(fptr)) fptr = g_value

    g_step = g_step + 1
    write(msg, '(A,F8.1,A,I0,A)') '[MetSource] Advance set export to ', &
      g_value, ' K (step ', g_step, ')'
    call ESMF_LogWrite(trim(msg), ESMF_LOGMSG_INFO, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
  end subroutine Advance

  !> @brief Finalize: nothing to release (the grid stays with the component).
  subroutine Finalize(gcomp, rc)
    type(ESMF_GridComp) :: gcomp
    integer, intent(out) :: rc
    rc = ESMF_SUCCESS
    call ESMF_LogWrite('[MetSource] Finalized', ESMF_LOGMSG_INFO, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out
  end subroutine Finalize

  !> @brief Fill the corner-stagger coordinates of the uniform grid.
  !>
  !> Each DE's corner block spans one more point than its center block in
  !> every dimension. The corner values are derived from that DE's own
  !> center coordinates (filled by the uniform-grid constructor): the cell
  !> spacing is taken from consecutive centers, the first corner sits half a
  !> cell below the first center, and successive corners step by that
  !> spacing. Adjacent DEs share the boundary corner and compute the same
  !> value from both sides, so the filled coordinates are consistent across
  !> the decomposition.
  subroutine fill_corner_coords(grid, rc)
    type(ESMF_Grid), intent(inout) :: grid
    integer, intent(out) :: rc

    integer :: localDECount, lDE, i, j, nx_de, ny_de
    real(esmf_kind_r8), pointer :: clon(:,:), clat(:,:)
    real(esmf_kind_r8), pointer :: xlon(:,:), xlat(:,:)
    real(esmf_kind_r8) :: dlon, dlat

    rc = ESMF_SUCCESS

    call ESMF_GridGet(grid, localDECount=localDECount, rc=rc)
    if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
      line=__LINE__, file=__FILE__)) return  ! bail out

    do lDE = 0, localDECount - 1
      nullify(clon, clat, xlon, xlat)
      call ESMF_GridGetCoord(grid, localDE=lDE, coordDim=1, &
        staggerloc=ESMF_STAGGERLOC_CENTER, farrayPtr=clon, rc=rc)
      if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
        line=__LINE__, file=__FILE__)) return  ! bail out
      call ESMF_GridGetCoord(grid, localDE=lDE, coordDim=2, &
        staggerloc=ESMF_STAGGERLOC_CENTER, farrayPtr=clat, rc=rc)
      if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
        line=__LINE__, file=__FILE__)) return  ! bail out
      call ESMF_GridGetCoord(grid, localDE=lDE, coordDim=1, &
        staggerloc=ESMF_STAGGERLOC_CORNER, farrayPtr=xlon, rc=rc)
      if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
        line=__LINE__, file=__FILE__)) return  ! bail out
      call ESMF_GridGetCoord(grid, localDE=lDE, coordDim=2, &
        staggerloc=ESMF_STAGGERLOC_CORNER, farrayPtr=xlat, rc=rc)
      if (ESMF_LogFoundError(rcToCheck=rc, msg=ESMF_LOGERR_PASSTHRU, &
        line=__LINE__, file=__FILE__)) return  ! bail out

      ! Cell spacing from this DE's own centers; a single-point block falls
      ! back to the global uniform spacing.
      nx_de = ubound(clon, 1) - lbound(clon, 1) + 1
      ny_de = ubound(clat, 2) - lbound(clat, 2) + 1
      if (nx_de > 1) then
        dlon = (clon(ubound(clon,1), lbound(clon,2)) - &
                clon(lbound(clon,1), lbound(clon,2))) / real(nx_de - 1, esmf_kind_r8)
      else
        dlon = (g_lon_max - g_lon_min) / real(g_nx - 1, esmf_kind_r8)
      end if
      if (ny_de > 1) then
        dlat = (clat(lbound(clat,1), ubound(clat,2)) - &
                clat(lbound(clat,1), lbound(clat,2))) / real(ny_de - 1, esmf_kind_r8)
      else
        dlat = (g_lat_max - g_lat_min) / real(g_ny - 1, esmf_kind_r8)
      end if

      do j = lbound(xlon, 2), ubound(xlon, 2)
        do i = lbound(xlon, 1), ubound(xlon, 1)
          xlon(i, j) = clon(lbound(clon,1), lbound(clon,2)) - &
            0.5_esmf_kind_r8 * dlon + &
            real(i - lbound(xlon, 1), esmf_kind_r8) * dlon
          xlat(i, j) = clat(lbound(clat,1), lbound(clat,2)) - &
            0.5_esmf_kind_r8 * dlat + &
            real(j - lbound(xlat, 2), esmf_kind_r8) * dlat
        end do
      end do
    end do
  end subroutine fill_corner_coords

end module cece_met_source_mod
