if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
  message(FATAL_ERROR "cmake must be invoked with the top level directory")
endif()

add_library(rfb STATIC
  AccessRights.cxx
  Blacklist.cxx
  Congestion.cxx
  ComparingUpdateTracker.cxx
  Cursor.cxx
  d3des.c
  JpegCompressor.cxx
  JpegDecompressor.cxx
  JpegGpuBackend.cxx
  KeyRemapper.cxx
  KeysymStr.c
  PixelBuffer.cxx
  PixelFormat.cxx
  PixelFormatSSSE3.cxx
  PixelFormatAVX2.cxx
  Security.cxx
  UpdateTracker.cxx
  encodings.cxx
  obfuscate.cxx)

# SIMD-accelerated pixel conversion helpers.
# Each TU is compiled with only the flags it needs so the base build stays
# portable.  Runtime dispatch in PixelFormat.cxx guards actual use.
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|i.86")
  set_source_files_properties(PixelFormatSSSE3.cxx
    PROPERTIES COMPILE_FLAGS "-msse4.1")
  set_source_files_properties(PixelFormatAVX2.cxx
    PROPERTIES COMPILE_FLAGS "-mavx2")
  set_source_files_properties(EncodeManagerSIMD.cxx
    PROPERTIES COMPILE_FLAGS "-mavx2")
  set_source_files_properties(TightEncoderSIMD.cxx
    PROPERTIES COMPILE_FLAGS "-mavx2")
  set_source_files_properties(EncodeManagerAVX512.cxx
    PROPERTIES COMPILE_FLAGS "-mavx512f -mavx512bw")
  set_source_files_properties(TightDecoderSIMD.cxx
    PROPERTIES COMPILE_FLAGS "-mavx2")
endif()

target_include_directories(rfb PUBLIC ${CMAKE_SOURCE_DIR}/common)
target_include_directories(rfb SYSTEM PUBLIC ${JPEG_INCLUDE_DIR})
target_link_libraries(rfb core rdr)
target_link_libraries(rfb ${JPEG_LIBRARIES})

add_library(rfbserver STATIC
  EncodeManagerAVX512.cxx
  TightZstdEncoder.cxx
  TightEncoderSIMD.cxx
  opt/SolidRegion.cxx
  ClientParams.cxx
  EncodeManager.cxx
  EncodeManagerSIMD.cxx
  Encoder.cxx
  HextileEncoder.cxx
  JPEGEncoder.cxx
  RREEncoder.cxx
  RawEncoder.cxx
  SConnection.cxx
  SMsgReader.cxx
  SMsgWriter.cxx
  ServerCore.cxx
  SecurityServer.cxx
  SSecurityPlain.cxx
  SSecurityStack.cxx
  SSecurityVncAuth.cxx
  SSecurityVeNCrypt.cxx
  TightEncoder.cxx
  TightJPEGEncoder.cxx
  VNCSConnectionST.cxx
  VNCServerST.cxx
  ZRLEEncoder.cxx)

target_include_directories(rfbserver PUBLIC ${CMAKE_SOURCE_DIR}/common)
target_link_libraries(rfbserver core rdr network rfb)

add_library(rfbclient STATIC
  TightZstdDecoder.cxx
  CConnection.cxx
  CMsgReader.cxx
  CMsgWriter.cxx
  CSecurityPlain.cxx
  CSecurityStack.cxx
  CSecurityVeNCrypt.cxx
  CSecurityVncAuth.cxx
  CopyRectDecoder.cxx
  DecodeManager.cxx
  Decoder.cxx
  HextileDecoder.cxx
  JPEGDecoder.cxx
  RREDecoder.cxx
  RawDecoder.cxx
  SecurityClient.cxx
  ServerParams.cxx
  TightDecoder.cxx
  TightDecoderSIMD.cxx
  ZRLEDecoder.cxx)

target_include_directories(rfbclient PUBLIC ${CMAKE_SOURCE_DIR}/common)
target_link_libraries(rfbclient core rdr rfb)

if(ENABLE_H264)
  target_sources(rfbclient PRIVATE
                 H264Decoder.cxx H264DecoderContext.cxx)
  if (AVCODEC_FOUND AND AVUTIL_FOUND AND SWSCALE_FOUND)
    target_sources(rfbclient PRIVATE H264LibavDecoderContext.cxx)
    target_include_directories(rfbclient SYSTEM PUBLIC
                               ${AVCODEC_INCLUDE_DIRS}
                               ${AVUTIL_INCLUDE_DIRS}
                               ${SWSCALE_INCLUDE_DIRS})
    target_link_libraries(rfbclient ${AVCODEC_LIBRARIES}
                          ${AVUTIL_LIBRARIES} ${SWSCALE_LIBRARIES})
    # Server-side H.264 encoder shares the libav dependency.
    target_sources(rfbserver PRIVATE H264Encoder.cxx)
    target_include_directories(rfbserver SYSTEM PUBLIC
                               ${AVCODEC_INCLUDE_DIRS}
                               ${AVUTIL_INCLUDE_DIRS}
                               ${SWSCALE_INCLUDE_DIRS})
    target_link_libraries(rfbserver ${AVCODEC_LIBRARIES}
                          ${AVUTIL_LIBRARIES} ${SWSCALE_LIBRARIES})
  endif()
  if(WIN32)
    target_sources(rfbclient PRIVATE H264WinDecoderContext.cxx)
    target_link_libraries(rfbclient ole32 mfplat mfuuid wmcodecdspuuid)
  endif()
  target_include_directories(rfbclient SYSTEM PUBLIC ${H264_INCLUDE_DIRS})
  target_link_libraries(rfbclient ${H264_LIBRARIES})
