# CI

The firmware is built by GitHub Actions on GitHub's macOS runners (`.github/workflows/build.yml`).

## When it runs

- Every push to `master` and every pull request.
- By hand: Actions > build > Run workflow. Inputs:
  - `ref`: a branch, tag or commit to build (empty: the branch the run starts from).
  - `release`: publish the build as a GitHub release.
  - `tag`: the release tag (empty: `v<date>-<short commit>`).
  - `prerelease`: mark the release as a pre-release.

## Steps

On `macos-15`: check out, set up the pinned toolchain (cached by the hash of `tools/ci/setup-toolchain.sh`), build
DEBUG and RELEASE with `tools/build-ovmf.sh`, then write `SHA256SUMS` and `MANIFEST.txt` (commit, date, macOS and Xcode
versions, pinned revisions). Every run uploads `OVMF{,_CODE,_VARS}-{DEBUG,RELEASE}.fd`, `SHA256SUMS` and
`MANIFEST.txt` as the artifact `AppleOvmfPkg-<commit>`.

A release run adds a second job that creates the tag on the built commit and a release with the same files, a zip
of them, and the manifest and checksums as its notes.

## Toolchain (`tools/ci/setup-toolchain.sh [DEST]`)

Sets up the edk2 tree the way OpenCorePkg's `build_oc.tool` (ocbuild `efibuild.sh`) does, but at fixed revisions:
OpenCorePkg `85cfe718` (includes `3b273da4`, OpenHfsPlus reading files in more than 8 fragments), audk `dfd5516`,
OpenCorePkg submodule discarded, other submodules, `OpenCorePkg/Patches/*` applied, `UDK/OpenCorePkg -> ..` (before
BaseTools: ImageTool needs `OpenCorePkg/User/Include`), BaseTools built. Installs nasm and iasl (ocbuild prebuilt) and
mtoc 1.0.3 when missing. A stamp `UDK/UDK.ready` with the revisions makes it reusable. To move to newer
OpenCorePkg/audk, change `OC_REV`/`AUDK_REV`. The script also works on a Mac outside CI
(default `DEST`: `../OpenCorePkg`).
