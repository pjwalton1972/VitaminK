# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.22)
project(app CXX C)
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../../.. vitamink)
add_library(app SHARED app.cpp)
target_compile_features(app PRIVATE cxx_std_20)
target_link_libraries(app PRIVATE vita android aaudio log)