endif()

if(WIN32)
  target_include_directories(rfbserver PUBLIC ${CMAKE_SOURCE_DIR}/win)
  target_sources(rfbserver PRIVATE WinPasswdValidator.cxx)
endif(WIN32)

# Optional NVIDIA nvJPEG backend for GPU-accelerated full-colour JPEG
# encoding. Always builds the stub (NvJpegBackend.cxx compiles to a
# no-op factory unless HAVE_NVJPEG is defined).
target_sources(rfb PRIVATE NvJpegBackend.cxx)
if(ENABLE_NVJPEG AND NVJPEG_FOUND)
  target_include_directories(rfb SYSTEM PUBLIC ${NVJPEG_INCLUDE_DIRS}
                             ${CUDA_INCLUDE_DIRS})
  target_link_libraries(rfb ${NVJPEG_LIBRARIES} ${CUDA_LIBRARIES})
endif()

# Optional VA-API backend (Intel/AMD). Always builds the stub
# (VaapiJpegBackend.cxx compiles to a no-op factory unless HAVE_VAAPI is
# defined).
target_sources(rfb PRIVATE VaapiJpegBackend.cxx)

# Startup capability report: used by both the servers and the viewer,
# so it lives in the common library.
target_sources(rfb PRIVATE CapabilityReport.cxx ResourceStats.cxx)
if(ZSTD_FOUND)
  target_include_directories(rfb SYSTEM PRIVATE ${ZSTD_INCLUDE_DIRS})
endif()
if(ENABLE_H264 AND AVCODEC_FOUND)
  target_include_directories(rfb SYSTEM PRIVATE ${AVCODEC_INCLUDE_DIRS}
                             ${AVUTIL_INCLUDE_DIRS})
  target_link_libraries(rfb ${AVCODEC_LIBRARIES} ${AVUTIL_LIBRARIES})
endif()
if(ENABLE_VAAPI AND VAAPI_FOUND)
  target_include_directories(rfb SYSTEM PUBLIC ${VAAPI_INCLUDE_DIRS})
  target_link_libraries(rfb ${VAAPI_LIBRARIES})
endif()

if(PAM_FOUND)
  target_sources(rfbserver PRIVATE UnixPasswordValidator.cxx)
  target_include_directories(rfbserver SYSTEM PRIVATE ${PAM_INCLUDE_DIRS})
  target_link_libraries(rfbserver ${PAM_LIBRARIES})
endif()

if(GNUTLS_FOUND)
  target_sources(rfbserver PRIVATE SSecurityTLS.cxx)
  target_sources(rfbclient PRIVATE CSecurityTLS.cxx)
  target_include_directories(rfbserver SYSTEM PUBLIC ${GNUTLS_INCLUDE_DIR})
  target_include_directories(rfbclient SYSTEM PUBLIC ${GNUTLS_INCLUDE_DIR})
  target_link_libraries(rfbserver ${GNUTLS_LIBRARIES})
  target_link_libraries(rfbclient ${GNUTLS_LIBRARIES})
  # FIXME: Hack to block it marking gnutls_free() as dllimport
  if(WIN32 AND BUILD_STATIC)
    target_compile_definitions(rfbserver PRIVATE GNUTLS_INTERNAL_BUILD)
    target_compile_definitions(rfbclient PRIVATE GNUTLS_INTERNAL_BUILD)
  endif()
endif()

if (NETTLE_FOUND)
  target_sources(rfbserver PRIVATE SSecurityRSAAES.cxx)
  target_sources(rfbclient PRIVATE CSecurityDH.cxx
                 CSecurityMSLogonII.cxx CSecurityRSAAES.cxx)
  target_include_directories(rfbserver SYSTEM PUBLIC ${NETTLE_INCLUDE_DIRS})
  target_include_directories(rfbclient SYSTEM PUBLIC ${NETTLE_INCLUDE_DIRS})
  target_link_libraries(rfbserver ${HOGWEED_LIBRARIES} ${NETTLE_LIBRARIES})
  target_link_libraries(rfbclient ${HOGWEED_LIBRARIES} ${NETTLE_LIBRARIES})
endif()

if(UNIX)
  libtool_create_control_file(rfb)
  libtool_create_control_file(rfbserver)
  libtool_create_control_file(rfbclient)
endif()
