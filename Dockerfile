# Stage 0: Build React + Tailwind CSS v4 Arenix Studio frontend
FROM node:22-bookworm-slim AS web-builder

WORKDIR /src/studio/frontend
COPY studio/frontend/package.json studio/frontend/package-lock.json ./
RUN npm ci --no-audit --no-fund
COPY studio/frontend ./
RUN npm run build

# Stage 1: Build and test C++20 Arenix Core, CLI, Benchmarks, and Examples
FROM debian:bookworm-slim AS cpp-builder

RUN apt-get update && apt-get install -y --no-install-recommends \
        build-essential \
        cmake \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake ./cmake
COPY include ./include
COPY src ./src
COPY cli ./cli
COPY benchmarks ./benchmarks
COPY examples ./examples
COPY tests ./tests

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
    && cmake --build build -j"$(nproc)" \
    && ctest --test-dir build --output-on-failure

# Stage 2: Build and test zero-dependency Rust Arenix Studio monitor
FROM rust:1-bookworm AS rust-builder

WORKDIR /src/studio
COPY studio/Cargo.toml studio/Cargo.lock ./
COPY studio/src ./src
COPY --from=web-builder /src/studio/dist ./dist

RUN cargo test --locked && cargo build --release --locked

# Stage 3: Minimal hardened non-root runtime image (no compilers, no source)
FROM debian:bookworm-slim AS runtime

ARG ARENIX_UID=1000
ARG ARENIX_GID=1000

RUN groupadd --gid "${ARENIX_GID}" arenix \
    && useradd --uid "${ARENIX_UID}" --gid "${ARENIX_GID}" --create-home --shell /usr/sbin/nologin arenix \
    && mkdir -p "/tmp/arenix-${ARENIX_UID}" /tmp/arenix-cache \
    && chown -R "${ARENIX_UID}:${ARENIX_GID}" "/tmp/arenix-${ARENIX_UID}" /tmp/arenix-cache \
    && chmod 0700 "/tmp/arenix-${ARENIX_UID}" /tmp/arenix-cache

COPY --from=cpp-builder /src/build/arenix-stat /usr/local/bin/arenix-stat
COPY --from=cpp-builder /src/build/arenix-bench /usr/local/bin/arenix-bench
COPY --from=cpp-builder /src/build/arenix_basic_example /usr/local/bin/arenix_basic_example
COPY --from=rust-builder /src/studio/target/release/arenix-studio /usr/local/bin/arenix-studio

USER ${ARENIX_UID}:${ARENIX_GID}
WORKDIR /tmp/arenix-cache

# Lightweight container liveness check (never weakens auth on /api/health).
HEALTHCHECK --interval=30s --timeout=5s --start-period=5s --retries=3 \
    CMD test -r /proc/meminfo -a -r /proc/self/status || exit 1

STOPSIGNAL SIGTERM

ENTRYPOINT ["/usr/local/bin/arenix-studio"]
CMD ["--bind", "127.0.0.1", "--port", "7878", "--auto-demo", "--bench-bin", "/usr/local/bin/arenix-bench", "--stat-bin", "/usr/local/bin/arenix-stat"]
