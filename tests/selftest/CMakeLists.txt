# SPDX-License-Identifier: GPL-3.0-or-later
# Built with vitasdk, separately from the emulator.
cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "")
endif()
project(selftest CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)
add_executable(selftest main.cpp)
target_compile_options(selftest PRIVATE -O2 -std=c++17 -Wall -ffp-contract=off)
target_link_libraries(selftest SceDisplay_stub SceCtrl_stub SceRtc_stub)
target_link_options(selftest PRIVATE -Wl,--defsym=__sce_headroom=0x10000)
vita_create_self(selftest.self selftest)
vita_create_vpk(vitamink-selftest.vpk VTMK00001 selftest.self VERSION 01.00 NAME "VitaminK self-test")
