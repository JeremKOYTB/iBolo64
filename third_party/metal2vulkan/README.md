# metal2vulkan

Translates Metal's shaders and calls for Vulkan; used by reims-vgpu. From
https://github.com/steelbrain/metal2vulkan at revision `e57bd01c3643bb89bf70814d7563ec0b1d899fa2`,
GPL-2.0-or-later OR LGPL-3.0-or-later (see the license files).

The sources are not in this repository: `scripts/fetch-deps.ps1` fetches that revision into
`_deps/src/metal2vulkan`, applies `metal2vulkan.patch` and checks that the result is the expected one.
The patch holds the changes that iDroid (https://github.com/tiann/iDroid, `gpu/patches/metal2vulkan` at
`648bf35baa699f8a814e8c61c16670a692cc7757`) makes, and those of this project on top.

To change it, see `third_party/reims-vgpu/README.md`.