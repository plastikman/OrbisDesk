# Product builds, releases and the development branch

[English](RELEASES.md) | [Español](RELEASES-es.md)

## Status and scope

As of 2026-11-10, the **complete GitHub-hosted product build succeeds**. `Build PKG and release` supports cold builds, verified dependency caches and pinned prebuilt release blocks, separately from the diagnostic matrix. The product base is W303, with the runtime embedded in the PKG. It uses hosted runners and does not copy a developer build tree or use the home PS4. A missing prerequisite, compilation error, package error or inconsistent runtime fails the run and prevents publication.

The product `build` job and prebuilt-block jobs now target the Kubernetes ARC scale set `orbisdesk-build`. GitOps mounts the existing NFS build-cache PVC at `/orbis-cache`; OrbisDesk uses the isolated `/orbis-cache/deps/orbisdesk/sha256` directory for locked downloads and prebuilt GitHub release assets. Every NFS hit is checked against its pinned SHA-256 and, for release assets, its locked size before use. The first miss downloads from the pinned source and fills NFS; later jobs can reuse it. `cache_mode=cold` still rebuilds both dependency blocks, but may reuse verified archive files from NFS. PR checks and release publication remain on GitHub-hosted runners. Deploy the GitOps `orbisdesk-build` scale set before merging the workflow change.

Build success is separate from publication and runtime acceptance. Identify every candidate by the workflow's source SHA, assigned SFO version, `product-evidence-*` and `product-candidate-*` artifacts. W303's clean-install console validation does not transfer to every CI candidate. The dated pilot sections below retain the earlier failures and their resolutions.

## Manual pilot

Open **Actions → Build PKG and release → Run workflow**. The workflow must already exist on the default branch; build-only fixes can be tested from their pushed branch before merging:

1. Select the branch to test, for example `ci/release-llvm-lit`, or `main` for the integrated recipe.
2. Leave `publish` unchecked for the first build-only pilot and keep `cache_mode=reuse`. Select `cold` when deliberately rebuilding all dependency blocks.
3. Run the workflow. Download `product-evidence-*` even when the build fails. The last `product-*` phase and its log identify the next portability problem.
4. On success, inspect `product-candidate-*`, its hashes and the complete runtime. Test the exact candidate on the emulator and/or console as appropriate; building is not boot validation.
5. For a published candidate, first merge the tested fix through `dev` to `main`, then select `main` and run manually with `publish` checked. This makes a new clean build at that run's SHA; it does not promote a previously tested binary or carry over hardware acceptance.

The actor and rerun actor of manual runs must both equal the repository owner. Other writers may still see GitHub's Run workflow button, but authorization fails before building. Manual build-only runs (`publish=false`) accept branch refs; publication and automatic builds require `refs/heads/main`. The authorization script, publisher job condition and publication helper keep that boundary explicit. This is a workflow guard, not a replacement for protecting edits to workflows or `main` itself. See [GitHub contexts](https://docs.github.com/en/actions/reference/workflows-and-actions/contexts).

## Product dependency caches

`cache_mode=reuse` is the manual default and is also used by automatic main builds. `cold` bypasses all three Actions cache restores and the prebuilt release blocks, and rebuilds both dependency blocks; it can still populate verified caches for later runs. On the local runner it may reuse SHA-256-verified archive files from NFS, so cold means rebuild the blocks, not redownload unchanged inputs. A fresh workspace is required in either mode. Caches are restored into isolated `.deps/product-cache/` bundles, not directly over an existing SDK, prefix, Wine source or runtime. The recipe fetches/verifies pinned sources and the SDK before installing any dependency snapshot.

| Cache | Contents | Behavior |
| --- | --- | --- |
| Verified downloads | Explicit locked archives/assets, named by SHA-256 under `.deps/product-downloads` and the local runner's NFS cache | Every consumed file is rehashed; NFS files are copied only after verification, and completed downloads seed the cache for later jobs |
| Graphics | Allowlisted build/source/tool directories under `~/vk-h0`, including libc++, glslang, RADV, both Zink builds, loaders, MangoHud and vkcube | Skip the expensive graphics block only after validating the snapshot; recreate the Python venv each run |
| Host Wine | The complete native build tree/tools, staged base PE files, host closure reports and the sealed prefix package made from that tree | Skip the host build, prefix production and packaging only after validating the snapshot, the complete-tree report and the prefix package |

