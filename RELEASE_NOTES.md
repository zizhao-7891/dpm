# dpm v0.4.5 — 修复无 xz 命令时索引更新全部失败

- **修复**：v0.4.4 把 deb 解包换成 libarchive 并从依赖里移除 `xz-utils`，但仓库索引解压 `decompress_to_file()`（`repo.c`）仍 fork 外部 `xz -dc`/`gzip -dc` 命令。在缺少这些命令的系统（精简发行版 / 容器 / 新装环境）上，`main/contrib/non-free/.../Packages.xz` 全部报「无法解压包索引!」，最终「N 个索引更新失败」「软件包未在索引中找到」，导致无法安装任何软件
- **方案**：索引解压同样改用 libarchive 自包含实现——`archive_read_support_filter_all()` + `archive_read_support_format_raw()` 直接解裸压缩流（xz/lzma/gz/bz2/zstd/lz4 全覆盖），彻底不依赖任何外部压缩命令，与 v0.4.4 的 deb 解包路径统一
- 验证：libarchive 裸流解压真实 xz/gz 样本逐字节正确；清空索引缓存后 `dpm update` 重新下载解压全部 12 个索引成功、`dpm search` 能查到包；单测 29/29 通过，CLI/GUI 均编译通过
- 建议用户：升级后先 `dpm update` 重建索引缓存（旧版本因解压失败未生成可用的索引）

# dpm v0.4.4 — 去外部解包依赖 + 软件评分

- **libarchive 替换外部解包命令**：`extract_deb` 改用 libarchive 直接解 `control.tar.zst/xz/gz`，不再 fork `gzip/xz/zstd/tar`。实测在无 zstd、无 xz 命令的环境下仍能正常解析 .deb——彻底消除"缺压缩命令导致装包失败"的隐患
- **软件评分**：详情面板新增「评分」区——显示平均分（`★★★☆☆ 3.0 分（3 人评分）`）+ 5 个可点击星按钮，点击即打分；卡片右下角显示平均分（如 `★4.0`）。评分持久化到 `~/.config/dpm/ratings`（遵循 XDG_CONFIG_HOME），改分自动覆盖（不重复计数）
- 构建依赖变更：deb 依赖从 `xz-utils/gzip/bzip2` 改为 `libarchive13 | libarchive13t64`
- 单测 29/29 通过，CLI/GUI 均编译通过，xvfb 实测评分显示/打分/持久化正常

# dpm v0.4.3 — 首页推荐 + 分类并入左侧导航栏

- **首页**：默认打开「首页」，展示一组精选推荐软件包（firefox / chromium / libreoffice / gimp / vim / git / htop 等常见应用），带「首页 · 精选推荐」大标题
- **分类并入左侧导航栏**：移除顶部下拉框，分类改为左侧导航项，与「首页 / 全部 / 已安装 / 可升级 / 软件源 / 任务」同栏，用横线分 4 组（首页 / 软件视图 / 分类 / 系统功能）
- 点分类项时卡片按 Debian Section 过滤、标题与状态栏同步更新；切页自动清空搜索框避免干扰
- 单测 29/29 通过，CLI/GUI 均编译通过，xvfb 截图实测首页与分类切换正常

# dpm v0.4.2 — 修复精简系统无 /run/lock 导致提权命令失败

- **修复**: 部分精简系统（如某些容器/定制发行版）不存在 `/run/lock` 目录，导致 GUI 派生任务经 pkexec 提权后 `open("/run/lock/dpm.lock")` 返回 `ENOENT`， Reported as "无法打开锁文件: No such file or directory"，使「升级 dpm 自身」等所有提权命令失败
- 获取排他锁前先 `dpm_mkdir_p("/run/lock")` 确保锁目录存在（此时已提权为 root，具备写权限）
- 单测 29/29 通过，CLI/GUI 均编译通过，专项模拟验证锁目录缺失时修复前后行为

# dpm v0.4.1 — GUI 软件分类筛选

- **分类筛选下拉框**：GUI 顶部工具栏新增「分类」下拉框，按 Debian 索引的 `Section` 字段把软件归为 10 类：全部分类 / 开发工具 / 办公与文本 / 网络与通信 / 图形与多媒体 / 游戏 / 系统工具 / 库文件 / 科学与教育 / 其他
- **叠加过滤**：分类与搜索框、左侧「已安装 / 可升级」视图三者叠加过滤；状态栏实时显示当前分类与命中数量（如 `分类「开发工具」：显示 80 个软件包`）
- Package 结构新增 `section` 字段（原索引已读取但未保存），解析/释放/深拷贝路径均已补齐
- 单测 29/29 通过，CLI/GUI 均编译通过，xvfb 截图实测切换分类后卡片内容正确刷新

