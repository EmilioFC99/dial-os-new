"""Non-destructive atomic microSD deployment and stock boot escape-hatch helpers."""

from __future__ import annotations

import hashlib
import os
import sys
from pathlib import Path

from tools.dial_os_mac.elf import verify_mips_nan2008_binary

MACOS_FCNTL_NOCACHE = 48  # F_NOCACHE on macOS (fcntl.h)


def _fsync_directory(directory: Path) -> None:
    """Flush directory entry metadata (e.g. atomic rename) to the backing volume."""
    try:
        directory_descriptor = os.open(directory, os.O_RDONLY)
    except OSError:
        return
    try:
        os.fsync(directory_descriptor)
    except OSError:
        pass
    finally:
        os.close(directory_descriptor)


def _read_file_uncached(file_path: Path) -> bytes:
    """Read file_path bypassing the macOS unified buffer cache when supported."""
    file_descriptor = os.open(file_path, os.O_RDONLY)
    try:
        if sys.platform == "darwin":
            try:
                import fcntl

                fcntl.fcntl(file_descriptor, MACOS_FCNTL_NOCACHE, 1)
            except OSError:
                pass
        chunks: list[bytes] = []
        while True:
            chunk = os.read(file_descriptor, 1024 * 1024)
            if not chunk:
                break
            chunks.append(chunk)
        return b"".join(chunks)
    finally:
        os.close(file_descriptor)


def _list_external_volumes(volumes_root: Path) -> list[Path]:
    if not volumes_root.is_dir():
        return []
    candidates: list[Path] = []
    for entry in sorted(volumes_root.iterdir(), key=lambda item: item.name):
        if entry.name.startswith("."):
            continue
        if entry.is_symlink() or not entry.is_dir():
            continue
        candidates.append(entry)
    return candidates


def resolve_sdcard_volume(
    explicit_volume: Path | None,
    volumes_root: Path = Path("/Volumes"),
) -> Path:
    """Resolve the target microSD volume, refusing to guess when ambiguous."""
    if explicit_volume is not None:
        if not explicit_volume.is_dir():
            raise RuntimeError(f"Specified SD-card volume does not exist: {explicit_volume}")
        return explicit_volume

    candidates = _list_external_volumes(volumes_root)
    if not candidates:
        raise RuntimeError(
            f"No external microSD volume found under {volumes_root}. Insert the card or pass --volume."
        )
    if len(candidates) > 1:
        names = ", ".join(candidate.name for candidate in candidates)
        raise RuntimeError(
            f"Multiple external volumes mounted under {volumes_root}: {names}. "
            "Refusing to guess; pass --volume <PATH>."
        )
    return candidates[0]


def deploy_ui_binary_to_sdcard(
    binary_path: Path,
    sdcard_volume: Path,
    clear_stock_flag: bool = False,
) -> tuple[Path, bool]:
    """Atomically deploy a verified MIPS32r2 NAN2008 binary to <volume>/.dial-os/mq_ui."""
    verify_mips_nan2008_binary(binary_path)

    if not sdcard_volume.is_dir():
        raise RuntimeError(f"SD-card volume is not a directory: {sdcard_volume}")

    dialos_directory = sdcard_volume / ".dial-os"
    dialos_directory.mkdir(parents=True, exist_ok=True)

    staging_path = dialos_directory / ".mq_ui.tmp"
    target_path = dialos_directory / "mq_ui"
    binary_bytes = binary_path.read_bytes()

    with staging_path.open("wb") as staging_handle:
        staging_handle.write(binary_bytes)
        staging_handle.flush()
        os.fsync(staging_handle.fileno())

    staging_path.chmod(0o755)
    os.replace(staging_path, target_path)
    _fsync_directory(dialos_directory)

    expected_sha256 = hashlib.sha256(binary_bytes).hexdigest()
    actual_sha256 = hashlib.sha256(_read_file_uncached(target_path)).hexdigest()
    if actual_sha256 != expected_sha256:
        raise RuntimeError(
            f"Deployed binary read-back mismatch on {target_path}: "
            f"expected sha256={expected_sha256}, actual sha256={actual_sha256}"
        )

    use_stock_path = dialos_directory / "use_stock"
    stock_flag_warning = False
    if use_stock_path.exists():
        if clear_stock_flag:
            use_stock_path.unlink()
        else:
            stock_flag_warning = True

    return target_path, stock_flag_warning


def set_stock_boot_mode(sdcard_volume: Path, use_stock: bool) -> Path:
    """Create or remove <volume>/.dial-os/use_stock without touching any other files."""
    if not sdcard_volume.is_dir():
        raise RuntimeError(f"SD-card volume is not a directory: {sdcard_volume}")

    dialos_directory = sdcard_volume / ".dial-os"
    flag_path = dialos_directory / "use_stock"
    if use_stock:
        dialos_directory.mkdir(parents=True, exist_ok=True)
        flag_path.write_text("1\n", encoding="utf-8")
    elif flag_path.exists():
        flag_path.unlink()

    return flag_path
