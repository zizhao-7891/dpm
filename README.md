# dpm

> **C port + GTK GUI (v0.2.0)**: This repository has been ported from the
> original C#/.NET implementation to **C11**. It now ships an optional **GTK3
> graphical interface** in addition to the full command-line interface.
> See [C port & GUI](#c-port--gui) below. The detailed documentation that
> follows describes the original behavior, which the C port preserves.

## C port & GUI

The C implementation lives in [`src/`](src/) and is built with GNU make:

```sh
make            # CLI + GTK GUI (default)
make cli        # CLI only (no GTK dependency)
sudo make install
```

Build dependencies: `gcc`, `make`, `libcurl4-openssl-dev`, `libssl-dev`,
`libgtk-3-dev` (for the GUI). Runtime dependencies: `libcurl`, `libcrypto`,
`dpkg`, `gpgv`, plus optional GTK3.

Launch the graphical interface (requires X11/Wayland). Run it as a normal user —
GUI operations elevate per-task via `pkexec` (PolicyKit), showing a standard
authorization dialog once per ~5-minute window:

```sh
dpm gui
```

The GUI provides three tabs:
- **软件包 (Packages)** — search, refresh indexes, install, remove and upgrade
  packages; shows name, version, install status and description.
- **软件源 (Sources)** — view configured repositories and benchmark/switch to
  the fastest mirror.
- **操作日志 (Log)** — live output of the commands run from the GUI.

### Default source & automatic mirror selection

The `.deb` package ships a global mirror source list at
`/etc/dpm/sources.list.d/repo.list` (starting from the Debian CDN). On install,
the `postinst` maintainer script runs `dpm -y change-all-mirrors` in the
background: it benchmarks all built-in global mirrors (Tsinghua, USTC, Aliyun,
Huawei, BFSU, SJTU, NJU, ZJU, Tencent, NetEase, Debian CDN, Kernel.org) and
rewrites `repo.list` to the fastest reachable mirror for the machine. This
restores the out-of-the-box behavior of early releases (v0.1.25–v0.1.30), where
a default source was preconfigured.

### 主题（Breeze / 系统主题）

GUI 包依赖 **`breeze-gtk-theme`**，安装 dpm 即自动带上 Breeze GTK 主题，
`dpm gui` 默认**开箱即 Breeze 外观**（检测到 Breeze 主题时主动启用）。
窗口采用 **Firefox 式 CSD 自绘标题栏**：标题、搜索框、最小化/最大化/关闭
按钮全部画在窗口内部，不依赖窗口管理器装饰，任何桌面下观感一致。
设置 `GTK_THEME` 环境变量可换其他主题；`--theme=store` 可切商店皮肤。

- `dpm gui --theme=system` — 强制跟随系统主题（Breeze 等）
- `dpm gui --theme=store` — 强制商店皮肤
- 或设置环境变量 `DPM_GUI_THEME=system|store`

Module layout:

| File | Role |
|------|------|
| `src/dpm.h` | shared types and constants |
| `src/util.c` | strings, files, SHA256, subprocesses, mini-JSON, i18n (MO) |
| `src/http.c` | HTTP download via libcurl |
| `src/deps.c` | Debian version comparison & dependency parsing |
| `src/solver.c` | dependency resolver & ordering |
| `src/packages.c` | package index loading, search, download |
| `src/dpkg.c` | dpkg-query integration & dpm state (JSON) |
| `src/repo.c` | index update, GPG verify, mirror benchmark |
| `src/deb.c` | ar/tar extraction, maintainer scripts, triggers |
| `src/commands.c` | command orchestration |
| `src/state.c` | status file helpers |
| `src/gui.c` | GTK3 graphical interface |
| `src/main.c` | CLI entry point |

Run the algorithm unit tests with:

```sh
gcc -std=gnu11 -I/usr/include/x86_64-linux-gnu -o /tmp/test_dpm \
    src/test_dpm.c src/util.c src/deps.c -lcurl -lcrypto -lm && /tmp/test_dpm
```

### Multi-architecture builds

`build-deb.sh` performs **real cross-compilation** — it never stamps a foreign
architecture label onto a native binary. It validates that the produced ELF
matches the declared `Architecture` before creating the package.

```sh
ARCH=amd64 VERSION=0.2.0 ./build-deb.sh   # native build (with GTK GUI)
ARCH=arm64 VERSION=0.2.0 ./build-deb.sh   # aarch64 cross-build
ARCH=armhf VERSION=0.2.0 ./build-deb.sh   # armhf cross-build
ARCH=all   VERSION=0.2.0 ./build-deb.sh   # build all three at once
```

Cross-compilation prerequisites:

```sh
sudo apt install gcc-aarch64-linux-gnu gcc-arm-linux-gnueabihf dpkg-deb
./prepare-sysroot.sh arm64 armhf   # one-time: fetch target-arch libs into /opt/dpm-sysroot
```

`prepare-sysroot.sh` downloads the target architecture's libcurl/OpenSSL/zlib
(and their dependencies) from the Ubuntu ports mirror into an isolated sysroot,
so the host system is never modified. Cross-built packages are CLI-only; GTK GUI
builds are produced natively (the GUI is intended for desktop use). All three
`dpm_<version>_<arch>.deb` assets are published on each GitHub release so
`dpm upgrade-dpm` can pick the right one.

---

`dpm` is a C# package manager for Debian `.deb` repositories. It downloads
repository indexes and package archives itself using .NET HTTP APIs. Packages
already registered as installed by the system package manager are installed or
removed through `dpkg`; packages installed by dpm are extracted and managed by
dpm, including their maintainer scripts, package database, file lists, and
triggers. Repository metadata is authenticated with `gpgv`, and downloaded
indexes and packages are checked against SHA-256 hashes from signed Release
metadata.

## Build and install

Build a self-contained Debian package for `arm64` (default), `amd64`, or
`armhf`:

```sh
./build-deb.sh
sudo dpkg -i dist/dpm_0.1.51_arm64.deb
```

The build requires the .NET 8 SDK and `dpkg-deb`. Set `ARCH` to select a
supported architecture or `VERSION` to customize the package:

```sh
ARCH=amd64 VERSION=0.2.0 ./build-deb.sh
ARCH=armhf VERSION=0.2.0 ./build-deb.sh
```

The package includes the .NET runtime and an optional Tsinghua mirror example
at `/usr/share/doc/dpm/examples/tuna.list`; it does not enable any repository
source by default. Configure your own `.list` file in
`/etc/dpm/sources.list.d/` before running repository operations. At runtime,
`dpkg`, `gpgv`, `xz-utils`, `gzip`, `bzip2`, `zstd`, and `lz4` are Debian package
dependencies. Privileged CLI commands require effective UID 0: run them with
`sudo` (e.g. `sudo dpm install foo`). From a terminal, `dpm` never auto-elevates;
read-only commands (`search`, `check`, ...) work as a normal user. The GTK GUI,
when launched as a normal user, elevates each privileged operation through
`pkexec` via the `com.github.zizhao-7891.dpm.run` PolicyKit action.
Operational commands take an exclusive `/run/lock/dpm.lock` lock so concurrent
dpm processes cannot race on package indexes, caches, or package operations. The
kernel releases the lock automatically when the process exits.

## Sources

`dpm` reads standard Debian `.list` files from `/etc/dpm/sources.list.d/`.
The optional Tsinghua example is
available at `/usr/share/doc/dpm/examples/tuna.list`; copy and edit it to
configure that mirror, or create a file with your preferred mirror. Repository
files use the same `deb URI suite component...` format as APT:

```text
deb https://mirrors.tuna.tsinghua.edu.cn/debian/ trixie main contrib non-free non-free-firmware
deb https://mirrors.tuna.tsinghua.edu.cn/debian/ trixie-updates main contrib non-free non-free-firmware
deb https://mirrors.tuna.tsinghua.edu.cn/debian-security/ trixie-security main contrib non-free non-free-firmware
```

Traditional `.list` entries beginning with `deb` are supported, including flat
repositories using `./` as the suite, for example:

```text
deb https://d.spark-app.store/aarch64-store ./
```

Both clear-signed `InRelease` and detached `Release.gpg` metadata are verified;
unsigned repositories are rejected. `.sources` files and `deb-src` entries are
not supported. Binary `.gpg` signing keyrings must already be available in
`/etc/apt/trusted.gpg`, `/etc/apt/trusted.gpg.d/`, or `/usr/share/keyrings/`.
Run `dpm check-sources` to assess configured sources before installing. It
verifies signed Release metadata, checks the configured suite against the
repository's Suite/Codename, and confirms the current architecture and requested
components have signed package indexes. Debian security repositories may
advertise components with an `updates/` prefix (for example
`updates/main`); these correctly match the configured `main` component. Flat
repositories are checked for a signed package index.

`dpm change-all-mirrors` reads `/etc/os-release` to select a Debian or Ubuntu
mirror catalog, then tests the built-in mirrors against the configured suites
and components. Debian-derived distributions use the Debian catalog for
`/debian` and `/debian-security` sources; Ubuntu-derived distributions use the
Ubuntu catalog for `/ubuntu` sources. Other distro-specific repositories are
left untouched. It rejects mirrors whose Release metadata is unavailable, has
an invalid signature, or lacks the requested architecture/components. Valid
mirrors are ranked by downloading up to 512 KiB of each signed Release's
package index. The selected mirror is shown before confirmation; existing
source files are backed up as
`.change-all-mirrors-*.bak` before their mirror URLs are changed.
Other repository entries are left untouched. Normal `dpm update` still verifies
complete package-index hashes before using them.

Indexes are stored in `/var/cache/dpm/list`; verified `.deb` files are stored
in `/var/cache/dpm/deb`.

## Commands

```text
dpm update
dpm up                    # alias for update
dpm check-sources         # checks configured sources against signed Release metadata
dpm change-all-mirrors   # tests OS-compatible mirrors and saves the fastest one
dpm source list          # lists configured repository entries
dpm source add URI SUITE COMPONENT [COMPONENT ...] # adds a repository
dpm source remove URI SUITE [COMPONENT ...] # removes matching repositories
dpm install PACKAGE|PATTERN [PACKAGE|PATTERN ...] # refreshes indexes, then installs all matches
dpm install ./FILE.deb    # installs a local package and resolves dependencies
dpm fix                   # repairs missing dependencies and configures pending packages
dpm -f                    # alias for fix
dpm -fix                  # alias for fix
dpm -f install PACKAGE... # repairs dependencies and installs requested packages
dpm reinstall PACKAGE|PATTERN
dpm remove PACKAGE|PATTERN [...] [--no-autoremove] [--force]
dpm uninstall PACKAGE|PATTERN [...] [--force] # alias for remove
dpm purge PACKAGE|PATTERN [...] [--no-autoremove] [--force] # removes packages and their configuration files
dpm hold PACKAGE|PATTERN [...] # prevents matching packages from being upgraded
dpm unhold PACKAGE|PATTERN [...] # allows matching packages to be upgraded again
dpm upgrade [PACKAGE|PATTERN]
dpm upgrade-dpm           # upgrades dpm from the latest GitHub release
dpm check                 # audit dpkg and dpm package states
dpm check-filesystem      # verify dpkg and dpm package files
dpm download PACKAGE|PATTERN
dpm clear                 # clear downloaded .deb cache (keeps indexes)
dpm search TERM
```

`--verbose` prints diagnostic details such as repository/index cache decisions,
dependency plans, download and checksum activity, and subprocess output. It can
appear before or after the command. `--all-log` is an alias for `--verbose`.

Packages listed in `/etc/dpm/no-purge.list` are protected from `remove`,
`uninstall`, `purge`, and automatic orphan removal. The list is a dpkg
configuration file and ships with `dpkg`, `systemd`, `systemd-sysv`, and
`linux-image-*`; `*` matches any suffix. Add package names or wildcard patterns
on separate lines to protect additional packages. Protected packages remain
eligible for upgrades. To explicitly remove one, pass `--force`; dpm displays
the removal plan, prints a warning, and requires the interactive
`确认操作吗？[y/N]` prompt. `--yes` does not bypass this extra confirmation.

Before installs, reinstalls, and upgrades, dpm resolves `Pre-Depends`, `Depends`,
`Provides`, and `Recommends`, then audits `Conflicts` and `Breaks` across the
full transaction and installed packages. Multiple valid dependency solutions
are shown for interactive selection. Detected conflicts include suggested
removal, hold, or repository alternatives instead of failing without guidance.

For translations, dpm reads GNU MO catalogs from
`/usr/share/locale/<lang>/LC_MESSAGES/dpm.mo` or
`/usr/share/dpm/locale/<lang>/LC_MESSAGES/dpm.mo`. Source PO templates are kept
under `po/`; `msgfmt` can compile `po/dpm.zh_CN.po` or another catalog into
`dpm.mo`.

Package-name patterns support `*` (any sequence) and `?` (one character) in
`install`, `reinstall`, `remove`, `purge`, `upgrade`, `download`, and `search`.
For example, `dpm install 'python3-*'` selects the newest indexed version of
each matching package. Quote patterns so the shell passes them to `dpm`
unchanged. `search` also continues to match terms in package descriptions.

`hold` and `unhold` accept installed package names and patterns. Held packages
are skipped by `upgrade` and `upgrade-dpm`; the hold state is stored by dpm in
`/var/lib/dpm/held-packages` and applies to both dpkg-managed and dpm-managed
packages.

Before installing or upgrading, dpm resolves the complete dependency plan and
shows it before making system changes. If the preferred plan has conflicting
dependency choices, dpm searches for up to five compatible alternatives and
lets you select one. `-y` selects the first valid solution and confirms the
resulting package plan automatically. If no indexed package set can satisfy
the dependencies, dpm makes no changes and suggests checking/enabling sources,
choosing a compatible package version or local `.deb`, or cancelling.

`install`, `reinstall`, and `upgrade` resolve `Pre-Depends`, `Depends`, and
`Recommends` recursively, including version constraints, alternative
dependencies, and virtual packages declared by `Provides`. This follows apt's
default of installing recommended packages; `Suggests` are not installed
automatically. Already-installed satisfying packages are reused; missing
dependencies are selected from the signed package indexes, included in the
confirmation list, downloaded, and installed by the backend that owns each
package.
dpkg-managed transactions use `dpkg --auto-deconfigure` so packages that
declare versioned `Breaks`/`Replaces` can be upgraded together with their
replacement packages; dpm then configures the pending packages.
Packages not already registered as installed by dpkg are installed directly by
dpm. Their state and owned-file lists are stored under
`/var/lib/dpm/packages/`; files owned by dpkg or another dpm package are not
overwritten.
Already-installed metapackages encountered in this dependency tree are also
expanded, so rerunning an install can fill in missing recommended packages
without reinstalling the metapackage itself.
Packages are ordered so selected `Pre-Depends` are installed before their
dependents. Package indexes are parsed once per command, and dependency lookups
use package-name and virtual-provider indexes to keep large package plans
responsive.

`fix`, `-f`, `-fix`, and `--fix-broken` scan installed packages for unsatisfied
`Pre-Depends` and `Depends`, select available providers from the configured
repositories, and include them in the normal reviewed installation plan. They
also configure pending dpkg-managed packages and retry pending dpm maintainer
scripts and triggers. Unavailable or conflicting repairs are reported rather
than bypassing dependency safety checks.

`upgrade-dpm` compares the installed version with the latest stable GitHub
release and exits only when they match. Otherwise, GitHub's release is treated
as authoritative: dpm displays the publisher and release notes and asks before
downloading. After confirmation it verifies the package SHA256 digest and
Debian metadata, then uses dpkg or its own installer according to package
ownership. If the installed version is newer, the selected backend is allowed
to downgrade to the GitHub release. When the
effective `LC_ALL`, `LC_MESSAGES`, or `LANG` locale is `zh_CN.UTF-8`, the GitHub
download URL is fetched through `https://gh-proxy.org/`.

`install` also accepts a local `.deb` path. dpm reads its Debian archive and
control metadata directly; the package is included in the normal confirmation
and installation plan, while any missing dependencies are resolved from the
configured indexes. The local package architecture must match the system or be
`all`.

Packages installed by dpm are recorded only in dpm's database and are not
registered in dpkg's database, so APT/dpkg do not manage or report them. When a
package is already dpkg-managed, dpm keeps using dpkg for that package. dpm
maintainer scripts run as root with the usual `DPKG_MAINTSCRIPT_*` variables;
`dpkg-trigger` requests are routed to dpm's trigger database. Scripts that
require dpm-installed packages to appear in dpkg's database are not compatible
with dpm-managed installation.

`reinstall` requires the package to be installed and its exact installed version
to be available in the configured repositories. It reinstalls that version
rather than silently upgrading it.

For a full `upgrade`, dpm first tries to plan every available package update
together. If the combined plan has dependency conflicts, it retries in smaller
batches and holds back only candidates that still cannot be resolved alongside
the compatible updates. Held-back packages and the dependency error are shown
before confirmation.

When removing or purging a package, `dpm` also detects unreachable automatic
packages and offers to remove them in the same transaction. Only dependencies
that dpm itself installed are eligible; they are recorded in
`/var/lib/dpm/auto-installed`. Other packages, including packages managed by
APT, are never classified or removed as dpm orphans. Dependencies still
reachable from any other installed package, including through `Recommends`, are
kept. Before removal, dpm checks installed `Depends` and `Pre-Depends` and
refuses to remove a package if any remaining package would be left with an
unsatisfied dependency. Orphans are shown separately in the confirmation list.
Use `--no-autoremove` with `remove`, `uninstall`, or `purge` to remove only the
requested packages and keep automatic orphan dependencies installed. The flag
may appear before or after the command arguments.

Before installing, reinstalling, upgrading, or removing packages, `dpm` lists
the package names and versions that will change and asks for confirmation.
Enter `y` (or `是`) to continue; all other answers cancel. Non-interactive
input defaults to cancellation. Use `-y`/`--yes` to automatically confirm or
`-n`/`--no` to automatically cancel confirmation prompts; either option can
appear before or after the command. They cannot be combined.

During install, reinstall, upgrade, remove, and purge, package operations use
one transaction-wide progress bar with completed/total package counts across
both dpkg-managed and dpm-managed packages. Upgrade and removal progress
includes a percentage and the current package; dpm-managed removals also show
their current stage. The separate download phase retains its byte-based
progress. Maintainer scripts continue to use the terminal normally. Failed
dpm maintainer scripts remain in the dpm package database for repair with
`dpm fix`.

During `update`, the index progress bar advances only after each configured
component index has been downloaded, signature/hash-verified, and installed in
the local cache. A slow index download therefore does not advance the bar
prematurely. On every update, the signed Release file is checked first; if its
index path and SHA256 match the cached index metadata, the large package index
is not downloaded again.

Package downloads show the per-package transfer progress plus an overall
`总共[已完成/总数]` progress line. After each package finishes, its progress
line is cleared and reused for the next package. The overall bar uses signed
package sizes, with aggregate measured speed and estimated remaining time; if
package sizes are unavailable, it falls back to completed-package progress
rather than inventing a byte percentage. The per-package line shows
received-byte percentage and estimated remaining seconds.

`dpm clear` shows the number and total size of cached `.deb` archives and asks
for confirmation before deleting them. Package indexes are kept; `dpm clear
-y` confirms the cleanup and `dpm clear -n` cancels it.

## FAQ
Q: How do I tell whether a package belongs to the dpkg domain or the dpm domain?

A: Run  dpkg -S $(which <pkg>) . If it resolves to a package, it's in the dpkg domain; if not, it's in the dpm domain.
Q: Why does  update  fail with an error?

A: You haven't configured any software sources. Without sources, there is nothing to update from.

If sources are configured and it still fails, triage by the error text:

Could not resolve  → DNS, check  /etc/resolv.conf

NO_PUBKEY  /  EXPKEYSIG  → missing or expired keyring

404 arm64Packages  → wrong architecture in the source line

Q: Why does the  upgrade-dpm  feature exist?

A: So you can update dpm itself without going to GitHub Releases, finding the right arch, downloading, and overwriting it by hand. One command does it.

Because dpm lives in  ~/.pm  and is not tracked by the dpkg database,  apt upgrade  will never see it — and it shouldn't. Self-upgrading is therefore a necessity of the self-managed domain, not a convenience feature.


