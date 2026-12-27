# SPDX-License-Identifier: GPL-3.0-only
set(STVC_ARMV7_ROOT "" CACHE PATH "Use this local armv7 checkout")
option(STVC_SYSTEM_ARMV7 "Use an installed armv7::core package" OFF)
if(STVC_ARMV7_ROOT)
  add_subdirectory("${STVC_ARMV7_ROOT}" core EXCLUDE_FROM_ALL)
elseif(STVC_SYSTEM_ARMV7)
  find_package(armv7 0.1 REQUIRED CONFIG)
else()
  include(FetchContent)
  FetchContent_Declare(armv7
    URL https://codeload.github.com/Weichwolf/armv7/tar.gz/520f1c4dbd9c5ab2f26315fbca061ef295962ed6
    URL_HASH SHA256=75e5b74ea97203e7e5ff0b1c9d2c7d5115e9ba2fd0b07acd3a5b56224ee952a2
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(armv7)
endif()
