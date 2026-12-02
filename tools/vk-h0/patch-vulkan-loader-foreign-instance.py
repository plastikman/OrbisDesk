#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""alpha-4: the x64 Khronos loader answers vkGetInstanceProcAddr for a winevulkan instance it did not create.

    python3 patch-vulkan-loader-foreign-instance.py Vulkan-Loader/loader/trampoline.c

OrbisDesk's system32\\vulkan-1.dll is the Khronos loader (W086, for MangoHud's implicit layer) and its only driver
is winevulkan. vkd3d-proton (a game's own d3d12.dll/d3d12core.dll, VF3 recomp) loads winevulkan.dll directly and
creates its VkInstance there; for a D3D12 swap chain DXVK's dxgi (system32\\dxvk_dxgi.dll, which loads vulkan-1)
creates the surface for that instance through vulkan-1's vkGetInstanceProcAddr. The loader does not know the
handle and aborts on purpose (W303 05.01 run-0067: "vkGetInstanceProcAddr: Invalid instance", abort from
vulkan-1.dll+393c2 under dxvk_dxgi). Under Proton vulkan-1 is Wine's builtin, a thin forwarder to winevulkan, so
the same handle works there. Here an instance the loader does not know can only come from winevulkan when
winevulkan is loaded: the query goes to winevulkan's own vkGetInstanceProcAddr (no layers for that instance, as
for any application that uses winevulkan directly). Without winevulkan in the process the loader still aborts.
The text it replaces is checked; on a mismatch nothing is written.
"""
import pathlib, sys

if len(sys.argv) != 2:
    raise SystemExit(__doc__)
path = pathlib.Path(sys.argv[1])
text = path.read_text()
marker = 'OrbisDesk foreign winevulkan instance v1'
if marker in text:
    print(path, 'already patched')
    raise SystemExit(0)
old = '''        struct loader_instance *ptr_instance = loader_get_instance(instance);
        // If we've gotten here and the pointer is NULL, it's invalid
        if (ptr_instance == NULL) {
            loader_log('''
new = '''        struct loader_instance *ptr_instance = loader_get_instance(instance);
#if defined(_WIN32)
        /* OrbisDesk foreign winevulkan instance v1: an instance this loader did not create, while winevulkan (its
         * only driver) is loaded, was created by winevulkan directly (vkd3d-proton); winevulkan answers for it. */
        if (ptr_instance == NULL) {
            static PFN_vkGetInstanceProcAddr winevulkan_gipa;
            HMODULE winevulkan = GetModuleHandleW(L"winevulkan.dll");
            if (winevulkan_gipa == NULL && winevulkan != NULL)
                winevulkan_gipa = (PFN_vkGetInstanceProcAddr)(void *)GetProcAddress(winevulkan, "vkGetInstanceProcAddr");
            if (winevulkan != NULL && winevulkan_gipa != NULL) return winevulkan_gipa(instance, pName);
        }
#endif
        // If we've gotten here and the pointer is NULL, it's invalid
        if (ptr_instance == NULL) {
            loader_log('''
if text.count(old) != 1:
    raise SystemExit(f'NOT APPLIED: {path}: expected one invalid-instance branch in vkGetInstanceProcAddr, found {text.count(old)}')
path.write_text(text.replace(old, new))
print(path, 'patched')
