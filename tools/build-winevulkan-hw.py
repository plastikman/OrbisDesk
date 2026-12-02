#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Build the hardware variant of Wine's 64-bit winevulkan.dll (PE64).

Alpha-4 (Virtua Fighter 3 Recomp on Direct3D 12, 05.12: MangoHud's toggle did nothing). vkd3d-proton
(libs/d3d12core/main.c load_modules_once) loads winevulkan.dll before vulkan-1.dll "to bypass issues with
third-party overlays hooking the Vulkan loader", so its instance and device never pass through the Khronos loader
(system32\\vulkan-1.dll, W086) and MangoHud's implicit layer never sees its swap chain: run-0111 has a
libMangoHud.dll load for each of DXVK dxgi's five instances and none for vkd3d-proton's. On Windows there is no
winevulkan and vkd3d-proton takes vulkan-1 with its layers.

Here winevulkan.dll's exported vkGetInstanceProcAddr (the entry point a program that loads winevulkan.dll directly
uses; the loader uses vk_icdGetInstanceProcAddr) hands such a program the Khronos loader's vkGetInstanceProcAddr, so
its instances and devices are the loader's, with MangoHud. Kept on winevulkan's own path:
- vk_icdGetInstanceProcAddr and the global table's vkGetInstanceProcAddr (the loader's own queries);
- a VkInstance winevulkan made itself (its ICD magic), as tools/vk-h0/patch-vulkan-loader-foreign-instance.py asks
  for one (that patch calls this export with such an instance: no recursion);
