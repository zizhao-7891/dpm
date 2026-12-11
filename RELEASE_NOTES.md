# dpm v0.2.0 — C port + GTK GUI + Multi-architecture

This release is a complete rewrite of dpm from C#/.NET 8 to **C11**, with a
brand-new **GTK3 graphical interface** and **real multi-architecture** packages.

## Highlights

### Full C11 port
- Ported all 5,203 lines of the original C# implementation to modular C11.
- Preserved the complete feature set: repository index updates with GPG
  signature verification (gpgv) and SHA-256 checks, dependency resolution with
  version constraints / Provides / alternatives and conflict audits, install /
  reinstall / remove / purge / upgrade / fix / hold, both dpkg-managed and
  dpm-managed backends, maintainer scripts, triggers, mirror benchmarking and
  self-upgrade.
- Zero .NET runtime dependency — smaller, faster startup.

### GTK3 GUI (`dpm gui`) — on ALL architectures
- **Packages** tab: search, refresh indexes, install, remove, upgrade-all.
- **Sources** tab: view repositories, benchmark and switch to the fastest mirror.
- **Log** tab: live output of executed commands.
- The GTK GUI is compiled into **every** architecture (amd64, arm64, armhf),
  not just amd64.

### Real multi-architecture builds
- Built from source with proper cross-compilers and isolated target sysroots;
  each package is validated so its `Architecture` field matches the actual ELF.
- All three architectures include the full GTK GUI, cross-compiled against
  GTK3 libraries prepared in per-architecture sysroots.

### Default repository source preconfigured
- Restoring the behavior of early releases (v0.1.25–v0.1.30), the Tsinghua
  Debian mirror is preconfigured at `/etc/dpm/sources.list.d/tuna.list`, so
  `dpm update` / `dpm install` work out of the box after installation.

## Downloads

| Asset | Architecture | GUI |
|-------|--------------|-----|
| `dpm_0.2.0_amd64.deb` | amd64 | GTK3 + CLI |
| `dpm_0.2.0_arm64.deb` | arm64 | GTK3 + CLI |
| `dpm_0.2.0_armhf.deb` | armhf | GTK3 + CLI |

## Build from source

```sh
make                       # CLI + GTK GUI
make cli                   # CLI only
ARCH=all ./build-deb.sh    # build all three .deb packages
```

Requires `libcurl`, `OpenSSL`, and (for the GUI) `GTK3`.

## Verification

- 29 core-algorithm unit tests pass (version comparison, dependency parsing,
  wildcards, SHA-256, JSON).
- GUI verified rendering under Xvfb.
- All three packages verified: control architecture matches binary ELF.