Each block has its own exact key binding source/SDK pins, recipes, ordered fork patch inputs where relevant, the versions of installed development and toolchain packages, compiler/tool hashes and versions, architecture, build environment and absolute workspace/home paths. The application's commit alone is not a cache key. The block recipes live in [product_blocks.py](../tools/ci/product_blocks.py), which both blocks hash; `build-product.py` is not an input, so changing the later PS4 steps keeps both keys. Changing `build-host-wine-unix.py`, for example, invalidates Wine without invalidating graphics. Shared infrastructure/recipe changes invalidate both; the graphics key includes only the repository files its recipes read (`tools/vk-h0/`, the shadPS4 patches, `pw_telemetry.h`, `project_brand.py`). The Wine key also covers everything that shapes the prefix: the Wine commit and configure arguments (`build-wine.py`), the closure/tree builders, the staging declarations, `build.py` and `fixtures/win32/` (the embedded console fixture), `prepare-host-prefix.py`, `package-wine-prefix.py` and `wine_prefix.py`. The running kernel and unrelated hosted-image packages (browsers, SDKs) are deliberately left out: they change weekly without affecting these outputs and would otherwise make every block stale with each image update; `*-dev` packages, compilers, binutils, MinGW, libc, Python, autotools and pkg-config remain in the key. Fresh Wine source file timestamps are normalized only after checking a clean pinned checkout, preventing a new checkout's timestamps from forcing recompilation of every cached object. Generated outputs retain their producer timestamps and modes.

`product_cache.py` seals each completed block before proceeding to the next stage. After the product step, `always()` save steps retain newly sealed blocks even if console compilation or packaging subsequently failed. Failed/incomplete blocks are not saved. A hit is not uploaded again. Cache manifests record producer commit/run, input identity and a complete file/link inventory; payload and individual file hashes are checked before live restoration. Absolute/traversing archive paths, unexpected archive links, external symlinks, linked destination ancestors, changed payloads and overwrites of existing outputs are rejected. Explicit SDK/source symlinks are permitted only into pinned restored inputs. Restore moves verified staged files into place to avoid retaining a second full expanded copy.