# dpm v0.4.0 — Discover 风格 GUI + 安装本地包 / 双击 .deb 打开

- **Discover 风格界面**：重构为左侧分类导航栏（全部软件 / 已安装 / 可升级 / 软件源 / 任务）+ 顶部 HeaderBar（搜索 + 窗口按钮）+ 应用卡片网格 + 右侧详情面板 + 底部任务进度。点击卡片在右侧显示包名、版本、描述、依赖、大小及安装/卸载按钮
- **安装本地软件包**：顶部新增「安装本地软件包」按钮，打开文件选择器选 .deb，解析元数据后在详情面板展示并提供「安装」按钮（走 `dpm install <path>`）
- **双击 .deb 打开 dpm**：注册 MIME 关联 `application/vnd.debian.binary-package`，双击 .deb 直接弹出 dpm 界面并显示该包详情；`dpm gui <file.deb>` 也可直接打开
- 保留原有任务队列、进度解析、任务完成后自动刷新包列表、升级 dpm 自身、Breeze/商店双主题
- 单测 29/29 通过，CLI/GUI 均编译通过，Screenshot 实测布局与本地包预览正常

---

# dpm v0.3.3 — 修复仓库改名后 upgrade-dpm 失效

- **修复自升级失效**：GitHub 账号从 `zizhao-7891` 改名为 `zizhao-lito` 后，`upgrade-dpm` 因 URL 校验写死旧账号名而报「未找到有效的升级包资产」。现改为：
  - 最新 Release 查询改用**仓库数字 ID** 端点 `api.github.com/repositories/1431704303/releases/latest`，仓库再怎么改名都不会失效；
  - 资产 URL 校验去掉硬编码账号名，只校验 GitHub releases 下载路径（URL 来自官方 API，本身可信）。

---

# dpm v0.3.2 — 下载进度加批次计数 + 防刷屏

- **下载进度条加批次计数**：下载包时显示 `[i/n] 包名 [进度条] 百分比 时间 速度`，例如 `[3/12] htop [####--------] 33% 剩余 8s 1.2 MB/s`，完成态显示 `用时 Xs` 与平均速度。批次计数沿用安装/卸载的 `[i/n]` 格式
- **下载不再刷屏**：进度只在 stdout 是终端时用 `\r` 原地刷新；管道/重定向/GUI 捕获下保持静默（GUI 走 `#dpm-progress` 协议行）。刷新节流 0.1s→0.25s，且同一百分比不重复绘制
- 下载仍由内置 HTTP 库完成，不调用外部 `curl`/`wget` 命令

---

# dpm v0.3.1 — 进度条补回速度 + GUI 自更新与索引后自动刷新

- **下载进度条补回速度**：`htop [###-----------------] 17% 剩余 8s 375 KB/s`（包名 + 进度条 + 百分比 + 剩余时间 + 速度；dpm 始终用内置 HTTP 库自己下载，不调用外部 `curl`/`wget` 命令）
- **GUI 可自更新**：新增「升级 dpm 自身」按钮，调用 CLI 的 `upgrade-dpm` 从 GitHub Release 自更新（走 pkexec）
- **GUI 更新索引后自动重载包列表**：任务完成回调对 install/remove/upgrade/update 等任务自动调用 `refresh_packages()`，保留当前搜索关键字，不再需要重启 GUI 才能看到新包/新版本

---

# dpm v0.3.0 — 进度条格式精简：包名 + 进度条 + 百分比 + 剩余时间

CLI 下载/安装/卸载的进度显示改为更紧凑、信息密度更高的格式，去掉冗余输出。

| 阶段 | 旧格式 | 新格式 |
|------|--------|--------|
| 下载 | `下载 htop_3.3.0-4build1_amd64.deb [bar] 45% 1.2 MB/s` + 单独一行 `已下载: /var/cache/...` | `htop [bar] 45% 剩余 8s`（包名、无 .deb、ETA、删掉"已下载"行） |
| 安装 | `正在安装 [1/12] htop` | `安装 [bar] 45% htop` |
| 卸载 | `正在卸载 [1/3] foo` | `卸载 [bar] 45% foo` |

- 下载进度用**包名**（调用方传入）而非带版本/架构的文件名，且去掉冗余的"已下载: 路径"行
- 末段显示**预计剩余时间**（ETA，对齐 C# 原版 `FormatRemainingTime`），而非速度
- 安装/卸载用统一的 20 格进度条 + 百分比 + 当前包名，百分比按 `(i+1)/n` 推进保证末项为 100%
- 公共进度条渲染 `dpm_render_bar()` 消除三处重复代码；GUI 协议行不受影响

