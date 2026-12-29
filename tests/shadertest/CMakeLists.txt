# SPDX-License-Identifier: GPL-3.0-or-later
# Built with vitasdk, separately from the emulator. Sony's shader compiler isn't in it: it's looked for on the Vita.
cmake_minimum_required(VERSION 3.16)
if(NOT DEFINED CMAKE_TOOLCHAIN_FILE)
  set(CMAKE_TOOLCHAIN_FILE "$ENV{VITASDK}/share/vita.toolchain.cmake" CACHE PATH "")
endif()
project(vitamink_shadertest CXX)
include("${VITASDK}/share/vita.cmake" REQUIRED)
add_executable(shadertest main.cpp)
target_include_directories(shadertest PRIVATE ../selftest)
target_compile_options(shadertest PRIVATE -O2 -std=c++17 -Wall)
target_link_libraries(shadertest SceDisplay_stub SceCtrl_stub SceGxm_stub SceShaccCg_stub_weak)
vita_create_self(shadertest.self shadertest UNSAFE)
vita_create_vpk(vitamink-shadertest.vpk VTMK00005 shadertest.self VERSION 01.00 NAME "VitaminK shader test")
