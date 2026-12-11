# dpm v0.2.6 — pkexec 默认提权 + PolicyKit action

## v0.2.6 亮点

### 默认 pkexec 提权（不再要求 sudo dpm）
- 特权命令（update/install/remove 等）由普通用户运行时**自动经 pkexec 提权**，
  弹出标准 PolicyKit 授权框；只读命令（search/check 等）无需任何授权直接可用。
- 新增 **PolicyKit action**（`com.github.zizhao-7891.dpm.policy`）：授权弹窗显示
  "运行 dpm 软件包管理操作" 与 dpm 图标；`auth_admin_keep` 让一次验证缓存约
  5 分钟，GUI 连续装包不用反复输密码。
- `--_pkexec` 重入标记防提权死循环；找不到 pkexec 时回退提示用 sudo。

### 只读命令免 root
- `search` / `check` / `check-sources` / `check-filesystem` / `source list` / `--help`
  普通用户直接可用（跳过 /run/lock 写锁与缓存目录创建）。

### GUI：按需提权 + 修复跨线程崩溃
- 桌面启动器直接 `dpm gui`（普通用户），每个任务自动走 pkexec 提权。
- 修复 `append_log` 跨线程崩溃：任务工作线程直接写 GtkTextBuffer 导致
  "Invalid text buffer iterator" → signal 11，现统一经 g_idle_add 回主线程。
- `--progress` 旗标：进度协议行改经 argv 传递（pkexec 会清洗环境变量）。

---

# dpm v0.2.5 — CLI 输出不再刷进度协议行

## v0.2.5 亮点

### 修复：`dpm update` 等命令刷屏
- `#dpm-progress` 机器可读进度协议行（供 GUI 进度条解析）此前**无条件输出到
  stderr**，导致纯 CLI 使用时 `dpm update` 刷出大量 `#dpm-progress download …`
  杂讯——看起来像开了 --verbose，其实不是。
- 现在协议行**仅在 `DPM_PROGRESS=1` 时输出**（GUI 启动子命令时自动设置）；
  普通终端下 `dpm update` 只显示人类可读的进度条与结果摘要。
- 顺带修复下载进度节流：总大小未知（dltotal=0）时节流条件失效导致的逐包刷屏。
- GUI 模式下索引更新也输出 `#dpm-progress update` 行，任务进度条实时推进。

---

# dpm v0.2.4 — Firefox 式自绘标题栏

## v0.2.4 亮点

### 窗口完全自包含（像 Firefox）
- 标题栏 + 最小化/最大化/关闭按钮改为 **CSD 客户端自绘**，全部画在窗口内部，
  不再依赖窗口管理器装饰 —— 任何桌面/窗口管理器下观感一致，和 Firefox 同款做法。
- 搜索框移入标题栏（类似 Firefox 地址栏），界面更紧凑。
- 窗口按钮由 Breeze 主题渲染（breeze-gtk-theme 依赖保证），灰白扁平风格。

---

# dpm v0.2.3 — Breeze 主题开箱即用

## v0.2.3 亮点

### Breeze 主题成为依赖
- GUI 包依赖 `breeze-gtk-theme`（Debian/Ubuntu 通用包名）：安装 dpm 即自动
  带上 Breeze GTK 主题，开箱即是 Breeze 外观。
- GUI 检测到 Breeze 主题时主动启用（`gtk-theme-name=Breeze`），任何桌面
  环境下默认就是 Breeze；设置 `GTK_THEME` 环境变量可覆盖。
- 商店皮肤仍可选：`dpm gui --theme=store`。

---

# dpm v0.2.2 — 跟随 Breeze / 系统主题

## v0.2.2 亮点

### 主题跟随系统（Breeze）
- `dpm gui` 现在默认**跟随系统主题**：检测到 KDE Plasma 或 Breeze GTK 主题时，
  界面不再覆盖自制皮肤，完整呈现 Breeze 外观。
- **最小化 / 最大化 / 关闭按钮**改为由窗口管理器绘制（不再使用 CSD 自绘标题栏），
  在 KDE 下即为标准 Breeze 窗口装饰。
- 商店皮肤（蓝色渐变 HeaderBar）保留：`dpm gui --theme=store` 或
  `DPM_GUI_THEME=store` 可随时切回；`--theme=system` 强制系统主题。

---

# dpm v0.2.1 — 软件商店级 GUI + 全发行版支持

## v0.2.1 亮点

### 全新 GUI（spark-store 风格）
- **蓝色渐变 HeaderBar** + 圆角搜索框、白色卡片网格、彩色操作按钮、
  状态胶囊徽标（已安装/可升级/未安装）。
- **底部总进度条** + **「任务」页实时队列**：每个任务带独立进度条、
  状态图标（进行中/完成/失败）与实时日志。
- **功能全集**：安装 / 卸载 / 彻底清除 / 重装 / 下载 / 锁定 / 解锁 /
  升级全部 / 修复依赖 / 更新索引 / 初始化源 / 测速换镜像 / 一致性检查 /
  检查文件系统 / 清理缓存 — 15 个操作全部图形化。
- 任务串行队列执行，命令输出实时解析 #dpm-progress 进度协议。

### 桌面集成
- 安装后应用菜单出现 **「dpm 软件商店」** 启动器（dpm.desktop）。
- 全新矢量图标（dpm.svg），支持图标缓存。

### 全 deb 系发行版支持
- 新命令 **dpm init-sources**：读取 /etc/os-release 自动识别
  Debian / Ubuntu / 及其衍生版，按发行版和版本代号生成正确软件源。
- **自动探测可用镜像**：官方源连不通时自动选阿里云/清华/USTC/华为/腾讯等
  可达镜像（国内网络直接可用）。
- postinst 安装后自动执行：init-sources → change-all-mirrors
  （测速切换最快镜像）。
- 修复索引解析的段落分割 bug（strtok 吞空行导致全索引只解析出一条），
  12 万+ 软件包正常搜索。

### CLI 进度输出
- 下载/安装/移除输出机器可解析进度行 #dpm-progress，
  驱动 GUI 进度条；人类可读输出不变。

## 下载

| 资产 | 架构 | GUI |
|------|------|-----|
| dpm_0.2.1_amd64.deb | amd64 | GTK3 + CLI |
| dpm_0.2.1_arm64.deb | arm64 | GTK3 + CLI |
| dpm_0.2.1_armhf.deb | armhf | GTK3 + CLI |

---

# v0.2.0 — C port + GTK GUI + Multi-architecture

Rewrite of dpm from C#/.NET 8 to **C11** with GTK3 GUI and real
multi-architecture builds. Full feature parity with the C# original
(gpgv signature verification, dependency resolution, maintainer scripts,
triggers, mirror benchmarking, self-upgrade) with zero .NET runtime
dependency — 22 MB to 70 KB. GTK GUI compiled into every architecture
(amd64, arm64, armhf).
