# What the Vulkan device is built with

Descent 3MASTERED carries these itself: a build fetches nothing, and the game links
to no Vulkan import library. `vulkan-1.dll` is looked for when `-vulkan` is asked for,
and without it the game goes on with OpenGL.

| Component | Upstream | Revision | What is here |
|---|---|---|---|
| Vulkan-Headers | KhronosGroup/Vulkan-Headers | `8864cdc896bbc2a9b6eb36b3218fc9ef57908d77` (`vulkan-sdk-1.4.350.1`) | `include/`, `LICENSE.md`, `LICENSES/` |
| Volk | zeux/volk | `3ca312a4f38baa63d8006b6905abbeeb89c8087d` (`1.4.350`) | `volk.h`, `volk.c`, `LICENSE.md` |
| Vulkan Memory Allocator | GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator | `3aa921224c154a0d2c43912bc88e1c42ce1f7607` (`v3.4.0`) | `vk_mem_alloc.h`, `LICENSE.txt` |
| glslang | KhronosGroup/glslang | 15.2.0, as the library itself says; the commit is not known | `../glslang`: headers, `LICENSE.txt` and 64-bit release libraries for MSVC |

The first three are held to their revisions by `dependencies.lock.cmake` and
`dependency-files.sha256`. To check that nothing in them has changed:

    cmake -P thirdparty/vulkan/verify_dependencies.cmake

glslang is part of the game, not of the build: the renderer writes its shaders as it
goes, and they are translated to SPIR-V while the game runs and kept in `vulkan-cache`.
Its libraries came ready made, from a build of ShaderGlass. Whoever has other needs of
them (another compiler, a debug build, a known commit) can build glslang with
`ENABLE_OPT=OFF` and put `glslang.lib` and `glslang-default-resource-limits.lib` in
their place, with the headers that belong to them.

Volk is compiled once, with `VOLK_IMPLEMENTATION`, and the allocator once, with
`VMA_IMPLEMENTATION`; no other file may define either.
