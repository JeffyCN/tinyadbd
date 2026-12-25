# tinyadbd

tinyadbd is a minimal, self-contained implementation of the Android Debug
Bridge (ADB) daemon ("adbd") for embedded Linux, written in C. It speaks the
standard ADB wire protocol over USB (FunctionFS) and TCP, serves the `shell`,
`exec`, `sync` (adb push/pull) and `reboot` services, and implements ADB
public-key and optional password authentication - with no AOSP code, no
OpenSSL, and (in the default build) no libc at all.

The whole daemon builds from ten small C/H files into a single standalone
binary of roughly 17 KB stripped (aarch64, nolibc build).

## Features

- **ADB protocol**: CNXN/AUTH/OPEN/OKAY/WRTE/CLSE handling; protocol v1
  (0x01000000, per-packet checksums, legacy clients) and v2 (0x01000001,
  checksum-free). The payload limit is 1 MiB over USB and 256 KiB over TCP,
  subject to the size negotiated with the peer.
- **Services**:
  - `shell:` / `shell,v2:` - shell v1 and shell v2 (separated stdout/stderr
    streams, exit codes, window-size control), PTY support
  - `exec:` - single command, exact binary output (no CRLF translation)
  - `sync:` - file transfer service used by adb push/pull: SEND/RECV,
    STAT/LSTAT v1/v2, LIST v1/v2. Directory listings beyond the classic
    1024-entry limit work via dirfd-relative statx (nolibc) or fstatat (libc).
  - `reboot:` - reboot, optionally with an argument (e.g. `bootloader`)
- **Transports**:
  - USB FunctionFS (`/dev/usb-ffs/adb/ep{0,1,2}`): full-/high-/super-speed
    endpoint descriptors are built in; a dedicated reader child process
    bridges ep1 reads into a pipe. It queues up to sixteen 16 KiB reads via
    Linux native AIO when available, with blocking reads as a fallback.
  - TCP: single-threaded listen/accept loop, one session per connection.
    Port comes from `-p`/`--port`, `ADBD_PORT` or `ADB_TCP_PORT`.
- **Authentication** (enabled by setting `ADB_SECURE` to a non-zero value):
  - RSA-2048 public-key authentication against `/adb_keys` and
    `/data/misc/adb/adb_keys`, using a built-in Montgomery-ladder verifier -
    no OpenSSL dependency; accepts adb's standard public key file format.
  - Optional password login: when `ADBD_AUTH_COMMAND` points to an
    executable, an unauthenticated `adb shell` is connected to that command
    on a PTY instead of the system shell. The command typically prints a
    prompt, reads one line from the user, and exits 0 on a match; exit 0
    unlocks the full daemon for the connection.
- **Two build modes**:
  - nolibc (default): the CRT is replaced by a small direct-syscall layer;
    the binary is fully static (`-nostdlib`), needs no dynamic loader and
    no libc on the target. Architectures: aarch64, arm, riscv64, x86_64.
  - libc: builds against glibc/musl, with optional fully static linking;
    use this on any other architecture.

Internals worth knowing: a single-threaded `poll()` loop serves all streams;
exited shell children are reaped non-blocking via pidfd (no daemon freezes
while a command lingers). USB writes use up to 256 KiB per request, falling
back to 16 KiB if the endpoint rejects a large buffer. Large USB pulls
batch up to sixteen sync DATA records per ADB packet for regular files.
The output buffer grows in powers of two up to 1 MiB for these transfers.
The existing authentication gate for `shell:` also applies to `exec:` and `sync:`.

## Requirements

- Linux kernel with FunctionFS (CONFIG_USB_FUNCTIONFS) for USB transport;
  the TCP transport needs nothing special.
- meson (>= 0.5x) and ninja, plus a C11 compiler, to build. The nolibc mode
  also uses kernel headers (e.g. `linux/usb/functionfs.h`) at compile time.

## Building

```sh
meson setup build --buildtype=release -Dstrip=true -Dnolibc=true --prefix=/usr
ninja -C build
sudo ninja -C build install
./build/tinyadbd --version
```

The example systemd unit in `examples/tinyadbd.service` expects the binary
at `/usr/bin/tinyadbd`, hence `--prefix=/usr`; adjust the prefix (and the
unit) if you install elsewhere.

Build options (see `meson_options.txt`):

| Option           | Default | Description                                             |
| ---------------- | ------- | ------------------------------------------------------- |
| `nolibc`         | `true`  | static binary without libc, direct Linux syscalls       |
| `static`         | `false` | link statically when building in libc mode              |
| `tcp`            | `true`  | TCP transport and ADBD_PORT/ADB_TCP_PORT/-p handling    |
| `auth_password`  | `true`  | password login via ADB_SECURE/ADBD_AUTH_COMMAND         |
| `auth_rsa`       | `true`  | RSA-2048 public-key authentication (/adb_keys)          |

Cross compiling works with a standard meson cross file. Note that the
nolibc CRT contains per-architecture entry stubs, so nolibc mode is limited
to aarch64, arm, riscv64 and x86_64; select libc mode (`-Dnolibc=false`)
for anything else.

## Running

```
tinyadbd [--version | -v] [-p PORT | --port PORT]
```

Without a TCP port, tinyadbd serves the USB FunctionFS transport. With a
port (argument or environment), it accepts TCP connections and serves one
ADB session per connection.

Environment variables:

| Variable           | Meaning                                                    |
| ------------------ | ---------------------------------------------------------- |
| `ADB_SECURE`       | set to any value other than `0` to require authentication  |
| `ADBD_AUTH_COMMAND`| password program run on a PTY for login (default
|                    | `/usr/bin/adbd-auth.sh`); exit status 0 unlocks the device |
| `ADBD_SHELL`       | shell used for `shell:`/`exec:` (default `/bin/sh`)        |
| `ADBD_PORT`        | TCP port; takes precedence over `ADB_TCP_PORT`             |
| `ADB_TCP_PORT`     | TCP port used when `ADBD_PORT` is unset                    |

A minimal systemd unit is provided in `examples/tinyadbd.service`.

## Security notes

ADB provides full shell access to the device. For production images, set
`ADB_SECURE=1` so every connection must authenticate via RSA public key
(and/or the password program) before any service is served. Connections
that fail authentication can only retry; no data path is opened. Password
attempts are rate-limited (a fixed 1 s delay before each subsequent attempt once failed attempts on a connection exceed 3 (password) or 256 (RSA signature)),
and RSA signature failures re-challenge with a fresh token.

## Acknowledgements

- The wire protocol and client-visible behavior follow the Android Debug
  Bridge protocol as implemented by AOSP
  (<https://android.googlesource.com/platform/packages/modules/adb/>).
  tinyadbd is an independent implementation; no AOSP source code is
  included or linked.
- The password command and the `adbd` symlink conventions follow
  Rockchip's adbd-network init scripts.

## License

Copyright (c) 2026 Rockchip Electronics Co., Ltd.
Author: Jeffy Chen <jeffy.chen@rock-chips.com>

Licensed under the Apache License, Version 2.0 (`SPDX-License-Identifier: Apache-2.0`). See [LICENSE](LICENSE) for the full text.
