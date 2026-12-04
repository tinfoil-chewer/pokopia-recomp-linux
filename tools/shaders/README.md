# tools/shaders: Maxwell to SPIR-V translation harness

Offline harness that turns Maxwell (SM 5.3) shader machine code into SPIR-V with two independent translators, validates
every output with `spirv-val`, and compares them. Written to run on the game's shader blobs once the dump exists; until
then it is tested on a stand-in corpus of real Maxwell binaries.

| Translator | Source | Output | Role |
|---|---|---|---|
| Ryujinx `Ryujinx.Graphics.Shader` (C#) | harness ported from SuperMarioWonderRecomp, built against `refs\ryubing` | SPIR-V directly | primary candidate; also writes `results.tsv`, the binding contract |
| smo-recomp `mx_translate.c` | copied from smo-recomp | GLSL, compiled to SPIR-V by the Vulkan SDK's `glslang` | second candidate, same inputs |

## Layout

| Path | What |
|---|---|
| `harness/` | C# console `spirv_harness` (single stage or `--batch`), `StaticGpuAccessor.cs` (answers the translator's GPU queries), `translator/` (csproj that builds Ryujinx's translator from staged sources plus the `.patch` files) |
| `smo/` | `mx_translate.c/.h`, `mx_ops.h` (unmodified), `mx_batch.c` (parallel batch driver), `build.ps1` |
| `scripts/` | `setup_ryujinx.ps1` (stage Ryujinx sources), `apply_patch.py`, `dksh_to_corpus.py`, `corpus_to_mxs.py`, `build_corpus.py` |
| `oracle/` | `run_oracle.py` and `expected_sascha.json` |
| `corpus/sascha_dksh/` | 289 stand-in Maxwell binaries (`.dksh`) plus the build report |
| `licenses/` | licence texts of the borrowed code |
| `third_party/`, `build/` | git-ignored: staged Ryujinx sources, build output |

## Build

```powershell
powershell -File tools\shaders\scripts\setup_ryujinx.ps1          # copies 3 projects from refs\ryubing (never builds in refs\)
dotnet build tools\shaders\harness\SpirvHarness.csproj -c Release   # first restore ~2 min (an unreachable NuGet feed times out), then seconds
pwsh -File tools\shaders\smo\build.ps1                              # clang-cl + vcvars64, builds build\smo\mx_batch.exe
```

Needs .NET SDK 10, the Vulkan SDK (`spirv-val`, `glslang`; the oracle defaults to `C:\VulkanSDK\1.4.363.0\Bin`) and the
project venv (`tools\.venv`) for the scripts.

When serializing Linux builds with `flock`, disable build servers for that
invocation (`DOTNET_CLI_USE_MSBUILD_SERVER=0`, `MSBUILDDISABLENODEREUSE=1`) and
pass `-nodeReuse:false -p:UseSharedCompilation=false` to `dotnet build`.
Verify that job-owned processes released the lock descriptor after the build.
Idle MSBuild/compiler servers can otherwise retain it after the visible build
has finished. Cleanup must target freshly verified job-owned processes or
demonstrably isolated servers: a same-SDK `dotnet build-server shutdown` can
affect unrelated same-user builds and is not job-scoped.
Use process-scoped settings, not shared developer configuration.

## Use

Input is a folder of extracted blocks in Wonder's layout: `manifest.tsv` (columns `id stage code_off code_size ctrl_off
ctrl_size program_start program_bytes const_off const_size code_sha1_16 code_file ctrl_file`), `code_<hash>.bin` (the code
block, SPH at `program_start`) and `ctrl_<hash>.bin` (the NVN control section; the harness reads +0x6f8/+0x6fc/+0x700
program length and constant data, +0x708 start, +0x714 stage, +0x748 work group, +0x754 shared memory).

```powershell
dotnet tools\shaders\build\bin\Release\net10.0\spirv_harness.dll --batch <corpus> --out <out> --jobs 8 [--host desktop|moltenvk] [--target-env vulkan1.3] [--no-retry]
dotnet tools\shaders\build\bin\Release\net10.0\spirv_harness.dll <code.bin> <ctrl.bin> -o x.spv [--glsl]
```

Output: `<hash>.spv`, `results.tsv` (hash, group, stage, status, spirv-val result, bound resources in Maxwell and Vulkan
terms, translator messages, draw-time queries) and `summary.txt`. The binding scheme is Ryujinx's Vulkan one (set 0
uniform buffers with binding 0 reserved for the support buffer, set 1 storage buffers, set 2 textures, set 3 images; see
`refs\SuperMarioWonderRecomp\docs\nvn\TRANSLATOR.md`, which also explains the `ok-retry` status).

Stand-in corpus to translator input: `scripts\dksh_to_corpus.py <dksh dir> --out <dir>` (DKSH to the layout above);
`scripts\corpus_to_mxs.py <corpus> --out <mxs dir>` (layout above to smo's stage files). The oracle does both itself.

### Differences from Wonder's harness

- Host profile `--host desktop` (default): full precision, geometry shaders, float64. `--host moltenvk` reproduces Wonder's answers.
- Stage comes from the SPH (vertex, tessellation, geometry, pixel); compute also from control +0x714 = 5, so DKSH-derived blocks work.
- `spirv-val` target defaults to `vulkan1.3`; the executable is found through `VULKAN_SDK` or `PATH`.
- Extra post-pass: `OpCapability MultiViewport` when a module decorates `ViewportIndex` without a capability (`docs/debug/001.md`).
- Vulkan SPIR-V declares `Float64`, `ImageGatherExtended` and `DrawParameters` when emitting a double type, an extended gather offset array or a corresponding draw built-in. A desktop host profile alone does not require the device to enable them. Existing loose or packed caches must be retranslated to get this change.
- Subgroup-independent modules need no subgroup capability. Subgroup built-ins and instructions request their own capability; in particular a relative up/down shuffle is not the same capability as indexed/XOR shuffle. Capabilities alone do not describe the guest warp width.
- Sources are staged into `third_party\` so `refs\` stays read-only.

### Offline Vulkan capability census

`scripts/audit_spirv.cpp` counts validated single-entry-point harness modules, not game draws. It prints aggregate stage, type, capability, extension, execution-mode, subgroup, descriptor, storage format, declared block size and selected active built-in counts. Each module counts at most once per tag. Descriptor totals include declared arrays and the support UBO; uniform sizes are declarations, not measurements of runtime reads. Missing tags have a count of zero. Binding collisions are within one module, not across a linked pipeline.

```sh
c++ -std=c++20 -O2 tools/shaders/scripts/audit_spirv.cpp -lspirv-cross-core -o work/audit_spirv
work/audit_spirv /private/validated-modules
```

Requires the SPIRV-Cross development headers and core library. For resumable batches, pass `-` and feed one validated `.spv` path per line on stdin; the resulting counts are additive for disjoint lists. Keep paths, `results.tsv` and binaries private. A missing SPIR-V interlock declaration is not evidence that the guest never required ordering: the offline accessor disables native interlock. Likewise, a subgroup instruction without an explicit size can still rely on the guest warp width of 32.

On a **confirmed fixed 64-lane device**, translate into a **separate cache** with `--subgroup-size 64` (single or batch). This enables Ryujinx's existing 32-lane guest warp lowering: read the calling half's ballot word, mask the guest lane ID, and shuffle within that half. It does not enable subgroup operations on an unsupported shader stage, set a Vulkan pipeline subgroup size, or emulate 32 lanes on a 4- or 8-lane device. The default is still 32. Do not mix the two target caches: the guest code hashes do not encode the host width.

An explicit batch size starts a fresh directory with `subgroup_size.txt` (`32` or `64`, ASCII, newline). Keep this file beside `results.tsv`, **inside** the cache directory; `NXSPACK1` remains a separate sibling file. A declaration records the translator target, not pack completeness, device support or a successful draw. Batch and single SPIR-V output refuse a conflicting marker. Untagged desktop batches remain untagged by default. Never add a marker by hand to a mixed cache or an old pack. Stage shards separately with the same explicit width, check the markers before combining, and do not write into a cache concurrently with another translator or an active renderer.

## Stand-in corpus

Real Maxwell binaries, made from freely licensed sources: Sascha Willems' Vulkan GLSL samples (MIT, commit `1cbc8d87`) rewritten by
`scripts\build_corpus.py` into the GLSL dialect of devkitPro's `uam` (set numbers removed, push constants to a uniform
block, `gl_VertexIndex` to `gl_VertexID`, and so on) and compiled by `uam` 1.0.0 (built from the official release
tarball in WSL) to `.dksh` modules. 289 of 300 shaders compile (138 vertex, 138 fragment, 10 compute, 3 geometry); the
222 distinct code blocks are what the oracle counts. Caveat: deko3d's driver constant buffer layout differs from NVN's
(`uam` README: "Internal deko3d constbuf layout"), so texture handles sit at different words than in an NVN shader. That
is why smo's translator, which hard-codes NVN's `c[2]` handle table, fails 72 of 222 blocks on this corpus
("texture handle"); Ryujinx resolves them. The corpus shows that the plumbing and instruction coverage work; the pass-rate
comparison that decides the translator must be redone on the real game shaders.

## Oracle

```powershell
$env:VULKAN_SDK='C:\VulkanSDK\1.4.363.0'
tools\.venv\Scripts\python.exe tools\shaders\oracle\run_oracle.py --dksh tools\shaders\corpus\sascha_dksh --out work\corpus\shaders_oracle_dksh --expect tools\shaders\oracle\expected_sascha.json
```

Runs both translators, re-validates every `.spv` itself with `spirv-val --target-env vulkan1.3`, prints per-stage counts
and an agreement table, and exits 0 only when the totals equal the locked baseline and the independent validation
count equals what each translator claimed. Current result: 222 blocks; Ryujinx 222 valid (206 first try, 16 after the
DebugMode retry); smo 135 valid (87 not translated, 72 of them texture handles, see the corpus caveat). About 8 s.

## Provenance and licences

| Files | From | Licence |
|---|---|---|
| `harness/*`, `harness/translator/*` (csproj, `spirv-else-if.patch`, `spirv-fmz.patch`, `spirv-nan.patch`), `scripts/apply_patch.py` | SuperMarioWonderRecomp `tools/maxwell/` | MIT, Copyright (c) 2026 BelmanteGu (`licenses/LICENSE.SuperMarioWonderRecomp.MIT`); modified as listed above |
| staged `third_party/ryubing` (not committed) | Ryubing, Codeberg archive `a82350bb77`, via `refs\ryubing` | MIT (`licenses/LICENSE.Ryubing.MIT`) |
| `smo/mx_translate.c`, `mx_translate.h`, `mx_ops.h` | smo-recomp `runtime/gfx/` | GPL-3.0 (`licenses/LICENSE.smo-recomp.GPL-3.0`), unmodified |
| `smo/mx_batch.c`, `scripts/corpus_to_mxs.py` | derived from smo-recomp `tests/mx_all.c`, `tests/check_all_shaders.py` | GPL-3.0 |
| `corpus/sascha_dksh/*.dksh` | compiled from SaschaWillems/Vulkan GLSL by `uam` 1.0.0 | sources MIT (Sascha Willems); `uam` is zlib-style plus Mesa MIT; output carries the source licence |
| `ampere/decoder/*.cs` (decode rules) | inverted from Mesa NAK `src/nouveau/compiler/nak/sm70_encode.rs` (no code copied); gaps filled by nvdisasm bit probing (`ampere/probe`) | MIT, Copyright © 2022 Collabora, Ltd. (`licenses/LICENSE.mesa-nak.MIT`) |

## Changes for the NVN back end (S4d)

- `harness/translator/spirv-pixld-*.patch` (five files): PIXLD.MY_INDEX reads `gl_SampleID` (new `IoVariable.SampleId`), `gl_PerVertex` declares `ClipDistance[7]`. Before the patch 33,361 of 33,744 pixel blocks hit "Shader instruction Pixld is not implemented"; after it none do.
- `StaticGpuAccessor.cs`: the host profile reports no fragment shader interlock, so no module needs `SPV_EXT_fragment_shader_interlock`.
- `scripts/make_code_corpus.py <corpus> --out <dir> [--verify <results dir>]`: collapses the 67,506-block survey corpus to the 13,016 distinct code blocks, keyed by the first 16 hex digits of sha1(code). `--verify` checks that blocks sharing code gave identical SPIR-V (9,750 groups, 0 differ).

`spirv-nan.patch` is carried from Wonder but not applied (Wonder's published numbers were built without it).

## Cache completeness (S40)

- `scripts/gap_corpus.py <romfs> --cache <spirv dir> --out <dir> [--programs programs.bin] [--all]`: scans the game files the way the
  setup tool does (MaterialArchive.arc and every pak MTRL asset, read from the paks, not from retrotool output) and writes the blocks
  the cache lacks as a `--batch` corpus plus `gap_report.json`. The survey corpus had missed 85 gun fragment blocks (328 programs)
  because retrotool stopped part way through `SamusGunMP1.pak`; see `docs/S40.md`.