---

# dpm v0.2.9 — CLI 下载/安装补上人类可读进度条

## v0.2.9 亮点

### 修复：进度条只出现在更新索引，下载/安装全程静默
- **现象**：`sudo dpm install elisa` 只有"正在更新索引 [bar]"有进度，真正耗时的
  下载包和安装包阶段只打印一行"已下载: …"，没有任何进度反馈——看起来像"光有索引进度条"。
- **根因**：所有下载进度回调和安装/卸载进度行都被 `dpm_progress_enabled()` 门控，
  仅 GUI 模式（`--progress`/`DPM_PROGRESS`）输出；CLI 下回调直接 return。
  唯独索引阶段的 `正在更新索引 [bar]` 是无条件 `printf`，所以只剩它有进度。
- **修复**：
  - http 进度回调改为**双模式**：GUI 仍输出 `#dpm-progress` 协议行；CLI 对 `.deb`
    包下载输出人类可读进度条（`下载 xxx [####---] 45% 1.2 MB/s`，`\r` 原地刷新，
    完成显示 100% 与真实速度）。索引下载（InRelease/Packages）保持静默，避免与
    "正在更新索引"总进度条重复。
  - 下载批次输出加 `[i/n]` 前缀；安装/卸载阶段 CLI 输出 `正在安装/卸载 [i/n] 包名`。
- 效果：CLI 安装现在依次显示 索引进度条 → 下载进度条(带速度) → 安装进度，全程有反馈。

---

# dpm v0.2.8 — pkexec 仅在 GUI 下使用，终端保持 sudo

## v0.2.8 亮点

### 改动：pkexec 自动提权仅对 GUI 任务生效
- **原因**：v0.2.6 让所有特权命令在非 root 下自动 `pkexec`——在纯终端里执行
  `dpm update` 会突然弹出图形授权框，很突兀；SSH/无图形会话下还会直接失败。
- **新行为**：
  - **终端 CLI**：非 root 运行特权命令不再自动提权，改为提示 `请使用 sudo 运行: sudo dpm ...`
    （保持传统包管理器的习惯）。
  - **GUI 派生任务**：GUI 的每项操作通过内部 `--from-gui` 标记告知 CLI 入口，
    经 `pkexec` 弹 PolicyKit 授权框提权——图形界面下一次授权缓存约 5 分钟。
  - **只读命令**（search/check 等）与 `dpm gui` 本身：普通用户直接运行，不受影响。
- 实现：`main.c` 用 `--from-gui` 区分调用来源；`gui.c` 的 `run_cmd()` 派生子进程时带上该标记。

---

# dpm v0.2.7 — 修复 install 卡死：依赖求解提速 13 倍 + 冲突消解

## v0.2.7 亮点

### 修复：`dpm install` 更新索引后长时间无响应
- **现象**：`dpm install elisa` 显示"正在更新索引"到 100% 后长时间没有任何输出，
  看似卡死（实测 43 秒 CPU 跑满）。
- **根因一（性能）**：依赖求解的名字索引（`bucket_get`/`bucket_push`）用线性扫描，
  在 12 万包规模退化为 O(n²)——`dpm_streq` 被调用约 **40 亿次**。
  改用**哈希表 + 开放寻址槽位**后，elisa 求解从 **43 秒降到 3.4 秒**（提速 13 倍）。
- **根因二（无反馈）**：求解阶段此前完全静默。现在输出"正在分析依赖关系，请稍候…"，
  并向 GUI 输出 `#dpm-progress solve 0→100` 协议行，任务面板实时显示求解进度。

### 修复：virtual provider 冲突导致 KDE/Qt 大包装不上
- elisa 等 KDE 应用依赖 `libqt5gui5 | libqt5gui5-gles` 这类二选一 provider。
  旧贪心求解器选了版本更高的 `libqt5quick5-gles`，它又强制拉入 `libqt5gui5-gles`，
  与已选的 OpenGL 版 `libqt5gui5t64` 互斥 → `依赖冲突` 安装失败。
- 选候选时新增**前向一层冲突检测**（含间接依赖），自动跳过会引入互斥包的 provider。
  elisa 现正确解出 196 个包，无冲突。

### 修复：`free_changes` 释放了错误指针（潜在崩溃）
- `free_changes()` 循环里推进了数组指针 `c`，结尾却 `free(c)` 释放"原指针 + n"
  （数组末尾之外），导致 `free(): invalid pointer` → signal 6 崩溃。
  改为 `free(c - n)` 释放原数组指针。经 AddressSanitizer 验证零错误。

---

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
