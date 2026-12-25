# sheng 12 GB iPadOS dual-system build

This installation branch is based on device release v1.0.0, commit
57c106525f340cb869d4f6f98501bc7a1fcbc054. It targets iPadOS 27.0.1
(24A446), 12 GB RAM and 16 KiB CPU pages. The build is experimental and
has not been qualified on hardware.

The intended separate `unixnu` partition is 96 GiB, with a 64 GiB APFS
Data seed. Android's `userdata` remains an Android partition. The exact
GPT layout must be read from recovery before a partition change.

The package workflow first tests a board-specific patch against the pinned
ShengUfs driver. The patch selects only the exact GPT label `unixnu` and
refuses a layout that contains only Android `userdata`. It does not change
the signature, hash, bounds or overlap checks. The existing production
parser tests run with ASan and UBSan, including separate Android/iPadOS
partition fixtures.

The workflow also tests the upstream GPT/F2FS tools and builds a static
AArch64 recovery helper. These host checks do not establish that a given
recovery kernel supports safe online F2FS shrinking or Android decryption.

The installation-specific preparation step changes the actual iPadOS runtime
seed size to 64 GiB. The generic data_size_gib environment input alone does
not change the iPadOS seed-builder request in the pinned core.

The complete root image contains the original OS and SystemOS windows plus
the block tables their existing signed root-policy headers describe. Image
digests and table digests must match the shipped policy headers; a mismatch
stops packaging. The final report and hashes name `unixnu` as the write target.

Artifacts are installation inputs, not proof that repartitioning or boot has
succeeded. Download and retain the installation seed together with its boot
image. Do not replace that seed after Data has been initialized. Do not flash
this branch's root image to `userdata`, rename Android's partition, or treat
Android boot slot B as a separate operating-system data partition.

The package workflow accepts an ARM or Intel macOS 26 host. Their concurrency
groups are independent so an ARM capacity retry does not cancel an Intel build
already installing dependencies. Homebrew's current LLVM and LLD formulae
publish ARM macOS bottles but no Intel macOS bottles; Intel installation can
therefore spend substantial time compiling these tools. Neither host option
changes the device architecture, partition target or installation identity.

Intel tool setup reuses the image's preinstalled LLVM 22 and a matching
Homebrew lld@22 bottle. It validates compiler/linker release equality before
building, stages firmware tools separately from Xcode clang, and installs
missing host utilities without upgrading the working preinstalled toolchain.

The first full iPadOS build reached final kernel linkage and exposed stale
optional display imports. This branch backports upstream display fixes
#305, #306, #310 and the UBWC registry query from #311. macOS-only external
display and ALS HID callers follow the same platform guards as their builders.
The storage gate includes the DPU sanitizer suite and ALS platform checks.
These changes require a successful full rebuild before any device install.
