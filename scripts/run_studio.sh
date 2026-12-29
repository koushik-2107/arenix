#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

# 1. Build C++ Release binaries if missing or requested.
if [[ ! -x "${ROOT_DIR}/build/arenix-stat" || ! -x "${ROOT_DIR}/build/arenix-bench" ]]; then
    cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
    cmake --build "${ROOT_DIR}/build" -j"$(nproc)" >/dev/null
fi

# 2. Build React + Tailwind CSS frontend into studio/dist/
if [[ ! -d "${ROOT_DIR}/studio/frontend/node_modules" ]]; then
    npm --prefix "${ROOT_DIR}/studio/frontend" ci --no-audit --no-fund
fi
npm --prefix "${ROOT_DIR}/studio/frontend" run build

# 3. Build zero-dependency Rust Arenix Studio monitor (embeds studio/dist/).
cargo build --release --manifest-path "${ROOT_DIR}/studio/Cargo.toml"

# 4. Launch strictly loopback-only monitor (127.0.0.1).
cd "${ROOT_DIR}"
exec "${ROOT_DIR}/studio/target/release/arenix-studio" "$@"
