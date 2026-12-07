# CI

The firmware build runs in a fresh clone with a pinned toolchain, in three ways that share the same steps.

## Local CI in a Tart VM (`tools/ci/tart-ci.sh`)

```sh
tools/ci/tart-ci.sh            # master
tools/ci/tart-ci.sh <ref>      # a branch, tag or commit of this checkout (committed state only)
KEEP_VM=1 tools/ci/tart-ci.sh  # keep the VM afterwards for inspection
```

Each run clones a new macOS VM from the cached Cirrus Labs image `ghcr.io/cirruslabs/macos-sequoia-xcode:latest`
(macOS 15, Xcode 16.4; an APFS clone, so no copy) in `TART_HOME=/Volumes/CI/tart`, passes the repository in as a git
bundle through a shared folder, runs `tools/ci/ci-local.sh` inside with `tart exec`, copies logs and artifacts back and
deletes the VM. Results, on the CI volume:

```
/Volumes/CI/aovmf/runs/<date>-<commit>/   steps.log, one log per step, host.log, artifacts/
/Volumes/CI/aovmf/latest                  the newest run
/Volumes/CI/aovmf/history.log             one line per run: run, PASS/FAIL, commit
```

`artifacts/` holds `OVMF{,_CODE,_VARS}-{DEBUG,RELEASE}.fd`, `SHA256SUMS` and `MANIFEST.txt` (commit, date, macOS and
Xcode versions, pinned revisions). Env: `CI_VOL` (default `/Volumes/CI`), `TART_IMAGE`, `CPUS` (8), `MEM_MB` (8192).
macOS allows two VMs at a time on the volume.


## Steps (`tools/ci/ci-local.sh [ref]`)

`00-checkout` (clone `REPO`), `01-ref`, `02-host` (sw_vers, Xcode), `03-toolchain`, `04-build-debug`,
`05-build-release`, `06-artifacts`. Each step logs to `$CI/<step>.log` (default `$CI=$HOME/aovmf-ci`); the run stops at
the first failure and prints the tail of its log. It can run directly on a Mac too (`tools/ci/ci-local.sh master`).

## Toolchain (`tools/ci/setup-toolchain.sh [DEST]`)

Sets up the edk2 tree the way OpenCorePkg's `build_oc.tool` (ocbuild `efibuild.sh`) does, but at fixed revisions:
OpenCorePkg `c17a3469`, audk `dfd5516` (the local `../OpenCorePkg/UDK`; `build_oc.tool` itself would take audk
master), OpenCorePkg submodule discarded, other submodules, `OpenCorePkg/Patches/*` applied, `UDK/OpenCorePkg -> ..`
(before BaseTools: ImageTool needs `OpenCorePkg/User/Include`), BaseTools built. Installs nasm and iasl (ocbuild
prebuilt) and mtoc 1.0.3 when missing. A stamp `UDK/UDK.ready` with the revisions makes it reusable. To move to newer
OpenCorePkg/audk, change `OC_REV`/`AUDK_REV` and run the CI.

## GitHub Actions (`.github/workflows/build.yml`)

Manual only (Actions > build > Run workflow, optional `ref`): the repository is private and macOS runner minutes count
10×. Same steps on `macos-15`, toolchain cached by the hash of `setup-toolchain.sh`, artifacts uploaded with
`SHA256SUMS`.
