cmake_minimum_required(VERSION 3.16)
project(cotocoa VERSION 0.4.0 LANGUAGES C)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
option(COTOCOA_ENABLE_FORTRAN "Build Fortran bindings and examples" ON)
if(SKBUILD AND DEFINED ENV{MPICC})
    set(MPI_C_COMPILER $ENV{MPICC})  # as for mpi4py
endif()
find_package(MPI COMPONENTS C)
if(NOT MPI_C_FOUND)
    if(SKBUILD)
        set(how "set MPICC to its compiler wrapper, a name or a path without options, such as MPICC=mpicc or MPICC=mpiicc (now: '$ENV{MPICC}')")
    else()
        set(how "give its compiler wrapper, such as -DMPI_C_COMPILER=mpicc")
    endif()
    message(FATAL_ERROR "No MPI compiler for C. Load the MPI and ${how}.")
endif()
find_package(Threads REQUIRED)
if(COTOCOA_ENABLE_FORTRAN)
    enable_language(Fortran)
    find_package(MPI REQUIRED COMPONENTS Fortran)
endif()

# icx and ifx otherwise assume that there are no NaNs, and round in their own way.
if(NOT WIN32)
    add_compile_options($<$<COMPILE_LANG_AND_ID:C,IntelLLVM>:-fp-model=precise>)
    add_compile_options($<$<COMPILE_LANG_AND_ID:Fortran,IntelLLVM>:-fp-model=precise>)
endif()

add_library(cotocoa SHARED src/ctca.c src/ctca_f.c
    src/cotocoa.c src/cotocoa_send.c src/cotocoa_receive.c src/cotocoa_input.c src/cotocoa_assembly.c
    src/cotocoa_plan.c src/cotocoa_config.c src/cotocoa_launch.c src/cotocoa_shared.c src/cotocoa_status.c
    src/cotocoa_define.c src/cotocoa_export.c src/cotocoa_publish.c src/cotocoa_rows.c src/cotocoa_frames.c)
target_compile_features(cotocoa PRIVATE c_std_11)
target_link_libraries(cotocoa PRIVATE Threads::Threads)
if(NOT WIN32)
    target_link_libraries(cotocoa PRIVATE m)
endif()
# The Intel compiler optimises when it is told nothing, others do not.
if(NOT WIN32 AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_C_FLAGS)
    target_compile_options(cotocoa PRIVATE -O2)
endif()
target_include_directories(cotocoa PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(cotocoa PUBLIC MPI::MPI_C)
add_executable(cotocoa-probe app/cotocoa_probe.c)
target_include_directories(cotocoa-probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(cotocoa-probe PRIVATE cotocoa)

# pip (pyproject.toml): the library and the probe next to the Python modules, and nothing else.
if(SKBUILD)
    set_target_properties(cotocoa cotocoa-probe PROPERTIES INSTALL_RPATH "$ORIGIN" INSTALL_RPATH_USE_LINK_PATH ON)
    install(TARGETS cotocoa cotocoa-probe LIBRARY DESTINATION cotocoa RUNTIME DESTINATION cotocoa)
    return()
endif()
set_target_properties(cotocoa PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 4)

if(COTOCOA_ENABLE_FORTRAN)
add_library(cotocoa_fortran src/cotocoa_table_mod.f90 src/cotocoa_c_mod.f90 src/cotocoa_mod.f90 src/ctca_mod.f90 src/ctca_int8_mod.f90)
set_target_properties(cotocoa_fortran PROPERTIES
    Fortran_MODULE_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/modules)
target_include_directories(cotocoa_fortran PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/modules>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/cotocoa>)
target_include_directories(cotocoa_fortran PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(cotocoa_fortran PUBLIC cotocoa MPI::MPI_Fortran)
install(TARGETS cotocoa_fortran EXPORT cotocoaTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/modules/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/cotocoa FILES_MATCHING PATTERN "*.mod")
endif()

add_executable(snapshot_c examples/snapshot/c.c)
target_link_libraries(snapshot_c PRIVATE cotocoa)
add_executable(task_c examples/tasks/c.c)
target_link_libraries(task_c PRIVATE cotocoa)
if(COTOCOA_ENABLE_FORTRAN)
add_executable(heat examples/export/heat.f90)
target_link_libraries(heat PRIVATE cotocoa_fortran)
add_executable(rod examples/input/rod.f90)
target_link_libraries(rod PRIVATE cotocoa_fortran)
add_executable(snapshot_fortran examples/snapshot/fortran.f90)
target_link_libraries(snapshot_fortran PRIVATE cotocoa_fortran)
add_executable(task_fortran examples/tasks/fortran.f90)
target_link_libraries(task_fortran PRIVATE cotocoa_fortran)
endif()
set_target_properties(cotocoa-probe PROPERTIES
    INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
install(TARGETS cotocoa cotocoa-probe EXPORT cotocoaTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES include/cotocoa.h include/ctca.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
configure_package_config_file(cmake/cotocoaConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/cotocoaConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cotocoa)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/cotocoaConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(EXPORT cotocoaTargets NAMESPACE cotocoa:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cotocoa)
install(FILES ${CMAKE_CURRENT_BINARY_DIR}/cotocoaConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/cotocoaConfigVersion.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/cotocoa)

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
