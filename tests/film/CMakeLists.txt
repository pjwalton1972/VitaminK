# SPDX-License-Identifier: GPL-3.0-or-later
# Built with vitasdk, separately from the emulator.
cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "")
endif()
project(filmtest CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)
add_executable(filmtest main.cpp)
target_compile_options(filmtest PRIVATE -O2 -std=c++17 -Wall)
target_include_directories(filmtest PRIVATE ../selftest)
target_link_libraries(filmtest SceAvPlayer_stub SceSysmodule_stub SceGxm_stub SceDisplay_stub SceCtrl_stub m)
vita_create_self(filmtest.self filmtest)
vita_create_vpk(vitamink-film.vpk VTMK00006 filmtest.self VERSION 01.00 NAME "VitaminK film test" FILE film.mp4 film.mp4)
