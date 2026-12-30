#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

USE_DOCKER=0
AUTO_DEMO=1
SKIP_BUILD=0
REBUILD_CPP=0
PASS_ARGS=()

for arg in "$@"; do
    case "${arg}" in
        --docker)
            USE_DOCKER=1
            ;;
        --no-demo)
            AUTO_DEMO=0
            ;;
        --auto-demo)
            AUTO_DEMO=1
            ;;
        --skip-build)
            SKIP_BUILD=1
            ;;
        --rebuild-cpp)
            REBUILD_CPP=1
            ;;
        --help|-h)
            cat << 'EOF'
Usage: ./scripts/run_studio.sh [OPTIONS] [-- arenix-studio flags]

Starts the Arenix backend (C++ telemetry + Rust HTTP/SSE server) and embedded
React 19 + Tailwind CSS v4 frontend on strictly loopback 127.0.0.1:7878.

Options:
  --auto-demo     Start live C++ arenix-stat --watch session automatically (default)
  --no-demo       Do not auto-start the live C++ demo session
  --skip-build    Reuse existing build/, studio/dist/, and release Rust binary
  --rebuild-cpp   Force CMake Release rebuild of C++ core, arenix-stat, and arenix-bench
  --docker        Launch via hardened Docker Compose instead of native host binaries
  -h, --help      Show this help message

Any other flags (e.g. --port 7890, --bind ::1) are forwarded to arenix-studio.
EOF
            exit 0
            ;;
        *)
            PASS_ARGS+=("${arg}")
            ;;
    esac
done

if [[ "${USE_DOCKER}" -eq 1 ]]; then
    exec "${ROOT_DIR}/scripts/run_docker.sh" up
fi

require_cmd() {
    if ! command -v "$1" >/dev/null 2>&1; then
        echo "Error: required command '$1' not found in PATH." >&2
        exit 1
    fi
}

if [[ "${SKIP_BUILD}" -eq 0 ]]; then
    require_cmd cmake
    require_cmd npm
    require_cmd cargo

    # 1. Build C++20 core, arenix-stat, and arenix-bench (Release).
    if [[ "${REBUILD_CPP}" -eq 1 || ! -x "${ROOT_DIR}/build/arenix-stat" || ! -x "${ROOT_DIR}/build/arenix-bench" ]]; then
        echo "[1/3] Building C++20 Release binaries..."
        cmake -S "${ROOT_DIR}" -B "${ROOT_DIR}/build" -DCMAKE_BUILD_TYPE=Release >/dev/null
        cmake --build "${ROOT_DIR}/build" -j"$(nproc)" >/dev/null
    else
        echo "[1/3] C++20 binaries ready (pass --rebuild-cpp to force rebuild)."
    fi

    # 2. Build React 19 + Tailwind CSS v4 frontend into studio/dist/.
    echo "[2/3] Building React + Tailwind frontend..."
    if [[ ! -d "${ROOT_DIR}/studio/frontend/node_modules" ]]; then
        npm --prefix "${ROOT_DIR}/studio/frontend" ci --no-audit --no-fund
    fi
    npm --prefix "${ROOT_DIR}/studio/frontend" run build

    # 3. Build zero-dependency Rust Arenix Studio backend (embeds studio/dist/).
    echo "[3/3] Building Rust backend (embeds frontend)..."
    cargo build --release --locked --manifest-path "${ROOT_DIR}/studio/Cargo.toml"
fi

STUDIO_BIN="${ROOT_DIR}/studio/target/release/arenix-studio"
if [[ ! -x "${STUDIO_BIN}" ]]; then
    echo "Error: '${STUDIO_BIN}' not found. Run without --skip-build first." >&2
    exit 1
fi

CMD=("${STUDIO_BIN}")
if [[ "${AUTO_DEMO}" -eq 1 ]]; then
    CMD+=("--auto-demo")
fi
if [[ ${#PASS_ARGS[@]} -gt 0 ]]; then
    CMD+=("${PASS_ARGS[@]}")
fi

echo "Starting Arenix Studio (frontend + backend + live telemetry)..."
cd "${ROOT_DIR}"
exec "${CMD[@]}"
