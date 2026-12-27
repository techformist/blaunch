"""Embed a Windows .ico file as RT_ICON / RT_GROUP_ICON (ID 1) in a PE executable."""

import ctypes
from ctypes import wintypes
from pathlib import Path
import struct
import sys

RT_ICON = 3
RT_GROUP_ICON = 14
LANG_NEUTRAL = 0

kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
kernel32.BeginUpdateResourceW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL]
kernel32.BeginUpdateResourceW.restype = wintypes.HANDLE
kernel32.UpdateResourceW.argtypes = [
    wintypes.HANDLE,
    wintypes.LPCWSTR,
    wintypes.LPCWSTR,
    wintypes.WORD,
    wintypes.LPVOID,
    wintypes.DWORD,
]
kernel32.UpdateResourceW.restype = wintypes.BOOL
kernel32.EndUpdateResourceW.argtypes = [wintypes.HANDLE, wintypes.BOOL]
kernel32.EndUpdateResourceW.restype = wintypes.BOOL


def make_int_resource(res_id: int) -> wintypes.LPCWSTR:
    return ctypes.cast(ctypes.c_void_p(res_id), wintypes.LPCWSTR)


def embed_icon(exe_path: Path, ico_path: Path, group_id: int = 1) -> None:
    raw = ico_path.read_bytes()
    reserved, img_type, count = struct.unpack_from("<HHH", raw, 0)
    if reserved != 0 or img_type != 1 or count == 0:
        raise ValueError(f"Invalid ICO header in {ico_path}")

    entries = []
    pos = 6
    for idx in range(count):
        width, height, color_count, res, planes, bit_count, size, offset = struct.unpack_from(
            "<BBBBHHII", raw, pos
        )
        pos += 16
        img_bytes = raw[offset : offset + size]
        if len(img_bytes) != size:
            raise ValueError(f"Truncated ICO image entry {idx} in {ico_path}")
        entries.append((width, height, color_count, res, planes or 1, bit_count or 32, size, img_bytes))

    handle = kernel32.BeginUpdateResourceW(str(exe_path), False)
    if not handle:
        err = ctypes.get_last_error()
        raise OSError(err, f"BeginUpdateResourceW failed for {exe_path}")

    committed = False
    try:
        grp_header = struct.pack("<HHH", 0, 1, len(entries))
        grp_body = bytearray(grp_header)
        for icon_id, (width, height, color_count, res, planes, bit_count, size, img_bytes) in enumerate(entries, start=1):
            buf = ctypes.create_string_buffer(img_bytes, size)
            if not kernel32.UpdateResourceW(
                handle,
                make_int_resource(RT_ICON),
                make_int_resource(icon_id),
                LANG_NEUTRAL,
                buf,
                size,
            ):
                err = ctypes.get_last_error()
                raise OSError(err, f"UpdateResourceW(RT_ICON, {icon_id}) failed")
            grp_body.extend(
                struct.pack("<BBBBHHIH", width, height, color_count, res, planes, bit_count, size, icon_id)
            )

        grp_bytes = bytes(grp_body)
        grp_buf = ctypes.create_string_buffer(grp_bytes, len(grp_bytes))
        if not kernel32.UpdateResourceW(
            handle,
            make_int_resource(RT_GROUP_ICON),
            make_int_resource(group_id),
            LANG_NEUTRAL,
            grp_buf,
            len(grp_bytes),
        ):
            err = ctypes.get_last_error()
            raise OSError(err, f"UpdateResourceW(RT_GROUP_ICON, {group_id}) failed")

        committed = True
    finally:
        if not kernel32.EndUpdateResourceW(handle, not committed):
            if committed:
                err = ctypes.get_last_error()
                raise OSError(err, f"EndUpdateResourceW failed for {exe_path}")


def main() -> None:
    if len(sys.argv) != 3:
        raise SystemExit("Usage: set_icon.py <exe_path> <ico_path>")
    exe_path = Path(sys.argv[1]).resolve()
    ico_path = Path(sys.argv[2]).resolve()
    embed_icon(exe_path, ico_path)
    print(f"Embedded {ico_path.name} into {exe_path}")


if __name__ == "__main__":
    main()
