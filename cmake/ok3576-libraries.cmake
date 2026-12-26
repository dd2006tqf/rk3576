# The SDK contains ARM64 runtime libraries and headers only. Its Qt package
# metadata references development tools and plugins absent from this bundle.
set(IV_QT Qt5)
set(_qt "${IV_OK3576_SDK}/qt5/usr")
set(_arch aarch64-linux-gnu)
set(_qt_include "${_qt}/include/${_arch}/qt5")
foreach(module IN ITEMS Core Gui Widgets)
    add_library(Qt5::${module} SHARED IMPORTED)
    set_target_properties(Qt5::${module} PROPERTIES
        IMPORTED_LOCATION "${_qt}/lib/${_arch}/libQt5${module}.so"
        INTERFACE_INCLUDE_DIRECTORIES "${_qt_include};${_qt_include}/Qt${module}")
    string(TOUPPER "${module}" upper)
    target_compile_definitions(Qt5::${module} INTERFACE QT_${upper}_LIB)
endforeach()
target_compile_options(Qt5::Core INTERFACE -fPIC)
target_link_libraries(Qt5::Gui INTERFACE Qt5::Core)
target_link_libraries(Qt5::Widgets INTERFACE Qt5::Gui)

set(_opencv_modules core imgproc imgcodecs)
if(EXISTS "${IV_OK3576_SDK}/opencv/lib/libopencv_videoio.so.4.9.0" AND
   EXISTS "${IV_OK3576_SDK}/opencv/include/opencv4/opencv2/videoio.hpp")
    list(APPEND _opencv_modules videoio)
endif()
foreach(module IN LISTS _opencv_modules)
    add_library(opencv_${module} SHARED IMPORTED)
    set_target_properties(opencv_${module} PROPERTIES
        IMPORTED_LOCATION "${IV_OK3576_SDK}/opencv/lib/libopencv_${module}.so.4.9.0"
        INTERFACE_INCLUDE_DIRECTORIES "${IV_OK3576_SDK}/opencv/include/opencv4")
endforeach()

set(IV_MODBUS_LIBRARY "${IV_OK3576_SDK}/deps/usr/lib/${_arch}/libmodbus.a")
set(IV_MODBUS_INCLUDE_DIR "${IV_OK3576_SDK}/deps/usr/include")

# Indirect dependencies of OpenCV and Qt are provided by Buildroot.
add_link_options("LINKER:--allow-shlib-undefined")

if(IV_BUILD_STATION)
    find_file(IV_SQLITE3_LIBRARY NAMES libsqlite3.so.0 libsqlite3.so
        PATHS "${IV_OK3576_SDK}/lib" "${IV_OK3576_SDK}/deps/usr/lib/${_arch}"
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    find_file(IV_SQLITE3_HEADER sqlite3.h PATHS "${IV_OK3576_SDK}/include" /usr/include
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH REQUIRED)
    configure_file("${IV_SQLITE3_HEADER}" "${IV_PORTABLE_INCLUDE}/sqlite3.h" COPYONLY)
    if(EXISTS "${IV_SQLITE3_LIBRARY}")
        add_library(SQLite::SQLite3 UNKNOWN IMPORTED)
        set_target_properties(SQLite::SQLite3 PROPERTIES IMPORTED_LOCATION "${IV_SQLITE3_LIBRARY}")
    elseif(IV_SQLITE3_LIBRARY)
        message(FATAL_ERROR "Missing IV_SQLITE3_LIBRARY: ${IV_SQLITE3_LIBRARY}")
    else()
        add_library(SQLite::SQLite3 INTERFACE IMPORTED)
        target_compile_definitions(SQLite::SQLite3 INTERFACE IV_RUNTIME_SQLITE)
        message(STATUS "Using the OK3576 target's libsqlite3.so.0 at runtime")
    endif()
    target_include_directories(SQLite::SQLite3 SYSTEM INTERFACE "${IV_PORTABLE_INCLUDE}")
endif()
