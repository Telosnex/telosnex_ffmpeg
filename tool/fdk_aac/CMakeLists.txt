# Builds the static decoder library of Fedora's fdk-aac-free (the pinned
# fdk-aac source of native_artifacts/sources.json) for the FFmpeg
# libfdk_aac decoder.
#
# The fork's own CMakeLists.txt still lists files that the fork removed, so
# it cannot configure. Makefile.am is the fork's maintained build: this file
# takes the library sources from it, so a new pin needs no change here.
#
#   cmake -S tool/fdk_aac -B <build> -DFDK_AAC_SOURCE=<checkout> \
#     -DCMAKE_INSTALL_PREFIX=<prefix>
#
# Installs <prefix>/lib/libfdk-aac.a and <prefix>/include/fdk-aac/*.h.
cmake_minimum_required(VERSION 3.13)
project(telosnex_fdk_aac LANGUAGES CXX)

if(NOT FDK_AAC_SOURCE OR NOT EXISTS "${FDK_AAC_SOURCE}/Makefile.am")
  message(FATAL_ERROR "Set FDK_AAC_SOURCE to the pinned fdk-aac checkout.")
endif()

file(READ "${FDK_AAC_SOURCE}/Makefile.am" makefile)
string(REGEX MATCHALL "lib[A-Za-z]+/src/[A-Za-z0-9_]+\\.cpp" sources
  "${makefile}")
list(REMOVE_DUPLICATES sources)
list(LENGTH sources count)
if(count LESS 50)
  message(FATAL_ERROR "Makefile.am lists only ${count} library sources.")
endif()
list(TRANSFORM sources PREPEND "${FDK_AAC_SOURCE}/")

# The HE-AAC tools must stay out: their patents are why the fork exists.
foreach(removed libSBRdec libSBRenc libSACdec libSACenc)
  if(EXISTS "${FDK_AAC_SOURCE}/${removed}")
    message(FATAL_ERROR "${removed} is in the fdk-aac source. Pin the "
      "stripped fork (fdk-aac-free), not the full library.")
  endif()
endforeach()

add_library(fdk-aac STATIC ${sources})
set(modules libAACdec libAACenc libArithCoding libDRCdec libMpegTPDec
  libMpegTPEnc libSYS libFDK libPCMutils)
foreach(module ${modules})
  target_include_directories(fdk-aac PRIVATE
    "${FDK_AAC_SOURCE}/${module}/include")
endforeach()
# No C++ runtime: the shim links with the C compiler, and the library
# needs no exceptions, RTTI or libstdc++/libc++ symbols.
target_compile_options(fdk-aac PRIVATE -fno-exceptions -fno-rtti -w)
set_target_properties(fdk-aac PROPERTIES POSITION_INDEPENDENT_CODE ON)

install(TARGETS fdk-aac ARCHIVE DESTINATION lib)
install(FILES
  "${FDK_AAC_SOURCE}/libSYS/include/machine_type.h"
  "${FDK_AAC_SOURCE}/libSYS/include/genericStds.h"
  "${FDK_AAC_SOURCE}/libSYS/include/FDK_audio.h"
  "${FDK_AAC_SOURCE}/libSYS/include/syslib_channelMapDescr.h"
  "${FDK_AAC_SOURCE}/libAACenc/include/aacenc_lib.h"
  "${FDK_AAC_SOURCE}/libAACdec/include/aacdecoder_lib.h"
  DESTINATION include/fdk-aac)
