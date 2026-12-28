# SPDX-License-Identifier: GPL-3.0-or-later
# Built with vitasdk, separately from the emulator.
cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "")
endif()
project(demo CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)
add_executable(demo main.cpp)
target_compile_options(demo PRIVATE -O2 -std=c++17 -Wall -ffp-contract=off)
target_link_libraries(demo SceDisplay_stub SceCtrl_stub SceTouch_stub SceAudio_stub)
target_link_options(demo PRIVATE -Wl,--defsym=__sce_headroom=0x10000)
vita_create_self(demo.self demo)
vita_create_vpk(vitamink-demo.vpk VTMK00002 demo.self VERSION 01.00 NAME "VitaminK demo")
