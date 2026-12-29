# SPDX-License-Identifier: GPL-3.0-or-later
# Built with vitasdk, separately from the emulator.
cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "")
endif()
project(vitamink_text CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)
add_executable(text main.cpp)
target_include_directories(text PRIVATE ../selftest)
target_compile_options(text PRIVATE -O2 -std=c++17 -Wall)
target_link_libraries(text SceDisplay_stub SceCtrl_stub SceSysmodule_stub ScePvf_stub ScePgf_stub)
vita_create_self(text.self text)
vita_create_vpk(vitamink-text.vpk VTMK00004 text.self VERSION 01.00 NAME "VitaminK text test")
