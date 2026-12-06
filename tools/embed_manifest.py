import ctypes
from ctypes import wintypes
import sys


def embed_manifest(exe_path: str, manifest_path: str) -> None:
    with open(manifest_path, "rb") as f:
        data = f.read()
    if not data:
        raise RuntimeError(f"Manifest file is empty: {manifest_path}")

    k32 = ctypes.WinDLL("kernel32", use_last_error=True)
    k32.BeginUpdateResourceW.argtypes = [wintypes.LPCWSTR, wintypes.BOOL]
    k32.BeginUpdateResourceW.restype = wintypes.HANDLE
    k32.UpdateResourceW.argtypes = [
        wintypes.HANDLE,
        ctypes.c_void_p,
        ctypes.c_void_p,
        wintypes.WORD,
        wintypes.LPVOID,
        wintypes.DWORD,
    ]
    k32.UpdateResourceW.restype = wintypes.BOOL
    k32.EndUpdateResourceW.argtypes = [wintypes.HANDLE, wintypes.BOOL]
    k32.EndUpdateResourceW.restype = wintypes.BOOL

    h_res = k32.BeginUpdateResourceW(exe_path, False)
    if not h_res:
        raise ctypes.WinError(ctypes.get_last_error())

    # RT_MANIFEST = 24, CREATEPROCESS_MANIFEST_RESOURCE_ID = 1, MAKELANGID(LANG_ENGLISH=9, SUBLANG_ENGLISH_US=1) = 1033
    buf = ctypes.create_string_buffer(data, len(data))
    ok = k32.UpdateResourceW(
        h_res,
        ctypes.c_void_p(24),
        ctypes.c_void_p(1),
        wintypes.WORD(1033),
        buf,
        wintypes.DWORD(len(data)),
    )
    if not ok:
        err = ctypes.get_last_error()
        k32.EndUpdateResourceW(h_res, True)
        raise ctypes.WinError(err)

    if not k32.EndUpdateResourceW(h_res, False):
        raise ctypes.WinError(ctypes.get_last_error())

    print(f"Embedded RT_MANIFEST ({len(data)} bytes) into {exe_path}")


if __name__ == "__main__":
    if len(sys.argv) != 3:
        raise SystemExit("Usage: embed_manifest.py <exe_path> <manifest_path>")
    embed_manifest(sys.argv[1], sys.argv[2])
