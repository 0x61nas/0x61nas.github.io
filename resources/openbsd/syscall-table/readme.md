# OpenBSD syscall table

Searchable table of OpenBSD system calls, generated from
`sys/kern/syscalls.master` of the **OpenBSD 8.0** release source tarball
(<https://cdn.openbsd.org/pub/OpenBSD/8.0/sys.tar.gz>).

## Files

- `syscalls.master` — the vendored `sys/kern/syscalls.master` from the
  OpenBSD 8.0 `sys.tar.gz` (see the `$OpenBSD: ...,v 1.273 ...` RCS id in its
  header for the exact revision).
- `index.html.tt` — page template compiled by `templates_builder/tt.c`.
- `templates_builder/openbsd_syscalls.c` — C generator that parses `syscalls.master`
  and emits `index.html` (from `index.html.tt`) and `syscalls.csv`.
- `index.html` / `syscalls.csv` — generated output, committed so the static
  site can serve it.

## Regenerate

```sh
./templates_builder/build.sh
```

`build.sh` builds `templates_builder/build/openbsd-syscalls` and runs it when
`syscalls.master` is present. You can also run the binary directly with an
optional directory argument:

```sh
./templates_builder/build/openbsd-syscalls resources/openbsd/syscall-table
```

## Updating to a new release

```sh
curl -s https://cdn.openbsd.org/pub/OpenBSD/<version>/sys.tar.gz |
    tar -xzO sys/kern/syscalls.master > syscalls.master
# bump VERSION in templates_builder/openbsd_syscalls.c, then:
./templates_builder/build.sh
```

Manual page links use `https://man.openbsd.org/OpenBSD-<version>/<syscall>.2`.