- vulkan-1.dll that is Wine's builtin (its vkGetInstanceProcAddr forwards here) or missing;
- ORBISDESK_VK_DIRECT=1 in the environment (the old direct path, a diagnostic control).
Same method as build-dxgi-hw.py: the pinned sources copied to an overlay and revised there; the revised object
compiled with the exact command the pinned Wine build uses (make -n), only with the overlay source and a separate
output. tools/build-wine-hardware.py stages out/winevulkan-hw/winevulkan.dll as the 64-bit winevulkan.
"""
import hashlib,json,pathlib,shutil,subprocess
ROOT=pathlib.Path(__file__).resolve().parents[1]
SOURCE=ROOT/'.deps/wine/source';BUILD=ROOT/'.deps/wine/runtime/build'
overlay=ROOT/'.deps/wine/winevulkan-hw-overlay';work=ROOT/'build/winevulkan-hw';out=ROOT/'out/winevulkan-hw'
UNITS=('loader',)
ARCH='x86_64-windows'
def sha(path):return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()
commit=subprocess.check_output(['git','-C',str(SOURCE),'rev-parse','HEAD'],text=True).strip()
if commit!=json.loads((ROOT/'sources.lock.json').read_text())['sources']['wine']['commit']:
    raise SystemExit('Wine source is not the pinned revision')
if overlay.exists():shutil.rmtree(overlay)
shutil.copytree(SOURCE/'dlls/winevulkan',overlay)
for folder in (work,out):folder.mkdir(parents=True,exist_ok=True)
revisions=[]
def revise(path,old,new,why):
    target=overlay/path;text=target.read_text()
    if text.count(old)!=1:raise SystemExit('Unexpected context in '+path+': '+old[:60])
    target.write_text(text.replace(old,new));revisions.append({'path':path,'why':why})

revise('loader.c','''static const struct vulkan_func vk_global_dispatch_table[] =
{''','''/* OrbisDesk alpha-4: winevulkan's own vkGetInstanceProcAddr; the exported one may hand out the loader's */
static PFN_vkVoidFunction WINAPI wine_vk_instance_proc_addr(VkInstance instance, const char *name);

static const struct vulkan_func vk_global_dispatch_table[] =
{''','Declare winevulkan\'s own vkGetInstanceProcAddr.')
revise('loader.c','''    {"vkGetInstanceProcAddr", &vkGetInstanceProcAddr},
};''','''    {"vkGetInstanceProcAddr", &wine_vk_instance_proc_addr},
};''','The global table (the loader\'s queries) keeps winevulkan\'s own.')
revise('loader.c','''PFN_vkVoidFunction WINAPI vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    void *func;
''','''static PFN_vkVoidFunction WINAPI wine_vk_instance_proc_addr(VkInstance instance, const char *name)
{
    void *func;
''','winevulkan\'s own vkGetInstanceProcAddr, renamed.')
revise('loader.c','''PFN_vkVoidFunction WINAPI vkGetDeviceProcAddr(VkDevice device, const char *name)
{''','''/* OrbisDesk alpha-4 (tools/build-winevulkan-hw.py): a program that loads winevulkan.dll itself (vkd3d-proton) gets
 * the Khronos loader's vkGetInstanceProcAddr, so its instances pass through the loader and its layers (MangoHud),
 * as on Windows. */
static PFN_vkGetInstanceProcAddr pw_loader_gipa;

static BOOL CALLBACK pw_find_loader(INIT_ONCE *once, void *param, void **context)
{
    char direct[8];
    HMODULE module;
    void *gipa;

    if (GetEnvironmentVariableA("ORBISDESK_VK_DIRECT", direct, sizeof(direct)) && direct[0] == '1')
    {
        ERR("PWVK direct winevulkan: ORBISDESK_VK_DIRECT=1, no loader or layers for programs that load winevulkan.dll\\n");
        return TRUE;
    }
    if (!(module = LoadLibraryW(L"vulkan-1.dll")))
    {
        ERR("PWVK direct winevulkan: no vulkan-1.dll, error %lu: winevulkan answers\\n", GetLastError());
        return TRUE;
    }
    gipa = (void *)GetProcAddress(module, "vkGetInstanceProcAddr");
    if (!gipa || gipa == (void *)vkGetInstanceProcAddr)
    {
        ERR("PWVK direct winevulkan: vulkan-1.dll %p is Wine's builtin: winevulkan answers\\n", module);
        FreeLibrary(module);
        return TRUE;
    }
    pw_loader_gipa = gipa;
    ERR("PWVK direct winevulkan: vkGetInstanceProcAddr through the Khronos loader (vulkan-1.dll %p): its layers apply\\n", module);
    return TRUE;
}

PFN_vkVoidFunction WINAPI vkGetInstanceProcAddr(VkInstance instance, const char *name)
{
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;

    /* an instance winevulkan made itself (the loader's foreign-instance path asks for those): its own answer */
    if (instance && ((struct vulkan_client_object *)instance)->loader_magic == VULKAN_ICD_MAGIC_VALUE)
        return wine_vk_instance_proc_addr(instance, name);
    InitOnceExecuteOnce(&once, pw_find_loader, NULL, NULL);
    if (pw_loader_gipa) return pw_loader_gipa(instance, name);
    return wine_vk_instance_proc_addr(instance, name);
}

PFN_vkVoidFunction WINAPI vkGetDeviceProcAddr(VkDevice device, const char *name)
{''','The exported vkGetInstanceProcAddr goes through the Khronos loader.')
revise('loader.c','''     * to the older vkGetInstanceProcAddr.
     */
    return vkGetInstanceProcAddr(instance, name);''','''     * to the older vkGetInstanceProcAddr.
     * OrbisDesk alpha-4: winevulkan's own (the exported one may hand out the loader's).
     */
    return wine_vk_instance_proc_addr(instance, name);''','The ICD entry keeps winevulkan\'s own vkGetInstanceProcAddr.')

dry=subprocess.run(['make','-n']+[f'-W../../source/dlls/winevulkan/{u}.c' for u in UNITS]+
                   [f'dlls/winevulkan/{ARCH}/winevulkan.dll'],cwd=BUILD,capture_output=True,text=True,check=True).stdout
dry=dry.replace('\\\n',' ')
commands=[]
for line in dry.splitlines():
    if 'dlls/winevulkan/' not in line:continue
    for u in UNITS:line=line.replace(f'../../source/dlls/winevulkan/{u}.c',str(overlay/(u+'.c')))
    # Only the revised unit and the link go to work/; the other objects are the pinned build's.
    for name in [u+'.o' for u in UNITS]+['winevulkan.dll']:
        line=line.replace(f'dlls/winevulkan/{ARCH}/'+name,str(work/name))
    commands.append(line)
if not all(any(str(overlay/(u+'.c')) in c for c in commands) for u in UNITS) or not any(str(work/'winevulkan.dll') in c for c in commands):
    raise SystemExit('make -n did not give the winevulkan commands:\n'+dry[-2000:])
for command in commands:
    run=subprocess.run(command,shell=True,cwd=BUILD,capture_output=True,text=True)
    if run.returncode:raise SystemExit(command[:300]+'\n'+run.stdout+run.stderr)
    if 'warning' in run.stderr:print(run.stderr)
target=out/'winevulkan.dll';shutil.copyfile(work/'winevulkan.dll',target)
manifest={'schema_version':1,'wine_commit':commit,'arch':ARCH,'winevulkan':{'path':'winevulkan.dll','sha256':sha(target)},
          'revisions':revisions,'commands':commands,
          'overlay_sha256':{u+'.c':sha(overlay/(u+'.c')) for u in UNITS},
          'builder_sha256':sha(pathlib.Path(__file__))}
(out/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
print(json.dumps({'winevulkan':str(target.relative_to(ROOT)),'sha256':manifest['winevulkan']['sha256'],'revisions':len(revisions)}))
