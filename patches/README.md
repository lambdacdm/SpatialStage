# Third-Party Dependencies & Local Patches

`third_party/` is excluded from Git to keep repository history lightweight and clean.
To reproduce the exact third-party checkout on a fresh clone:

```powershell
# 1. Dear ImGui (v1.93.2 WIP)
git clone https://github.com/ocornut/imgui.git third_party/imgui
git -C third_party/imgui checkout 34e18a4b854a19f7fe8bb4e1185d3e332ab0950f

# 2. AOMedia OAR / OBR v2 + local MSVC / 3OA-only patch
git clone https://github.com/AOMediaCodec/oar.git third_party/oar
git -C third_party/oar checkout 3ef592f218db94c474d4156d0e066115925b9717
git -C third_party/oar apply ../../patches/oar-msvc-3oa.patch

# 3. Lua 5.4.7 (MIT) & libmysofa v1.3.5 (BSD-3-Clause, sparse checkout + HDF5 hardening patch)
powershell -ExecutionPolicy Bypass -File .\scripts\setup_deps.ps1
```

- `oar-msvc-3oa.patch`: Fixes MSVC C++20 compatibility and enables `OBR_EMBED_3OA_ONLY` (saves ~2.47 MB binary size) while passing all 73 upstream OBR unit tests.
- `libmysofa-hardening.patch`: Hardens the 8-file HDF5 reader (`256 MiB` allocation caps + overflow-safe dimension products, `64 MiB` OHDR offset cap, 64-bit `mysofa_seek`/`mysofa_tell`, recursion depth guards in datatype & fractal heap indirect blocks, `isdigit((unsigned char)*p)` MSVC Debug safety, `mysofa_free` error cleanup, 32-bit float + 64-bit double dataset support, and iterative `gcolFree`).
