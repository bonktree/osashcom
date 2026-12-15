# Notes for agents working in this directory

## Upstream sources are cached

Reference sources (Linux, the BSDs, systemd, OpenSSH, VirtualBox) are cached under
`3rdparty/`, laid out as `<project>/<upstream path>` (`3rdparty/README.md`).
`3rdparty/baseurls.tsv` says where each tree was fetched from, and
`3rdparty/index.tsv` lists every cached file with the functions each was
needed for.

* Read the cached copy instead of downloading the same file again. Make a
  network request only for a file that is not in the cache yet.
* When a new file is needed, download it straight into `3rdparty/`, keeping the
  upstream path, and add a row to `3rdparty/index.tsv`.
* Do not delete the cache when tidying up.

## Constraints

* The Python prototype is present in the Git history, but removed from current commits.
* Linux and the libre, open-source BSDs. No external dependencies outside libc.
* Heap memory must only, if ever, be allocated in `main()`.
* `#include` order: system headers first, then our own headers (the header of
  the source file, then the rest).
