# Notes for agents working in this directory

## Upstream sources are cached

Reference sources (Linux, systemd, OpenSSH, VirtualBox) are cached under
`3rdparty/`, laid out as `<project>/<upstream path>`. `3rdparty/README.md` maps
every file to its origin and lists the functions each was needed for.

* Read the cached copy instead of downloading the same file again. Make a
  network request only for a file that is not in the cache yet.
* When a new file is needed, download it straight into `3rdparty/`, keeping the
  upstream path, and add it to `3rdparty/README.md`.
* Do not delete the cache when tidying up.
