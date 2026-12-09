# SPDX-License-Identifier: GPL-3.0-or-later
# RTTphone - SIP telephone with audio and real-time text (T.140, RFC 4103)
# Copyright (C) 2026 Erik Zetterström
#
# This program is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation, either version 3 of the License, or
# (at your option) any later version.
#
# This program is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with this program.  If not, see <https://www.gnu.org/licenses/>.

cmake_minimum_required(VERSION 3.21)
project(RTTphone VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
if(WIN32)
  enable_language(RC)
endif()

find_package(Qt6 REQUIRED COMPONENTS Widgets)

# --- PJPROJECT (byggd med Visual Studio, se README.md) -----------------------
set(PJPROJECT_ROOT "" CACHE PATH "Rotkatalog för pjproject (innehåller pjlib, pjsip, pjmedia ...)")
set(PJ_LIB_SUFFIX "x86_64-x64-vc14" CACHE STRING "Suffix i pjproject-bibliotekens filnamn")
if(NOT PJPROJECT_ROOT)
  message(FATAL_ERROR "Ange -DPJPROJECT_ROOT=<sökväg till pjproject>")
endif()

set(PJ_INCLUDE_DIRS
  ${PJPROJECT_ROOT}/pjlib/include
  ${PJPROJECT_ROOT}/pjlib-util/include
  ${PJPROJECT_ROOT}/pjnath/include
  ${PJPROJECT_ROOT}/pjmedia/include
  ${PJPROJECT_ROOT}/pjsip/include
  ${PJPROJECT_ROOT}/third_party/srtp/include
  ${PJPROJECT_ROOT}/third_party/srtp/crypto/include
  ${PJPROJECT_ROOT}/third_party/build/srtp)

file(GLOB PJ_LIBS_RELEASE "${PJPROJECT_ROOT}/*/lib/*-${PJ_LIB_SUFFIX}-Release.lib")
file(GLOB PJ_LIBS_DEBUG   "${PJPROJECT_ROOT}/*/lib/*-${PJ_LIB_SUFFIX}-Debug.lib")
list(FILTER PJ_LIBS_RELEASE EXCLUDE REGEX "pjsua")
list(FILTER PJ_LIBS_DEBUG   EXCLUDE REGEX "pjsua")
if(NOT PJ_LIBS_RELEASE)
  message(WARNING "Hittade inga pjproject-bibliotek under ${PJPROJECT_ROOT}/*/lib - kontrollera PJ_LIB_SUFFIX")
endif()

add_executable(rttphone WIN32
  src/app.rc  src/resources.qrc
  src/AudioStream.h src/Srtp.h src/Codecs.h src/Version.h
  src/main.cpp
  src/MainWindow.cpp  src/MainWindow.h
  src/SettingsDialog.h
  src/RttEdit.h
  src/SipConfig.h
  src/PjUtil.h
  src/SipEngine.cpp   src/SipEngine.h
  src/T140Stream.cpp  src/T140Stream.h)

target_include_directories(rttphone PRIVATE ${PJ_INCLUDE_DIRS} src)
target_compile_definitions(rttphone PRIVATE
  PJ_WIN32=1 PJ_WIN64=1 PJ_M_X86_64=1 PJ_IS_LITTLE_ENDIAN=1 PJ_IS_BIG_ENDIAN=0
  WIN32_LEAN_AND_MEAN NOMINMAX _WINSOCK_DEPRECATED_NO_WARNINGS _CRT_SECURE_NO_WARNINGS
  RTTPHONE_VERSION="${PROJECT_VERSION}")

foreach(lib ${PJ_LIBS_RELEASE})
  target_link_libraries(rttphone PRIVATE optimized ${lib})
endforeach()
foreach(lib ${PJ_LIBS_DEBUG})
  target_link_libraries(rttphone PRIVATE debug ${lib})
endforeach()

target_link_libraries(rttphone PRIVATE Qt6::Widgets
  ws2_32 ole32 oleaut32 uuid winmm dsound iphlpapi mswsock advapi32 user32 mfplat mfuuid wmcodecdspuuid secur32 crypt32 ncrypt bcrypt)

set_target_properties(rttphone PROPERTIES OUTPUT_NAME "RTTphone")

if(MSVC)
  target_compile_options(rttphone PRIVATE /utf-8 /permissive-)
endif()

# Kopiera Qt-DLL:er till bygg-katalogen (valfritt men praktiskt)
get_target_property(_qmake Qt6::qmake IMPORTED_LOCATION)
get_filename_component(_qt_bin "${_qmake}" DIRECTORY)
find_program(WINDEPLOYQT windeployqt HINTS "${_qt_bin}")
if(WINDEPLOYQT)
  add_custom_command(TARGET rttphone POST_BUILD
    COMMAND "${WINDEPLOYQT}" --no-translations "$<TARGET_FILE:rttphone>")
endif()
