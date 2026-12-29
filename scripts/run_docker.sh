#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
export ARENIX_UID="$(id -u)"
export ARENIX_GID="$(id -g)"
export ARENIX_TELEMETRY_DIR="/tmp/arenix-${ARENIX_UID}"

mkdir -p "${ARENIX_TELEMETRY_DIR}"
chmod 0700 "${ARENIX_TELEMETRY_DIR}"

CMD="${1:-up}"
case "${CMD}" in
    build)
        docker compose -f "${ROOT_DIR}/docker-compose.yml" build
        ;;
    up)
        docker compose -f "${ROOT_DIR}/docker-compose.yml" up --build
        ;;
    bench)
        docker compose -f "${ROOT_DIR}/docker-compose.yml" --profile tools run --rm arenix-bench
        ;;
    stat)
        docker compose -f "${ROOT_DIR}/docker-compose.yml" --profile tools run --rm arenix-stat
        ;;
    down)
        docker compose -f "${ROOT_DIR}/docker-compose.yml" down
        ;;
    status)
        docker ps --filter "name=arenix-studio"
        docker stats --no-stream arenix-studio 2>/dev/null || true
        ;;
    *)
        echo "Usage: $0 [build|up|bench|stat|status|down]" >&2
        exit 2
        ;;
esac