Only fixed dependency mounts are snapshotted. Git metadata, private notes, the graphics venv and the separately restored Vulkan/LLVM source inputs are excluded. The Wine block carries the verified prefix package (`reports/increment15/prefix-package`) because local build W303 showed that a prefix made from a closure-only tree is broken (wineboot could not create ATL's IRegistrar: 141 DLLs unregistered, ShellLink missing, no desktop icons, Start crashed), while the complete tree gave no registration errors; the prefix can therefore only be produced after the expensive complete build. Prefix producer directories, console registries, user documents, console data, final PKGs, SSH keys and the rest of `.deps/` are not cache inputs. A restored prefix package must pass `wine_prefix.validate_package` for the pinned Wine commit and embed exactly the console fixture this run compiled. PS4 adapters, final staging, packaging and distribution checks still execute for the current SHA. `build-provenance.json` includes block reuse/producer identities; caches never transfer Wine boot or hardware acceptance.

Inspect `reports/ci/product-cache-inputs.json`, `product-cache-status.json`, `product-download-cache.json` and the `product-cache-restore-*` / `product-cache-seal-*` phases. They distinguish reused/rebuilt blocks and record restore times and newly sealed archive sizes. The first run normally populates caches; the following run on the same branch/environment can measure savings. New branches/main cannot necessarily read caches produced by a feature branch, and caches can be evicted. See [GitHub cache scope](https://docs.github.com/en/actions/reference/workflows-and-actions/dependency-caching). Use only trusted build triggers for snapshot publication; these checksums provide integrity checks, not signatures or trust in arbitrary PR artifacts.

Local validation covers filesystem roundtrips, preserved modes/times, allowed SDK links, tamper/path/link rejection, cold behavior, source timestamp checks, independent keys and retaining a completed block after later failure. Hosted runs have produced dependency snapshots and demonstrated warm reuse; the dated evidence below records those results. Measure current savings from each run's timings and cache source (`actions-cache`, `prebuilt-release` or rebuilt). Dependency reuse does not establish runtime acceptance.

## Prebuilt dependency blocks

Actions caches are per branch and can be evicted, so a cold product build still pays for the two dependency blocks: the host Wine closure alone took about 53 minutes in run `42554479679`, and a full cold run is estimated at 2.5–3.5 hours on a 4-core hosted runner. The two blocks are also published as GitHub Release assets, keyed by their inputs, and pinned by the committed text lock [prebuilt-blocks.lock.json](../prebuilt-blocks.lock.json). On the local ARC runner, the first use fills a content-addressed NFS cache with the exact manifest and payload parts; a later Actions-cache miss can restore those assets from NFS without fetching them from GitHub. The GitHub lock remains the source of expected hashes and sizes.

| Piece | Role |
| --- | --- |
| [prebuilt-blocks.yml](../.github/workflows/prebuilt-blocks.yml) | Manual dispatch (owner only, optional `force`), a weekly schedule, and pushes to `main`/`dev` that change a block input. Builds `graphics` and `wine` in parallel jobs, each only when the computed key differs from the lock |
| [build-block.py](../tools/ci/build-block.py) | Builds one block in a clean workspace with the same [product_blocks.py](../tools/ci/product_blocks.py) functions as the product build, then seals it with the existing seal/verify format |
| [prebuilt.py](../tools/ci/prebuilt.py) `publish` | Splits the payload into ≤1,900 MiB parts, creates the new tag `prebuilt-<block>-<key[:16]>-<run id>` at the workflow SHA and a draft prerelease (never "latest"), uploads, checks the remote asset inventory and digests, then publishes and writes a lock fragment |
| Lock job | Merges the fragments into the lock, commits it on `prebuilt-lock/<run>` and opens a PR to the triggering branch; the lock reaches a product build only through that reviewed merge |
| [product-runner](../.github/actions/product-runner/action.yml) | The one runner setup (Python, .NET, disk reclaim, prerequisites) used by both workflows, so both compute the same keys |

The wine block is the complete host Wine tree (`make -k` of `.deps/wine/runtime/build` through [build-host-wine-tree.py](../tools/build-host-wine-tree.py); only the native side of the unused `dlls/wineusb.sys` may fail, because libusb is absent, and `tree-report.json` records any failure), its PE/Unix closures and the prefix that `prepare-host-prefix.py` and `package-wine-prefix.py` produce from it. The graphics block is unchanged: `~/vk-h0` with llvm-mingw, the libc++ sysroot, Mesa RADV/Zink, both Vulkan loaders, MangoHud and vkcube.

During a product build with `cache_mode=reuse`, each block comes from the Actions cache when present. On a miss, `prebuilt.py` reads the lock: only when the lock's key equals the key computed by this run does it look for the manifest and each part in the verified NFS cache, falling back to GitHub when absent. It checks each size and SHA-256 against the lock, joins the parts, checks the payload hash and then requires the sealed manifest to carry exactly this run's inputs. The bundle is then restored by the same verified code as a cache hit, so for `wine` the host build, prefix production and packaging are skipped. A missing entry, another key, a download error or any hash mismatch leaves the block to be built as before; a stale or altered asset is never used. `cold` skips Actions caches and prebuilt blocks; the local runner may still reuse locked source/archive downloads from NFS. `product-cache-status.json` records each block's `source` (`actions-cache`, `prebuilt-release` or none) and the prebuilt decision with its reason; NFS hits are logged as `Verified NFS cache hit`.

Keys bind the hosted image's compilers, development packages and setup-python's Python, so an image update can make the lock stale. Package versions count without their Debian revision, so Ubuntu's security rebuilds of the same upstream release (glibc `2.35-0ubuntu3.15` and `3.18` in two jobs of one run, 2026-11-19) do not, and the image's PostgreSQL client (`libpq-dev`), which no build reads, is not counted ([product_cache.py](../tools/ci/product_cache.py)). The weekly schedule rebuilds only the blocks whose key changed. Until its lock PR is merged, product builds fall back to building. Release downloads use the job's read-only `GITHUB_TOKEN` through `gh release download`. The lock job needs the repository setting that allows GitHub Actions to create pull requests; otherwise it pushes the branch and asks for the PR to be opened manually. PRs created with `GITHUB_TOKEN` do not start other workflows, so run the PR checks manually if required. Blocks are integrity-checked dependency snapshots, not signatures, Wine boot or hardware acceptance.

Local validation (`python3 -m unittest discover -s tools/ci -p 'test_*.py'`) covers: matching key restores a split wine block including its prefix package; key mismatch downloads nothing; an altered part, a manifest with other inputs and malformed lock entries are rejected without leaving a bundle; `cold` never consults the lock; the Wine block rejects a prefix embedding another fixture or an incomplete tree; only the wineusb Unix side may fail in the complete tree; and key independence (prefix tools and fixtures invalidate only Wine, `build-product.py` neither, unrelated image packages neither). Not measured: the hosted duration of the prebuilt workflow (complete Wine tree and graphics jobs), the asset download/restore time, and the resulting cold and warm product build durations. The one-hour target remains an estimate until a hosted run with a matching lock has been inspected.

## Automatic releases from main

The workflow declares `push: branches: [main]`, which covers both direct pushes and merged PRs. Automatic runs remain skipped until the owner sets the repository Actions variable **`ORBISDESK_AUTO_RELEASE=true`** after a successful manual pilot. Remove or set that variable to false to return to manual operation. This rollout switch avoids publishing on the merge that first introduces the unproven build recipe.

Once enabled, each main push runs the same checks and clean product build, then creates the tag and publishes an **experimental prerelease** only after every required job succeeds. There is no trigger on `dev`, pull requests or tag pushes. Publication failures leave a draft rather than a partially uploaded public release. Build jobs have read-only repository permissions; only the separate publisher has `contents: write`.

GitHub repository settings should protect main with the verified PR checks. Optional environment reviewer rules can provide a later manual promotion gate; no reviewer configuration is installed by these files. GitHub documents those settings in [deployments and environments](https://docs.github.com/en/actions/reference/workflows-and-actions/deployments-and-environments).

## Versions, tags and notes

The SFO version and the NORMAL/ROOT boot-selector version use the same `NN.NN` value. It is calculated as `ORBISDESK_RELEASE_VERSION_BASE + workflow run_number - 1`, with a default base of `400` (04.00 on run number 1). Skipped/failed runs consume run numbers; gaps are expected. Reruns retain the same version. Before enabling automation, choose a base above all installed/manual versions and coordinate that namespace with manual hardware builders. Exhausting 99.99 fails explicitly; versions never wrap.

The tag is `orbisdesk-<NN.NN>-<12-character SHA>`, attached to the exact built commit. Existing tags are never moved. An already published release is never overwritten. A retry can finish an existing draft only for the same tag/commit. No stable/latest release is claimed automatically during this initial rollout.

Release notes use GitHub's generated notes plus the Git commit subjects since the closest prior published OrbisDesk release on the target's ancestry. The first release includes the available history. The source SHA and validation scope appear in the notes. See [GitHub release APIs](https://docs.github.com/en/rest/releases/releases).

## What is built and uploaded

[build-product.py](../tools/ci/build-product.py) restores pinned sources, SDK and archives into ignored directories, prepares native Wine and the sealed prefix, builds PS4 Unix services, both PE architectures, RADV/Zink/loaders/layers, shell and guests, and finally invokes the canonical [hardware package builder](../tools/build-wine-hardware.py). The order follows the input-manifest graph; it is not an alphabetical sweep of builders. Native Steam is a separate product and is not built here.

The recipe uses Ubuntu 22.04, Python 3.12, the checked toolchain versions and .NET 8 for the SDK's managed package tool. Graphics scripts resolve the current checkout instead of the author's Windows path. `~/vk-h0` is populated on the fresh runner from pinned sources, not copied from a workstation. Additional asset URLs/hashes are in [product-assets.lock.json](../product-assets.lock.json); existing dependencies remain in their original locks.

The historical Windows System.Drawing wallpaper conversion is replaced by a recorded Pillow RGB/crop/bicubic conversion in the clean recipe; it uses the same pinned CC0 photograph but its BMP hash may differ. Package identities remain `ORBW00002` and the existing Content ID. The current internal builder/runtime build ID is W303; it names `out/wine-hardware-wNNN` and remains a recipe/evidence identity. The clean recipe finds that single manifest instead of assuming an ID. Release provenance records the actual Git SHA and SFO version, which also fills `C:\orbis\licenses\SOURCE.txt`. Local builds use the builder's default version (04.02) unless `--app-version` is given; CI assigns its own SFO version.

The Steam client inside the title (alpha-1) is built in the same run: Playden is restored at its pinned commit, the Steam libraries and assets come from the `steam-*` entries of [product-assets.lock.json](../product-assets.lock.json) (URL and SHA-256), then `build-steam-deps.py --target ps4` and `build-steam-hosted.py` run after `link-wine-boot.py`. In a clean workspace the hosted object is checked against `build/wine-boot/bootstrap.elf`, because no earlier hardware ELF exists.

The candidate contains:

- `OrbisDesk.pkg`. A package that embeds its runtime installs it on first start; older recipes add the matching fresh `OrbisDesk-runtime.tar.gz` (contents rooted at `data/`).
- Product/build/release manifests with source identity, runtime inventory and hashes.
- `SHA256SUMS`, `THIRD_PARTY.md`, `LICENSES.tar.gz` and installation notes.
- Added by the publish job before tagging: `<tag>-third-party-sources.tar` (the corresponding third-party sources pinned in [third-party-sources.lock.json](../third-party-sources.lock.json), each checked against its hash or commit; see [release licences](RELEASE_LICENSES.md) section 5).

Large runtime archives are split into ordered `.partNNN` files below GitHub's per-asset size limit. No console registries, documents, credentials, downloaded source checkouts or private notes are collected from a developer machine. Existing required source/notice material explicitly staged into the product runtime remains part of that runtime.

[release.py](../tools/ci/release.py) rejects changed PKGs, changed sources, extra/missing runtime files, altered payloads, symlinks and paths escaping the runtime. It uploads assets to a draft, checks the remote asset inventory and SHA-256 digests, and then publishes. A failed build never reaches this job. Packaging/import checks are the current gate: Wine boot, GUI smoke and physical hardware acceptance are explicitly pending, not implied by publication. The 31-case diagnostic matrix remains a separate manual workflow and is not yet a release prerequisite.

The workflow allows six hours for the clean build. This is a limit, not a measured duration. Hosted-runner disk/memory, archive availability, source configuration, graphics subprojects and obsolete assumptions may be the first pilot's blockers. Preserve their real failure logs and fix the canonical recipe; do not restore a local runtime to turn the build green.

## First hosted pilot: missing LLVM runtime source

Run `42503388231` on `7d8ccdd5a58679432f41c645c5eda6ea3574bba8` passed source restoration, pinned downloads, graphics environment setup and LLVM-MinGW setup, then failed during `product-setup-libcxx`. CMake could not find `llvm/utils/llvm-lit/CMakeLists.txt`: the clean product's partial LLVM extraction included `llvm/utils/lit` but omitted the separate `llvm/utils/llvm-lit` directory required by the pinned runtime CMake configuration. This is a source preparation failure, before a PKG or Wine boot test.

The extraction now includes both directories and matches complete path components, avoiding similarly named unrelated trees. The setup wrapper also retains full libc++ output instead of piping it through `tail -15`; `product-setup-libcxx.log` will contain the complete configure/build diagnostics. Keep the LLVM archive revision/hash unchanged. The next build-only hosted pilot can select the pushed fix branch with `publish=false`; publication still requires promotion through `dev` to `main`. Rerunning the old SHA cannot test the correction. Full product build, packaging and boot acceptance remain pending.

A focused local check used the original archive with verified SHA-256 `ae67086eb04bed7ca11ab880349b5f1ab6f50e1b88cda376eaf8a845b935762b`, fresh extracted sources, isolated build directories and the prepared PS4 compiler/sysroot. The original selection reproduced the missing-directory configure failure (exit 1); adding `llvm/utils/llvm-lit` allowed CMake configuration/generation to finish (exit 0). This verifies the source/configure correction only, not compilation of libc++ or the full hosted product.

## Zink build status and evidence

A later excerpt on `f42fa6141ac4bc91a391aecf21be2fd52821475e` reaches `product-build-mesa-zink` and reports exit 1 after 129.636 seconds; it does not include the compiler error or establish whether Ninja failed. Inspection found a separate reproducible shell bug: the PE64 wrapper's diagnostic `grep` pipelines return 1 when a successful build contains no matching failure lines, and `set -euo pipefail` treats that as a build failure. Those redundant summaries are removed. Both PE64 and PE32 wrappers now stream Ninja output through `tee` into the product log while preserving Ninja's exit code with `pipefail`, and retain complete Meson setup output. This also exposes actual compiler errors that previously remained in `~/vk-h0/build/mesa-zink*.log` outside the evidence upload paths.

Focused tests execute each actual shell trailer with controlled Ninja outcomes: zero with no error lines succeeds, and a nonzero status remains a failure while retaining output. They validate shell status/log handling only, not Mesa compilation. The supplied traceback alone does not prove this bug caused that hosted failure; inspect the corresponding `product-evidence-*` archive or the next run's complete log before claiming the Zink stage is fixed in GitHub.

## Host Wine PE closure: run 42512489326

Run `42512489326` at `78225f28a32da0315271b5691a54484b17cb4139` passed libc++, glslang, Mesa/RADV, both Vulkan loaders, PE64/PE32 Mesa Zink, both MangoHud builds, vkcube, fixtures and the initial Wine PE build. It failed immediately in `product-build-host-wine-closure` with `Missing required PE64 targets: ['wineusb.sys']`. This establishes hosted progress beyond the Zink wrapper correction, not a complete product build.

The pinned Wine configure disables `wineusb.sys` when libusb development files are absent. The working prepared host build used an additional `--enable-wineusb-sys` flag, missing from the reproducible builder. The builder now explicitly enables the real PE resource module. This matches the existing host-prefix design: `build-host-wine-unix.py` omits the unused host USB Unix backend, while the PE closure requires the driver resources. It does not enable console USB support or replace a module with a stub; the required-target/import checks remain unchanged.

A focused local check used the pinned Wine source and a fresh temporary build, explicitly passing `--without-usb` to avoid relying on installed libusb. Without the new option, configure omitted the PE64 target; with it, the target appeared and `make -j2 dlls/wineusb.sys/x86_64-windows/wineusb.sys` compiled the actual PE successfully (exit 0). This verifies the configuration/module correction, not the complete host closure, prefix boot or hosted release.

Release evidence now also includes native Wine configure/compiler logs, the host closure logs/reports and generated prefix-producer logs/report JSON. Prefix archives and user content are not added to the evidence upload. A fresh build/configuration is needed to apply the option; rerunning the old workflow revision or reusing its configured Makefile does not verify the fix.

## Wine delayed-import aliases: run 42521647656

Run `42521647656` on `52634fb50e231665afc9a765bd568badf3cf01d3` built the required Wine PE targets, including the previously missing USB resources. The host closure compiled 156 modules over six make batches, then rejected four dependencies: `winspool.dll` from `gdi32.dll` and `comdlg32.dll` on both architectures. The report records them as source-derived delayed imports. The pinned `dlls/winspool.drv/Makefile.in` declares `MODULE = winspool.drv` and `IMPORTLIB = winspool`: appending `.dll` to every extensionless alias invented the wrong dependency name.

The host closure now builds an architecture-specific alias map from `IMPORTLIB` declarations belonging to configured PE targets, resolving each source delayed import to its actual module filename. Missing imports still reach the existing rejection check; conflicting aliases and unexpanded variables fail explicitly. No PE file is renamed or patched. Local checks exercised the alias map against 1,490 configured targets (478 aliases), resolving `winspool` to `winspool.drv` on both architectures, and tested malformed/missing/ambiguous cases. This is resolver validation, not a new complete closure build or hosted product acceptance. The next fresh branch build must compile the added driver/dependencies and continue prefix preparation.

## Native Wine entry points: run 42526738112

Run `42526738112` at `9a844ba31aba52cab493d750af9f124d83d23e54` passed the PE closure and Unix-library build. Prefix preparation then failed before starting Wine: `loader/wine` did not exist. Selecting the closure's Unix libraries did not implicitly build the native launcher or wineserver on a clean runner; the prepared workstation had those additional build outputs already.

`build-host-wine-unix.py` now explicitly builds `loader/all` and `server/wineserver` alongside the libraries/data. The loader target also generates `loader/wine.inf` and the Linux preloader. `unix-report.json` records hashes for the launcher, preloader, server and INF in addition to existing library/data hashes. Prefix preparation checks these files, executable permissions and its PE/fixture inputs before launching, reporting missing prerequisites directly. A successful native tools build still does not establish that wineboot, the prefix fixture or the PS4 product runs; those subsequent gates remain unchanged.

A local fresh temporary build of the pinned source successfully ran `make -j2 loader/all server/wineserver`, produced all three native ELF executables and `wine.inf`, and returned exit 0 from `wineserver --version` (`Wine 11.17`). This verifies compilation of the native entry points, not a complete runtime or prefix boot.

## API-set schema and forwarded exports: run 42533695365

Run `42533695365` on `473f337e81ebf66016fce6405b25b5eae6b826e1` started the native loader and wineserver, but wineboot exited 1 after approximately 41 seconds. It wrote all three registry files, yet the fixture was never executed and `prefix_ready_for_packaging` remained false. Its log reports a missing API-set schema (`c000000f`) and an unavailable `cryptbase.SystemFunction036` forwarder exported by `advapi32.dll`. The later cache-only change does not fix those runtime dependencies: a successfully compiled host block can still have an incomplete boot closure, and prefix verification must keep running.

The host closure now requires real `apisetschema.dll` targets for both architectures and reads PE export directories as well as normal/delayed imports. Forwarded exports add their actual provider modules to the recursive build graph (including `cryptbase.dll` and `cryptsp.dll` for advapi32), with providers recorded in `forwarded_imports`. Target discovery also includes additional PE suffixes: Wine's `krnl386.exe16`, for example, is a PE32 wrapper despite its legacy name. Files still pass the PE parser; this is not a new Win16 compatibility claim or a stub substitution.

Local validation compiled real PE32/PE64 forwarder fixtures and checked real pinned advapi32/kernel32/API-schema images. A read-only graph audit visited 171 nodes without finding unconfigured dependencies among parsed images; one local x64 bcrypt binary was absent and was not parsed. This is partial local graph validation, not a new hosted prefix boot. The closure builder and existing module resolver are Wine-only cache inputs, so this correction invalidates the Wine block without changing the graphics key. Run a new branch build with `cache_mode=reuse`; wineboot and the fixture must still pass before the prefix can be accepted.

## Hosted prefix accepted; generated PS4 source: run 42538487786

Run `42538487786` at `9bae47eded67ca36185ad5c74df4e1efcf58e39c` passed native wineboot, the PE32 console fixture, server cleanup and registry checks, then packaged the fresh prefix. This is verified native Linux prefix production, not PS4 Wine execution. Both dependency snapshots were sealed (`reused=false`): graphics payload 587,030,972 bytes and host Wine payload 270,575,859 bytes. The supplied evidence proves creation of the snapshot packages, not a successful remote cache upload or warm hit.

After OpenOrbis configuration, `build-wine-ps4.py --boot --all-unix` compiled the preceding Unix units but reached the generated `dlls/ntdll/unix/version.c` before that file existed. Invoking compiler recipes directly bypassed Wine's make rule for generated sources; the subsequent source-hash read then masked the missing-input compilation error. The builder now invokes the exact configured `make <source>` target for each generated source, logs that generation and hashes the prepared input before compilation. It does not synthesize source contents or copy a native-host version file. Release evidence also includes unit logs and reports from `build/wine-boot/` and `build/wine-server/`.

A focused local check extracted Wine's actual configured version-generation rule, ran it in a fresh temporary directory, compiled the resulting source for `x86_64-pc-freebsd12-elf` and verified its `wine_build` symbol. Generation and compilation both exited 0; this does not establish the remaining cross-build/link/boot stages. Only the PS4 builder and evidence paths changed, so both dependency cache keys remain compatible. Run a new branch build with `cache_mode=reuse` to attempt the first warm restore and continue the cross-build.

## Warm cache accepted; product staging inputs: run 42542796408

Run `42542796408` at `7e8a16c8035c1a91a1cb4bc890b3f086ffda4893` reused both dependency snapshots: graphics restored in 34.535 seconds and host Wine in 11.323 seconds. Fresh prefix production passed again, followed by PS4 Unix-module and server compilation. This proves warm dependency reuse and compilation, not a PS4 Wine boot or a completed product package.

`stage-wine-i386.py` then rejected 24 missing initial DLLs, including ddraw, wined3d, winevulkan and opengl32. The clean recipe built the prefix boot closure but omitted the larger product staging set that existed on the prepared workstation. `build-host-wine-closure.py --jobs 2 --product-staging` now reads the stagers' declared module lists without importing/executing those scripts, builds the selected PE targets and recursively follows imports, delayed imports and export forwarders. It also builds the required MSHTML/theme resources and DirectShow static libraries. The default prefix-only command remains available. These outputs are produced before sealing the Wine snapshot, so later matching builds can reuse them. Changes to the selection helper or staging declarations invalidate that snapshot.

The product sequence now stages Wine programs before the i386 consumer and builds bcrypt and dmsynth before the browser and DirectShow consumers. The DirectShow decoder's pinned pl_mpeg header is also an explicit checksum-verified download, rather than an implicit workstation input. Existing missing-module/import checks remain active.

Auditing the expanded delayed-import graph also found wmvcore's dependency on host winegstreamer. The supplied configure log shows GStreamer was disabled because `pkg-config` could not find `libunwind`; the runner now explicitly installs `libunwind-dev` alongside the existing GStreamer development packages. This supplies the native build dependency, without claiming a PS4 GStreamer backend: the console package still uses its existing wmvcore adapter and staging exclusions.

Local validation passed 61 CI unit tests and a read-only audit found configured targets for all 879 declared PE seeds and all nine resource/library targets in the prepared Wine Makefile. This is target/ordering validation, not a successful build of those 879 modules on a clean runner. The orchestration and cache recipes changed, so both dependency fingerprints change conservatively; the next manual branch run with `cache_mode=reuse` will rebuild and refill them. Keep publication disabled until the complete package and runtime pass their gates.

## Hosted runner disk exhaustion

The supplied `Worker_20261109-011857-utc.log` error reports `No space left on device` inside the Actions runner itself. It establishes disk exhaustion, but the stack trace alone does not identify the product phase or the largest directory. Expanded Wine compilation, build trees, archives and cached snapshots all contribute to the peak; no complete disk inventory was supplied.

The product workflow reclaims an explicit list of unused preinstalled Android/Swift/Haskell/CodeQL trees and cleans the apt download cache only on GitHub-hosted runners. This cleanup refuses local/self-hosted runners, skips linked paths and preserves .NET, Python, Clang, SDKs and repository files. The local ARC runner skips cleanup and instead requires at least 25 GiB free before the build. `reports/ci/product-disk.jsonl` records available space before/after each product command and at workflow completion. Commands require 3 GiB before starting and monitor a 2 GiB reserve every ten seconds, terminating their process group on exhaustion instead of letting compilers continue after the driver fails. Snapshot creation/extraction separately checks the uncompressed payload size plus a 2 GiB reserve.

Clean CI Wine builds now use `build-wine.py --jobs 2 --release-build`: native C/C++ and both PE architectures receive `-O2 -g0`, including Wine's separate cross flags. This omits DWARF debug data in the large host/product PE block; it does not strip exports or disable runtime checks. The workstation default remains unchanged. The mode is recorded in `out/wine-build.json`; changed recipes invalidate existing dependency fingerprints. This reduces disk demand at the cost of source-level debugging information for that CI block.

Local tests exercise cleanup refusal/boundaries without deleting tools, actual process termination/reaping and timeout enforcement, low-space snapshot rejection, and real native/PE object compilation with and without DWARF. No cleanup ran on the workstation and no full hosted build has yet validated the new disk budget. Retry the branch workflow with `cache_mode=reuse`, publication disabled; if the reserve is still insufficient, use its disk/phase evidence to choose further pruning or separate hosted jobs.

## Populated-prefix staging overlap: run 42554479679

Run `42554479679` at `faf302da3b7d461b1af04e5376f7e54196be85f5` completed the expanded host Wine closure (1,053 PE modules; 3,185.175 seconds), its Unix libraries, native prefix checks, PS4 Unix/server compilation and the PE64/GUI/program stagers. The runner cleanup increased free space from approximately 14.1 GiB to 33.6 GiB; approximately 21.4 GiB remained at the final staging failure. Both dependency snapshots were sealed: graphics 587,005,298 bytes and Wine 292,976,872 bytes compressed. These files prove snapshot creation, not remote Actions cache-upload success.

The i386 stager failed because its historical W261 list assumed every additional module was absent from the prefix. Native wineboot now sees the expanded build tree and installs many of those same modules. This was an overlap rejection, not another missing-DLL compilation failure or disk exhaustion.

W261 now accepts deliberate overlays only after validating the existing prefix/provider PE architecture, matching the configured build's exact SHA-256 and, for staged providers, verifying their manifest hash. It still strips and stages the declared extras and runs their existing import/registration checks. Explicit exclusions, assignments to other adapters, unknown overlap providers, altered files and architecture mismatches remain errors. `w261_verified_overlays` records the verified provenance. DirectShow's required module overlay uses the same check instead of rejecting an identical prefix copy. No stager is imported as a Python module during testing or seed selection.

The manifest also records excluded W261 names already present in the native-produced prefix as `w261_left_out_present_in_prefix`. W261 exclusions describe files omitted by this stager; they do not assert that a broader incoming prefix contains none of those files or that their console Unix backends work. A completed package, import-closure checks and hardware acceptance remain pending.

Focused local tests compile real PE32/PE64 fixture DLLs, execute the actual W261 staging loop against a private populated-prefix fixture, and reject corrupted, wrong-architecture, bad-manifest and explicitly excluded cases. This validates the overlap policy, not native wineboot or PS4 execution of that test prefix. Retry the branch workflow with `cache_mode=reuse`, publication disabled. The graphics fingerprint is unchanged; the stagers are Wine snapshot inputs, so Wine's fingerprint changes conservatively and its block must rebuild.

## First-start install

The W303 alpha-1 product base includes the embedded runtime and clean-install console validation (commit `208803d`). `build-wine-hardware.py` packs the runtime into `OrbisDesk.pkg` as `/app0/runtime`, about 1.3 GB uncompressed in the inspected W303 manifest, with two lists of the same content:
- `install.json` for people and CI;
- `install.txt` for the launcher.

Each list gives every file with its SHA-256 and size, plus the directories, the obsolete files and the console-owned `user.reg` keys ([console_state.py](../tools/console_state.py)).

On the first start of each build, after the NORMAL/ROOT choice and before Wine, [native/hw_install.h](../native/hw_install.h) brings `/data` up to the list with the rules [upload-hardware.py](../tools/upload-hardware.py) applies over FTP:
- **Files:** a file is copied only when it is missing or different, through a temporary file whose SHA-256 is checked before it replaces the old one.
- **`user.reg`:** merged, never replaced; the shared ledger keeps the user's deletions.
- **Obsolete files:** deleted.
- **Old profile:** the profile folders of the build PC's user move to `C:\users\orbis`.
- **Everything else** (documents, saves, Steam games, `/data/orbisdesk`) is not touched.

The list is recorded in `/data/orbisdesk/runtime-installed.txt` only when everything succeeded. The next start of the same build skips the install; a failed install shows `INSTALL FAILED` with the reason and runs again on the next start. `PWINSTALL` lines in the run log give the plan, counts and time.

The release candidate is then the package alone, plus manifests, licences and checksums. Two options remain for development builds:
- `--runtime-outside-package` keeps the 35 MB package and the FTP-uploaded runtime;
- `upload-hardware.py --pkg-only` uploads an embedded package without the runtime.

## Installation and the dev → main flow

A package built with `--runtime-outside-package` is insufficient alone: its matching runtime must also be staged into `/data`. Follow the candidate's installation notes, back up existing registries/documents/settings/saves and use a merge-aware update procedure for an existing installation. That archive represents a fresh runtime; blindly replacing an installed prefix can lose user state. An embedded-runtime package installs itself as described above. No FTP upload or console installation occurs in Actions.

`dev` has been created from main. Day-to-day feature/fix PRs target `dev` and run the quick checks plus the complete diagnostic matrix, as described in [CI operation](CI.md). When a coherent group of changes is ready, open a `dev → main` PR, review/test that group, and merge. With automatic releases enabled, that main push builds and publishes the group. Keep main protected, do not automatically merge dev, and retain manual builds for investigations.

See also [CI operation](CI.md), [CI rollout plan](CI_PLAN.md), [dependency layout](REPOSITORY_LAYOUT.md) and the [developer guide](../AGENTS.md).
