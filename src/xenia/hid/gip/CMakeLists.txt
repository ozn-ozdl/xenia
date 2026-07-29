add_library(xenia-hid-gip STATIC)
xe_platform_sources(xenia-hid-gip ${CMAKE_CURRENT_SOURCE_DIR})

find_package(PkgConfig REQUIRED)
pkg_check_modules(XENIA_LIBUSB REQUIRED IMPORTED_TARGET libusb-1.0)

target_link_libraries(xenia-hid-gip PUBLIC
  xenia-base
  xenia-hid
  PkgConfig::XENIA_LIBUSB
)
xe_target_defaults(xenia-hid-gip)
