from importlib.metadata import PackageNotFoundError, version
import re
import sys


MIN_FATFS_NG_VERSION = (0, 1, 15)


def _installed_version():
    try:
        return version("fatfs-ng")
    except PackageNotFoundError:
        return None


def _parse_version_tuple(raw):
    if not raw:
        return None
    parts = [int(p) for p in re.findall(r"\d+", raw)[:3]]
    while len(parts) < 3:
        parts.append(0)
    return tuple(parts)


def _check_imports():
    try:
        from fatfs import (Partition, RamDisk, create_extended_partition,
                           create_esp32_wl_image, calculate_esp32_wl_overhead,
                           is_esp32_wl_image, extract_fat_from_esp32_wl)
        from fatfs.partition_extended import PartitionExtended
        from fatfs.wrapper import pyf_mkfs, PY_FR_OK
        return True
    except ImportError:
        return False


installed_version = _installed_version()
parsed_version = _parse_version_tuple(installed_version)
if parsed_version is None or parsed_version < MIN_FATFS_NG_VERSION or not _check_imports():
    min_str = ".".join(str(x) for x in MIN_FATFS_NG_VERSION)
    raise RuntimeError(
        "fatfs-shim: build dependency fatfs-ng>="
        f"{min_str} is required (installed: "
        f"{installed_version or 'none'}). Run:\n"
        f"  {sys.executable} -m pip install -r requirements-build.txt"
    )
