! The preprocessor replaces __FILE__ with the absolute path of this file, so
! the length of the line below is the length of that path and a little more.
module file_macro
  implicit none
contains
  subroutine source_file(text)
    character(len=*), intent(out) :: text
    text = &
      __FILE__
  end subroutine source_file
end module file_macro
