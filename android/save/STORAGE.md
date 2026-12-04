# Synthetic save-storage seam

This opt-in prototype registers **only `fs-test`** (seven bytes), an
`nn::fssrv::sf::IFileSystem`, through the production service registry. It does
not register/replace `fsp-srv`, mount guest saves, consult save configuration,
import anything, or change Windows. Actual guest save use and real import
remain disabled. All proof bytes are deterministic synthetic fixtures.

The explicit absolute directory is the dedicated storage root, not a parent
to discover saves under. Its parent must exist; an absent final directory is
created as 0700. Existing roots are never chmodded. Absolute traversal uses
`O_PATH|O_DIRECTORY|O_NOFOLLOW` ancestors, then an `O_RDONLY` final directory:
Android app UIDs need not be able to read `/data/user` ancestors.
All bundle/lock/temp operations are descriptor-rooted. Owner-only roots and
single-link regular owner-only files are required; symlinks, foreign owners,
group/world access, unknown filenames and unfinished publications fail closed.
A nonblocking exclusive `flock` is held for the entire store/session lifetime.

## Wire surface and bounds

* IFileSystem 0–13: create/delete files, create/delete/recursive-delete dirs,
  rename file/dir, type, open file/dir, commit, free/total bytes, recursive clean.
* IFile 0–4: positioned read/write, flush, set/get size. Read/write/append modes,
  short EOF reads, zero-filled growth, permission and signed/range errors are
  enforced. Append permits growth, not forced append-position writes.
* IDirectory 0–1: sorted snapshot/cursor reads of standard 0x310-byte entries,
  and entry count. Directory mode selects directories/files (1/2).
* **1 MiB aggregate file bytes; 128 entries excluding root; paths ≤0x300
  bytes, components ≤255 bytes.** Allocation/count/offset overflow fails.
  Unsupported commands fail through the existing IPC framework; there are no
  fake success handlers for timestamps, range operations or SaveData commands.

All interfaces share one mutex-protected staged tree. Renames and resizing are
visible through already-open file handles; removal of open files/subtrees
returns TargetLocked. Listings are snapshots, not live iterators.
IFile Flush/WriteOption flush do not publish staged memory: only filesystem
Commit is the save transaction durability boundary.

Guest path and write inputs are copied into bounded host staging through
`mem::copy_from_guest`; file and directory outputs use `mem::copy_to_guest`.
Each helper validates the whole copied range's owned-page permissions while
excluding concurrent protection/unmap changes. Rejected input cannot grow or
modify a file. Rejected output cannot write an accessible prefix or consume
directory entries. Readable read-only input is accepted; output requires writable
pages. No guest-buffer pointer escapes a checked copy. The implementation is
POSIX-only and excluded from the Windows recursive source glob by `_WIN32`.
Commit inspection errors and registration failures are logged explicitly,
including registration calls without an error-output string.

## Publication and explicit limitations

Commit serializes a bounded version-1 synthetic bundle: 16-byte magic/version,
little-endian u32 entry count, sorted entries (u8 type: 0 dir/1 file, u16 path
length, u64 data length, path bytes, data bytes), then u64 FNV-1a checksum.
The checksum detects corruption, not malicious tampering or authentication.
Load validates private file metadata before reading, then magic, checksum,
lengths, tree structure, ordering, count and aggregate capacity.

Publication uses an exclusive 0600 pending file, checked writes, file fsync,
checked close, rename over the bundle, and directory fsync. Pre-rename I/O
failure never replaces the committed bundle. Directory-fsync failure after
rename is **indeterminate**, returns failure, and poisons further commits;
restart can see the old or new valid bundle. There is no success fallback.
A process death during publication may leave a pending file; reopening then
fails explicitly, rather than deleting/recovering unknown partial content.
Uncommitted staged state exists only in memory and disappears on process death.

No disk-space reservation, quotas beyond the synthetic bound, real journaling,
account/user routing, guest mount integration, import/export, multiprocess
sharing, timestamp support, authentication, or game compatibility is claimed.
The dedicated root and its parent must not be concurrently renamed/replaced by
another same-UID actor. This is a bounded proof backend, not general save support.

## Host proof

Build and run under the coordinator's heavy-work lock, with all outputs inside
this worktree (choose an absent dedicated test root):

```sh
flock /tmp/pokopia-heavy.lock sh -c 'cmake -S android/save -B android/build/save-host && cmake --build android/build/save-host -j2 && python3 android/save/host_test.py --probe android/build/save-host/pokopia_synthetic_save_probe --root android/build/save-host/owned-proof'
```

`run(directory, stage)` uses actual production HIPC/CMIF sessions and moved
IFile/IDirectory handles with production allocated guest buffers. `seed`
commits known bytes; `uncommitted` validates then modifies bytes and retains
live staged handles until actual process termination; `verify` checks the old
committed bytes and absence of the uncommitted directory. `self-test` exercises
focused malformed-buffer permissions/cross-page rejection with unchanged
file data, output sentinels and directory cursors, plus wire modes, positioned reads/writes, bounds, live handles, rename,
deletion, listing and capacity. The host runner additionally SIGKILLs the
live uncommitted process, tests process exclusion, forces a real write failure
using RLIMIT_FSIZE (including preservation of an existing committed bundle),
and checks unsafe roots/files and corrupt state rejection. `self-test` clears
the staged synthetic tree and commits its empty result on success: use only
its dedicated synthetic proof root.
Android packaging and owned-emulator execution belong to the parent integration.

Recorded host validation (2026-12-02): CMake/GNU C++20 with
`-Wall -Wextra -Werror`, build `-j2`, and the runner above all passed. A final
incremental run used `--root android/build/save-host/owned-proof-final2`.
Expected rejection subprocesses print `FAIL`; the runner asserts their errors
and concludes with `PASS host synthetic save`. No device, emulator, game assets,
or real saves were used.
