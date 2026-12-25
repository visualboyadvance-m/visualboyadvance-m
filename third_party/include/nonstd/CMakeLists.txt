# Defines the `NONSTD_INCLUDE_DIR` variable and `nonstd-lib` target.

add_library(nonstd-lib INTERFACE)

target_include_directories(nonstd-lib INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

target_sources(nonstd-lib INTERFACE
    optional.hpp
    variant.hpp
)

# Never the std:: ones, also where a target is C++17 (the Qt port, the tests):
# it shares headers and objects with C++14 ones, whose types would differ.
target_compile_definitions(nonstd-lib
    INTERFACE
    optional_CONFIG_SELECT_OPTIONAL=optional_OPTIONAL_NONSTD
    variant_CONFIG_SELECT_VARIANT=variant_VARIANT_NONSTD
)
