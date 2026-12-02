#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-2.1-or-later
"""Alpha-4: vkd3d-proton (Direct3D 12 on Vulkan) as the system's d3d12, for every 64-bit program.

The upstream release (https://github.com/HansKristian-Work/vkd3d-proton, LGPL-2.1-or-later), pinned by SHA-256 in
product-assets.lock.json ("vkd3d-proton"), unmodified: x64/d3d12.dll and x64/d3d12core.dll, each checked against the
digest below. tools/build-wine-hardware.py stages them in system32 with DllOverrides "d3d12" and "d3d12core" =
"native,builtin", so a Direct3D 12 program no longer needs its own copy beside it (Virtua Fighter 3 Recomp ships
3.1 in its folder; a program's own copy still wins, as on Windows).

What makes it work in OrbisDesk, all outside these files:
- its swap chains go through DXVK's dxgi (tools/build-dxgi-hw.py: a queue offering IDXGIVkSwapChainFactory);
- SDL3 and other programs read the adapter's driver version through Wine's dxgi (CheckInterfaceSupport answered by
  DXVK's adapter, tools/build-dxgi-hw.py);
- vkd3d-proton loads winevulkan.dll directly; winevulkan's exported vkGetInstanceProcAddr hands it the Khronos
  loader's, so MangoHud's layer sees its swap chains (tools/build-winevulkan-hw.py).
Not staged: x86 (32-bit). A 32-bit program in explorer's 32-bit world gets Wine's builtin i386 dxgi, which has no
vkd3d-proton swap chain path (only the 64-bit dxgi is revised), and would fault in d3d12_swapchain_create as 64-bit
did before 05.01. 32-bit Direct3D 12 programs are rare (Direct3D 12 needs Windows 10).

The archive is a .tar.zst: read with Python's zstandard module, else zstd, else (under WSL) Windows' own tar.exe,
which has libzstd. Each extracted DLL is checked against its pinned digest, whichever tool read it.
Output: out/vkd3d-proton/x64/{d3d12,d3d12core}.dll and manifest.json.
"""
import hashlib,io,json,pathlib,shutil,subprocess,tarfile,tempfile
ROOT=pathlib.Path(__file__).resolve().parents[1]
VERSION='3.1'
spec=json.loads((ROOT/'product-assets.lock.json').read_text())['downloads']['vkd3d-proton']
ARCHIVE=ROOT/spec['path']
DLLS={'x64/d3d12.dll':'502694a5fd5e06381ef2cdb33359c5948b6a012938902ddc9e9b381841bc0ce7',
      'x64/d3d12core.dll':'0dfd690a39ef8361ca3b64e9fd8e945b27d2c568dac5dc0dce1a45abf65914cc'}
out=ROOT/'out/vkd3d-proton'
def sha(path):return hashlib.sha256(pathlib.Path(path).read_bytes()).hexdigest()
if not ARCHIVE.exists():raise SystemExit('vkd3d-proton archive missing: download '+spec['url']+' to '+str(ARCHIVE))
if sha(ARCHIVE)!=spec['sha256']:raise SystemExit('vkd3d-proton archive differs from product-assets.lock.json')

def members():
    """{name: bytes} of the DLLs wanted, from the .tar.zst"""
    wanted={'vkd3d-proton-%s/%s'%(VERSION,k):k for k in DLLS}
    try:
        import zstandard
        with open(ARCHIVE,'rb') as f:data=zstandard.ZstdDecompressor().stream_reader(f).read()
    except ImportError:
        data=None
        if shutil.which('zstd'):
            data=subprocess.run(['zstd','-dc',str(ARCHIVE)],check=True,capture_output=True).stdout
    if data is not None:
        found={}
        with tarfile.open(fileobj=io.BytesIO(data)) as archive:
            for name,key in wanted.items():
                member=archive.getmember(name)
                if not member.isfile():raise SystemExit('Unexpected archive entry: '+name)
                found[key]=archive.extractfile(member).read()
        return found
    windows_tar=pathlib.Path('/mnt/c/Windows/System32/tar.exe')
    if not windows_tar.exists():
        raise SystemExit('No zstd reader: install python3-zstandard or zstd (or run under WSL, where Windows tar.exe has one)')
    with tempfile.TemporaryDirectory(prefix='vkd3d-proton-',dir=ROOT/'build') as tmp:
        win=lambda p:subprocess.check_output(['wslpath','-w',str(p)],text=True).strip()
        subprocess.run([str(windows_tar),'-xf',win(ARCHIVE),'-C',win(tmp)]+list(wanted),check=True)
        return {key:(pathlib.Path(tmp)/name).read_bytes() for name,key in wanted.items()}

files={}
for key,data in members().items():
    digest=hashlib.sha256(data).hexdigest()
    if digest!=DLLS[key]:raise SystemExit('vkd3d-proton %s differs from its pinned digest: %s'%(key,digest))
    target=out/key;target.parent.mkdir(parents=True,exist_ok=True);target.write_bytes(data)
    files[key]={'path':key,'sha256':sha(target)}
manifest={'schema_version':1,'version':VERSION,'source':'https://github.com/HansKristian-Work/vkd3d-proton/releases/tag/v'+VERSION,
          'archive_sha256':spec['sha256'],'license':'LGPL-2.1-or-later','files':files,'not_staged':'x86 (see the builder)',
          'builder_sha256':sha(pathlib.Path(__file__))}
(out/'manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
print(json.dumps({'version':VERSION,'files':len(files)}))
