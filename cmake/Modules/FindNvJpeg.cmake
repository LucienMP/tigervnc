#[=======================================================================[.rst:
FindNvJpeg
----------

Find the NVIDIA nvJPEG library and the CUDA runtime it depends on.

Result variables
^^^^^^^^^^^^^^^^

This module will set the following variables if found:

``NVJPEG_INCLUDE_DIRS``
  where to find nvjpeg.h and cuda_runtime_api.h
``NVJPEG_LIBRARIES``
  the libraries to link against to use nvJPEG (including the CUDA runtime)
``CUDA_INCLUDE_DIRS``
  where to find the CUDA runtime headers
``CUDA_LIBRARIES``
  the CUDA runtime library
``NVJPEG_FOUND``
  TRUE if found

#]=======================================================================]

# Common CUDA install locations.
set(_nvjpeg_hints
  ${CUDAToolkit_ROOT}
  $ENV{CUDA_PATH}
  /usr/local/cuda
  /opt/cuda
)

find_path(NvJpeg_INCLUDE_DIR NAMES nvjpeg.h
  HINTS ${_nvjpeg_hints}
  PATH_SUFFIXES include
)
mark_as_advanced(NvJpeg_INCLUDE_DIR)

find_path(Cuda_INCLUDE_DIR NAMES cuda_runtime_api.h
  HINTS ${_nvjpeg_hints}
  PATH_SUFFIXES include
)
mark_as_advanced(Cuda_INCLUDE_DIR)

find_library(NvJpeg_LIBRARY NAMES nvjpeg
  HINTS ${_nvjpeg_hints}
  PATH_SUFFIXES lib64 lib lib/x64
)
mark_as_advanced(NvJpeg_LIBRARY)

find_library(Cudart_LIBRARY NAMES cudart
  HINTS ${_nvjpeg_hints}
  PATH_SUFFIXES lib64 lib lib/x64
)
mark_as_advanced(Cudart_LIBRARY)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(NvJpeg
  REQUIRED_VARS
    NvJpeg_LIBRARY NvJpeg_INCLUDE_DIR Cudart_LIBRARY Cuda_INCLUDE_DIR
)

if(NVJPEG_FOUND)
  set(NVJPEG_INCLUDE_DIRS ${NvJpeg_INCLUDE_DIR} ${Cuda_INCLUDE_DIR})
  set(NVJPEG_LIBRARIES ${NvJpeg_LIBRARY} ${Cudart_LIBRARY})
  set(CUDA_INCLUDE_DIRS ${Cuda_INCLUDE_DIR})
  set(CUDA_LIBRARIES ${Cudart_LIBRARY})
endif()
