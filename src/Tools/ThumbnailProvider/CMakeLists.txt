# SPDX-License-Identifier: LGPL-2.1-or-later

cmake_minimum_required(VERSION 3.22)
project(ThumbnailProvider)

add_definitions(-D_UNICODE -D_CRT_SECURE_NO_WARNINGS)

# This standalone Explorer extension uses the same archive implementation as FreeCAD.
find_path(FreeCADBase_INCLUDE_DIR Base/ZipArchive.h
    HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    REQUIRED
)
find_library(FreeCADBase_LIBRARY NAMES FreeCADBase
    HINTS "${CMAKE_CURRENT_SOURCE_DIR}/../../../build/lib"
    REQUIRED
)

add_library(FCStdThumbnail SHARED
    ClassFactory.cpp
    ClassFactory.h
    Common.h
    FCConfig.h
    Main.cpp
    ThumbnailProvider.cpp
    ThumbnailProvider.def
    ThumbnailProvider.h
)
target_include_directories(FCStdThumbnail PRIVATE . "${FreeCADBase_INCLUDE_DIR}")
target_compile_features(FCStdThumbnail PRIVATE cxx_std_17)
target_link_libraries(FCStdThumbnail PRIVATE Shlwapi.lib "${FreeCADBase_LIBRARY}")
