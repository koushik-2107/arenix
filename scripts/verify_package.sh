#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "${TMP_DIR}"' EXIT

PREFIX="${TMP_DIR}/install"
BUILD_ARENIX="${TMP_DIR}/build-arenix"
CONSUMER_SRC="${TMP_DIR}/consumer"
CONSUMER_BUILD="${TMP_DIR}/consumer-build"

cmake -S "${ROOT_DIR}" -B "${BUILD_ARENIX}" -DCMAKE_BUILD_TYPE=Release -DARENIX_BUILD_SHARED=ON -DCMAKE_INSTALL_PREFIX="${PREFIX}"
cmake --build "${BUILD_ARENIX}" -j"$(nproc)"
cmake --install "${BUILD_ARENIX}"

# Verify pkg-config metadata (.pc) resolves cleanly.
PKG_CONFIG_PATH="${PREFIX}/lib/pkgconfig:${PREFIX}/lib64/pkgconfig" pkg-config --cflags --libs arenix >/dev/null

# Verify Python ctypes FFI wrapper against the freshly built shared library.
ARENIX_LIB="${BUILD_ARENIX}/libarenix_core.so" python3 "${ROOT_DIR}/bindings/python/arenix.py"

mkdir -p "${CONSUMER_SRC}"
cat > "${CONSUMER_SRC}/CMakeLists.txt" << 'EOF'
cmake_minimum_required(VERSION 3.20)
project(arenix_consumer LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

find_package(arenix CONFIG REQUIRED)

add_executable(cpp_consumer main.cpp)
target_link_libraries(cpp_consumer PRIVATE arenix::arenix_core)

add_executable(c_consumer main.c)
target_link_libraries(c_consumer PRIVATE arenix::arenix_core)
EOF

cat > "${CONSUMER_SRC}/main.cpp" << 'EOF'
#include <arenix/region.hpp>
#include <arenix/thread_local.hpp>
int main() {
    auto& r = arenix::ThreadLocalRegion::current(1024);
    arenix::CheckpointGuard guard(r);
    void* p = r.allocate(64, 16);
    if (!p) return 1;
    guard.commit();
    r.reset();
    return 0;
}
EOF

cat > "${CONSUMER_SRC}/main.c" << 'EOF'
#include <arenix/arenix_c.h>
int main(void) {
    arenix_region_t* r = arenix_region_create(512, ARENIX_GROWTH_GEOMETRIC_2X, 0);
    if (!r) return 1;
    void* p = arenix_region_alloc(r, 32, 8);
    if (!p) { arenix_region_destroy(r); return 1; }
    arenix_stats_t st;
    if (!arenix_region_stats(r, &st) || st.used_bytes < 32) {
        arenix_region_destroy(r);
        return 1;
    }
    arenix_region_destroy(r);
    return 0;
}
EOF

cmake -S "${CONSUMER_SRC}" -B "${CONSUMER_BUILD}" -DCMAKE_PREFIX_PATH="${PREFIX}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${CONSUMER_BUILD}" -j"$(nproc)"
"${CONSUMER_BUILD}/cpp_consumer"
"${CONSUMER_BUILD}/c_consumer"

echo "PASS: find_package(arenix) C++ and C11 consumer smoke tests passed."
