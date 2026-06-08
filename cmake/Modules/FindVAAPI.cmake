#[=======================================================================[.rst:
FindVAAPI
---------

Find the VA-API libraries (libva and the DRM backend) used for the
vendor-neutral GPU JPEG encoder.

Result variables
^^^^^^^^^^^^^^^^

This module will set the following variables if found:

``VAAPI_INCLUDE_DIRS``
  where to find va/va.h, va/va_drm.h
``VAAPI_LIBRARIES``
  the libraries to link against to use VA-API (libva + libva-drm)
``VAAPI_FOUND``
  TRUE if found

#]=======================================================================]

find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(PC_VA QUIET libva)
  pkg_check_modules(PC_VA_DRM QUIET libva-drm)
endif()

find_path(VA_INCLUDE_DIR NAMES va/va.h
  HINTS ${PC_VA_INCLUDE_DIRS}
)
mark_as_advanced(VA_INCLUDE_DIR)

find_library(VA_LIBRARY NAMES va
  HINTS ${PC_VA_LIBRARY_DIRS}
)
mark_as_advanced(VA_LIBRARY)

find_library(VA_DRM_LIBRARY NAMES va-drm
  HINTS ${PC_VA_DRM_LIBRARY_DIRS}
)
mark_as_advanced(VA_DRM_LIBRARY)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(VAAPI
  REQUIRED_VARS
    VA_LIBRARY VA_DRM_LIBRARY VA_INCLUDE_DIR
)

if(VAAPI_FOUND)
  set(VAAPI_INCLUDE_DIRS ${VA_INCLUDE_DIR})
  set(VAAPI_LIBRARIES ${VA_LIBRARY} ${VA_DRM_LIBRARY})
endif()
