cmake_minimum_required(VERSION 3.18.1)
project(firemirror C)

# Native AirPlay receiver ported from RPiPlay / UxPlay (GPLv3).
# No OpenSSL, libplist or GStreamer: see airplay/crypto.c and airplay/bplist.c.

set(CMAKE_C_STANDARD 11)

file(GLOB AIRPLAY_SRC
    airplay/*.c
    airplay/playfair/*.c
    airplay/llhttp/*.c
    third_party/ed25519/*.c
    third_party/aes/aes.c
    third_party/curve25519/curve25519-donna.c
    third_party/alac/alac.c)

add_library(firemirror SHARED jni_bridge.c ${AIRPLAY_SRC})

target_include_directories(firemirror PRIVATE airplay airplay/playfair airplay/llhttp)

# NDEBUG: data from the network must never abort() the receiver through assert().
# AES128=1 / ECB, CBC on: tiny-AES-c configuration.
target_compile_definitions(firemirror PRIVATE NDEBUG AES128=1 ECB=1 CBC=1 CTR=0)
target_compile_options(firemirror PRIVATE -O2 -fwrapv -fvisibility=hidden -Wall
    -Wno-unused-variable -Wno-unused-function -Wno-sign-compare -Wno-pointer-sign
    -Wno-unused-but-set-variable -Wno-missing-braces)

find_library(log-lib log)
target_link_libraries(firemirror ${log-lib})

# keep the .so small
target_link_options(firemirror PRIVATE -Wl,--gc-sections -Wl,--exclude-libs,ALL)
