"""Minimal zero-dependency Python ctypes wrapper for the Arenix C11 ABI (arenix_c.h).

Build the shared library first:
    cmake -S . -B build-shared -DCMAKE_BUILD_TYPE=Release -DARENIX_BUILD_SHARED=ON
    cmake --build build-shared -j

Run the built-in smoke test:
    ARENIX_LIB=./build-shared/libarenix_core.so python3 bindings/python/arenix.py
"""

from __future__ import annotations

import ctypes
import os
from pathlib import Path
from typing import Optional

ARENIX_GROWTH_NONE = 0
ARENIX_GROWTH_FIXED = 1
ARENIX_GROWTH_GEOMETRIC_2X = 2


class ArenixCheckpoint(ctypes.Structure):
    _fields_ = [
        ("owner", ctypes.c_void_p),
        ("block", ctypes.c_void_p),
        ("offset", ctypes.c_size_t),
        ("used_bytes", ctypes.c_size_t),
        ("alignment_padding", ctypes.c_size_t),
        ("reset_epoch", ctypes.c_size_t),
    ]


class ArenixStats(ctypes.Structure):
    _fields_ = [
        ("initial_capacity", ctypes.c_size_t),
        ("total_capacity", ctypes.c_size_t),
        ("used_bytes", ctypes.c_size_t),
        ("remaining_bytes", ctypes.c_size_t),
        ("peak_bytes", ctypes.c_size_t),
        ("alignment_padding", ctypes.c_size_t),
        ("allocation_requests", ctypes.c_size_t),
        ("successful_allocations", ctypes.c_size_t),
        ("failed_allocations", ctypes.c_size_t),
        ("growth_events", ctypes.c_size_t),
        ("active_blocks", ctypes.c_size_t),
        ("oversized_blocks", ctypes.c_size_t),
        ("released_blocks", ctypes.c_size_t),
        ("checkpoints_created", ctypes.c_size_t),
        ("rollbacks", ctypes.c_size_t),
        ("reset_count", ctypes.c_size_t),
    ]


def _load_library(explicit_path: Optional[str] = None) -> ctypes.CDLL:
    candidates = []
    if explicit_path:
        candidates.append(explicit_path)
    env_lib = os.environ.get("ARENIX_LIB")
    if env_lib:
        candidates.append(env_lib)
    repo_root = Path(__file__).resolve().parents[2]
    candidates.extend([
        str(repo_root / "build-shared" / "libarenix_core.so"),
        str(repo_root / "build" / "libarenix_core.so"),
        "libarenix_core.so.1",
        "libarenix_core.so",
    ])
    last_err: Optional[OSError] = None
    for path in candidates:
        try:
            lib = ctypes.CDLL(path)
            break
        except OSError as exc:
            last_err = exc
    else:
        raise RuntimeError(
            "Could not load libarenix_core.so. Build with -DARENIX_BUILD_SHARED=ON "
            "or set ARENIX_LIB=/path/to/libarenix_core.so."
        ) from last_err

    lib.arenix_region_create.argtypes = [ctypes.c_size_t, ctypes.c_int, ctypes.c_size_t]
    lib.arenix_region_create.restype = ctypes.c_void_p

    lib.arenix_region_alloc.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t]
    lib.arenix_region_alloc.restype = ctypes.c_void_p

    lib.arenix_region_reset.argtypes = [ctypes.c_void_p]
    lib.arenix_region_reset.restype = None

    lib.arenix_region_checkpoint.argtypes = [ctypes.c_void_p, ctypes.POINTER(ArenixCheckpoint)]
    lib.arenix_region_checkpoint.restype = ctypes.c_int

    lib.arenix_region_rollback.argtypes = [ctypes.c_void_p, ctypes.POINTER(ArenixCheckpoint)]
    lib.arenix_region_rollback.restype = ctypes.c_int

    lib.arenix_region_stats.argtypes = [ctypes.c_void_p, ctypes.POINTER(ArenixStats)]
    lib.arenix_region_stats.restype = ctypes.c_int

    lib.arenix_region_destroy.argtypes = [ctypes.c_void_p]
    lib.arenix_region_destroy.restype = None
    return lib


class ArenixRegion:
    """Safe context-managed wrapper over an opaque arenix_region_t handle."""

    def __init__(
        self,
        initial_capacity: int = 65536,
        policy: int = ARENIX_GROWTH_GEOMETRIC_2X,
        max_block_size: int = 0,
        lib_path: Optional[str] = None,
    ) -> None:
        self._lib = _load_library(lib_path)
        self._ptr = self._lib.arenix_region_create(initial_capacity, policy, max_block_size)
        if not self._ptr:
            raise MemoryError("arenix_region_create returned NULL")

    def alloc(self, size: int, alignment: int = 0) -> int:
        if not self._ptr:
            raise RuntimeError("ArenixRegion is closed")
        addr = self._lib.arenix_region_alloc(self._ptr, size, alignment)
        if not addr:
            raise MemoryError(f"Allocation failed (size={size}, alignment={alignment})")
        return int(addr)

    def checkpoint(self) -> ArenixCheckpoint:
        cp = ArenixCheckpoint()
        if not self._lib.arenix_region_checkpoint(self._ptr, ctypes.byref(cp)):
            raise RuntimeError("arenix_region_checkpoint failed")
        return cp

    def rollback(self, cp: ArenixCheckpoint) -> bool:
        return bool(self._lib.arenix_region_rollback(self._ptr, ctypes.byref(cp)))

    def reset(self) -> None:
        if self._ptr:
            self._lib.arenix_region_reset(self._ptr)

    def stats(self) -> ArenixStats:
        st = ArenixStats()
        if not self._lib.arenix_region_stats(self._ptr, ctypes.byref(st)):
            raise RuntimeError("arenix_region_stats failed")
        return st

    def close(self) -> None:
        if getattr(self, "_ptr", None):
            self._lib.arenix_region_destroy(self._ptr)
            self._ptr = None

    def __enter__(self) -> "ArenixRegion":
        return self

    def __exit__(self, *_exc: object) -> None:
        self.close()

    def __del__(self) -> None:
        self.close()


if __name__ == "__main__":
    with ArenixRegion(4096, ARENIX_GROWTH_GEOMETRIC_2X) as reg:
        p1 = reg.alloc(64, 64)
        assert p1 % 64 == 0
        cp = reg.checkpoint()
        p2 = reg.alloc(512, 16)
        assert p2 % 16 == 0
        assert reg.rollback(cp)
        st = reg.stats()
        assert st.used_bytes == 64 and st.active_blocks == 1
        assert st.used_bytes + st.remaining_bytes == st.total_capacity
        reg.reset()
        assert reg.stats().used_bytes == 0
        assert not reg.rollback(cp)
        print(f"PASS: Python ctypes FFI smoke test passed (cap={st.total_capacity} B).")
