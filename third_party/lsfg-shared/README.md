# lsfg-shared

What the Vulkan (lsfg-vk) and the Deko3D/Drako3D (lsfg-deko3d) frame generation share for the Lossless.dll of Lossless
Scaling 3.3 and later. That version has its shaders as Direct3D 11 bytecode only, and brings LSFG 4.

- `lsfg/dxbc.hpp`: translates the DLL's compute shaders to SPIR-V on the console, with DXVK's translator in `dxvk/`
  (https://github.com/doitsujin/dxvk, as packaged by https://github.com/PancakeTAS/dxbc, 78ab59a8), under the zlib licence in
  `dxvk/LICENSE.md`. Altered from the original, marked "Altered:" in the source: the minimum precision hint of Direct3D 11 is
  kept, and marks the results of min16float instructions RelaxedPrecision. `dxvk/include/vulkan/vulkan.h` stands in for the
  Vulkan headers.
- `lsfg/dll.hpp`: whether a Lossless.dll has shaders in half precision, which those versions don't.
- `lsfg/lsfg4.hpp`: LSFG 4's network, as images and passes that either library runs. Its first two shaders are ours
  (`shaders/`, compiled into `src/lsfg4_shaders.hpp` with `glslc -O --target-env=vulkan1.1`).

Nothing from Lossless Scaling is in this folder: the other shaders come from the user's own Lossless.dll.
