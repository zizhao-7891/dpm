using System.Diagnostics;
using System.Formats.Tar;
using System.Globalization;
using System.IO.Compression;
using System.Buffers.Binary;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;
using Microsoft.Win32.SafeHandles;

internal static class Program
{
    private const string SourceDirectory = "/etc/dpm/sources.list.d";
    private const string NoPurgeFile = "/etc/dpm/no-purge.list";
    private const string CacheDirectory = "/var/cache/dpm";
    private const string IndexDirectory = CacheDirectory + "/list";
    private const string PackageDirectory = CacheDirectory + "/deb";
    private const string DpmStateDirectory = "/var/lib/dpm";
    private const string DpmPackageDirectory = DpmStateDirectory + "/packages";
    private const string DpmTriggerFile = DpmStateDirectory + "/triggers.json";
    private const string AutoInstalledFile = DpmStateDirectory + "/auto-installed";
    private const string HeldPackagesFile = DpmStateDirectory + "/held-packages";
    private const string DpmLockFile = "/run/lock/dpm.lock";
    private const int LockExclusive = 2;
    private const int LockNonBlocking = 4;
    private const string GitHubRepository = "zizhao-7891/dpm";
    private const string LatestReleaseApi = "https://api.github.com/repos/" + GitHubRepository + "/releases/latest";
    private const string GitHubProxyPrefix = "https://gh-proxy.org/";
    private const int MirrorBenchmarkBytes = 512 * 1024;
    private static readonly MirrorCandidate[] DebianMirrors =
    [
        new("清华大学", "https://mirrors.tuna.tsinghua.edu.cn/debian/", "https://mirrors.tuna.tsinghua.edu.cn/debian-security/"),
        new("中国科学技术大学", "https://mirrors.ustc.edu.cn/debian/", "https://mirrors.ustc.edu.cn/debian-security/"),
        new("阿里云", "https://mirrors.aliyun.com/debian/", "https://mirrors.aliyun.com/debian-security/"),
        new("华为云", "https://repo.huaweicloud.com/debian/", "https://repo.huaweicloud.com/debian-security/"),
        new("北京外国语大学", "https://mirrors.bfsu.edu.cn/debian/", "https://mirrors.bfsu.edu.cn/debian-security/"),
        new("上海交通大学", "https://mirror.sjtu.edu.cn/debian/", "https://mirror.sjtu.edu.cn/debian-security/"),
        new("南京大学", "https://mirror.nju.edu.cn/debian/", "https://mirror.nju.edu.cn/debian-security/"),
        new("浙江大学", "https://mirrors.zju.edu.cn/debian/", "https://mirrors.zju.edu.cn/debian-security/"),
        new("腾讯云", "https://mirrors.cloud.tencent.com/debian/", "https://mirrors.cloud.tencent.com/debian-security/"),
        new("网易", "https://mirrors.163.com/debian/", "https://mirrors.163.com/debian-security/"),
        new("Debian CDN", "https://deb.debian.org/debian/", "https://deb.debian.org/debian-security/"),
        new("Kernel.org", "https://mirrors.edge.kernel.org/debian/", "https://mirrors.edge.kernel.org/debian-security/"),
        new("RWTH Aachen", "https://ftp.halifax.rwth-aachen.de/debian/", "https://ftp.halifax.rwth-aachen.de/debian-security/"),
        new("Waterloo", "https://mirror.csclub.uwaterloo.ca/debian/", "https://mirror.csclub.uwaterloo.ca/debian-security/"),
        new("Princeton", "https://mirror.math.princeton.edu/pub/debian/", "https://mirror.math.princeton.edu/pub/debian-security/")
    ];
    private static readonly MirrorCandidate[] UbuntuMirrors =
    [
        new("清华大学", "https://mirrors.tuna.tsinghua.edu.cn/ubuntu/", "https://mirrors.tuna.tsinghua.edu.cn/ubuntu/"),
        new("中国科学技术大学", "https://mirrors.ustc.edu.cn/ubuntu/", "https://mirrors.ustc.edu.cn/ubuntu/"),
        new("阿里云", "https://mirrors.aliyun.com/ubuntu/", "https://mirrors.aliyun.com/ubuntu/"),
        new("华为云", "https://repo.huaweicloud.com/ubuntu/", "https://repo.huaweicloud.com/ubuntu/"),
        new("北京外国语大学", "https://mirrors.bfsu.edu.cn/ubuntu/", "https://mirrors.bfsu.edu.cn/ubuntu/"),
        new("上海交通大学", "https://mirror.sjtu.edu.cn/ubuntu/", "https://mirror.sjtu.edu.cn/ubuntu/"),
        new("南京大学", "https://mirror.nju.edu.cn/ubuntu/", "https://mirror.nju.edu.cn/ubuntu/"),
        new("腾讯云", "https://mirrors.cloud.tencent.com/ubuntu/", "https://mirrors.cloud.tencent.com/ubuntu/"),
        new("Ubuntu archive", "https://archive.ubuntu.com/ubuntu/", "https://archive.ubuntu.com/ubuntu/"),
        new("Kernel.org", "https://mirrors.edge.kernel.org/ubuntu/", "https://mirrors.edge.kernel.org/ubuntu/"),
        new("Princeton", "https://mirror.math.princeton.edu/pub/ubuntu/", "https://mirror.math.princeton.edu/pub/ubuntu/"),
        new("OSUOSL", "https://ubuntu.osuosl.org/ubuntu/", "https://ubuntu.osuosl.org/ubuntu/")
    ];
    private static readonly string[] DefaultNoPurgePackages =
    [
        "dpkg",
        "systemd",
        "systemd-sysv",
        "linux-image-*"
    ];
    private static readonly HttpClient Http = new(new HttpClientHandler
    {
        AllowAutoRedirect = true
    })
    {
        Timeout = TimeSpan.FromMinutes(15)
    };

    static Program()
    {
        Http.DefaultRequestHeaders.UserAgent.ParseAdd("dpm/0.1");
    }

    private static ConfirmationMode Confirmation = ConfirmationMode.Prompt;
    private static bool Verbose;
    private static readonly Dictionary<string, string> Translations = LoadTranslations();
    private static List<PackageRecord>? PackageCache;
    private static HashSet<string>? SystemPackageFiles;

    private static async Task<int> Main(string[] args)
    {
        var assumeYes = args.Any(argument => argument is "-y" or "--yes");
        var assumeNo = args.Any(argument => argument is "-n" or "--no");
        var fixBroken = args.Any(argument => argument is "-f" or "-fix" or "--fix-broken");
        var noAutoRemove = args.Contains("--no-autoremove", StringComparer.Ordinal);
        var force = args.Contains("--force", StringComparer.Ordinal);
        Verbose = args.Any(argument => argument is "--verbose" or "--all-log");
        if (assumeYes && assumeNo)
        {
            Console.Error.WriteLine("Error: -y and -n cannot be used together.");
            return 2;
        }
        Confirmation = assumeYes
            ? ConfirmationMode.Yes
            : assumeNo ? ConfirmationMode.No : ConfirmationMode.Prompt;
        args = args.Where(argument =>
            argument is not ("-y" or "--yes" or "-n" or "--no" or "-f" or "-fix" or "--fix-broken" or
                "--no-autoremove" or "--force" or "--verbose" or "--all-log"))
            .ToArray();
        if (fixBroken && args.Length == 0)
            args = ["fix"];
        if (fixBroken && args[0] is not ("install" or "fix" or "fix-broken"))
        {
            Console.Error.WriteLine("Error: -f/--fix-broken can only be used with install or fix.");
            return 2;
        }

        if (GetEffectiveUid() != 0)
        {
            Console.Error.WriteLine(T("Error: dpm must be run as root. It will not attempt privilege escalation."));
            return 1;
        }

        if (args.Length == 0 || args[0] is "--help" or "-h")
        {
            PrintUsage();
            return args.Length == 0 ? 2 : 0;
        }
        if (noAutoRemove && args[0] is not ("remove" or "uninstall" or "purge"))
        {
            Console.Error.WriteLine("Error: --no-autoremove can only be used with remove, uninstall, or purge.");
            return 2;
        }
        if (force && args[0] is not ("remove" or "uninstall" or "purge"))
        {
            Console.Error.WriteLine("Error: --force can only be used with remove, uninstall, or purge.");
            return 2;
        }

        try
        {
            VerboseLog($"命令: dpm {string.Join(' ', args)}");
            using var operationLock = AcquireDpmLock();
            Directory.CreateDirectory(IndexDirectory);
            Directory.CreateDirectory(PackageDirectory);
            switch (args[0])
            {
                case "update":
                case "up":
                    RequireCount(args, 1);
                    await UpdateAsync();
                    break;
                case "check-sources":
                    RequireCount(args, 1);
                    await CheckSourcesAsync();
                    break;
                case "change-all-mirrors":
                    RequireCount(args, 1);
                    await ChangeAllMirrorsAsync();
                    break;
                case "source":
                    ManageSources(args);
                    break;
                case "install":
                    if (args.Length < 2 && !fixBroken)
                        throw new ArgumentException("Usage: dpm install PACKAGE [PACKAGE ...]");
                    await UpdateAsync();
                    await InstallAsync(args[1..], fixBroken);
                    break;
                case "fix":
                case "fix-broken":
                    if (args.Length > 1) throw new ArgumentException("Usage: dpm fix");
                    await UpdateAsync();
                    await InstallAsync([], true);
                    break;
                case "reinstall":
                    RequireCount(args, 2);
                    await UpdateAsync();
                    await ReinstallAsync(args[1]);
                    break;
                case "remove":
                case "uninstall":
                    if (args.Length < 2) throw new ArgumentException("Usage: dpm remove PACKAGE [PACKAGE ...]");
                    await RemoveAsync(args[1..], false, noAutoRemove, force);
                    break;
                case "purge":
                    if (args.Length < 2) throw new ArgumentException("Usage: dpm purge PACKAGE [PACKAGE ...]");
                    await RemoveAsync(args[1..], true, noAutoRemove, force);
                    break;
                case "hold":
                    if (args.Length < 2) throw new ArgumentException("Usage: dpm hold PACKAGE|PATTERN [...]");
                    await SetHeldPackagesAsync(args[1..], true);
                    break;
                case "unhold":
                    if (args.Length < 2) throw new ArgumentException("Usage: dpm unhold PACKAGE|PATTERN [...]");
                    await SetHeldPackagesAsync(args[1..], false);
                    break;
                case "upgrade":
                    if (args.Length > 2) throw new ArgumentException("Usage: dpm upgrade [package]");
                    await UpgradeAsync(args.Length == 2 ? args[1] : null);
                    break;
                case "upgrade-dpm":
                    RequireCount(args, 1);
                    await UpgradeDpmAsync();
                    break;
                case "check":
                    RequireCount(args, 1);
                    await RunDpkgAsync(["--audit"]);
                    CheckDpmStatus();
                    break;
                case "check-filesystem":
                    RequireCount(args, 1);
                    await RunDpkgAsync(["--verify"]);
                    CheckDpmFiles();
                    break;
                case "download":
                    RequireCount(args, 2);
                    await DownloadAsync(args[1]);
                    break;
                case "clear":
                    RequireCount(args, 1);
                    ClearPackageCache();
                    break;
                case "search":
                    RequireCount(args, 2);
                    Search(args[1]);
                    break;
                default:
                    PrintUsage();
                    return 2;
            }

            return 0;
        }
        catch (OperationCanceledException ex)
        {
            Console.WriteLine(ex.Message);
            return 0;
        }
        catch (Exception ex)
        {
            Console.Error.WriteLine($"Error: {ex.Message}");
            return 1;
        }
    }

    private static async Task ValidateSystemPackageFilesAsync(string packageFile, PackageRecord expected)
    {
        var workDirectory = Path.Combine(DpmStateDirectory, "tmp", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(workDirectory);
        try
        {
            var (_, dataArchive) = ExtractDebMembers(packageFile, workDirectory);
            var dataTar = await DecompressArchiveAsync(dataArchive, workDirectory);
            var (files, directories) = ReadTarManifest(dataTar);
            var dpmPackages = ReadDpmPackages();
            foreach (var path in files)
            foreach (var package in dpmPackages)
            {
                if (!package.Files.Contains(path, StringComparer.Ordinal))
                    continue;
                if (directories.Contains(path, StringComparer.Ordinal) &&
                    package.Directories.Contains(path, StringComparer.Ordinal))
                    continue;
                throw new InvalidOperationException(
                    $"System package '{expected.Name}' conflicts with dpm-managed package '{package.Name}' at /{path}.");
            }
        }
        finally
        {
            if (Directory.Exists(workDirectory))
                Directory.Delete(workDirectory, true);
        }
    }

    private static FileStream AcquireDpmLock()
    {
        var stream = new FileStream(
            DpmLockFile,
            FileMode.OpenOrCreate,
            FileAccess.ReadWrite,
            FileShare.ReadWrite);
        if (flock(stream.SafeFileHandle, LockExclusive | LockNonBlocking) == 0)
            return stream;

        var error = Marshal.GetLastPInvokeError();
        stream.Dispose();
        if (error is 11 or 35)
            throw new InvalidOperationException(
                "Another dpm process is already running. Wait for it to finish before starting another operation.");
        throw new IOException($"Could not acquire dpm lock file '{DpmLockFile}' (errno {error}).");
    }

    [DllImport("libc", EntryPoint = "flock", SetLastError = true)]
    private static extern int flock(SafeFileHandle fileDescriptor, int operation);

    private static void PrintUsage()
    {
        Console.WriteLine("""
            dpm - Debian package manager
            Usage:
              dpm [-y | -n] COMMAND [ARGS...]
              dpm update
              dpm up                    (alias for update)
              dpm check-sources         (check configured source suite, architecture, and indexes)
              dpm change-all-mirrors   (test OS-compatible mirrors and save the fastest one)
              dpm source list           (list configured repository entries)
              dpm source add URI SUITE COMPONENT [...] (add a repository source)
              dpm source remove URI SUITE [COMPONENT ...] (remove matching repository entries)
              dpm install PACKAGE|PATTERN|FILE.deb [...] (updates indexes before installing)
              dpm fix                   (repair missing dependencies and configure pending packages)
              dpm -f | -fix             (alias for fix)
              dpm -f install PACKAGE... (repair existing dependencies and install packages)
              dpm reinstall PACKAGE|PATTERN
              dpm remove PACKAGE|PATTERN [...] [--no-autoremove] [--force]
              dpm uninstall PACKAGE|PATTERN [...] (alias for remove)
              dpm purge PACKAGE|PATTERN [...] [--no-autoremove] [--force] (remove packages and their configuration files)
              dpm hold PACKAGE|PATTERN [...] (prevent packages from being upgraded)
              dpm unhold PACKAGE|PATTERN [...] (allow packages to be upgraded again)
              dpm upgrade [PACKAGE|PATTERN]
              dpm upgrade-dpm           (upgrade dpm from the latest GitHub release)
              dpm check                 (dpkg consistency audit)
              dpm check-filesystem      (verify installed package files)
              dpm download PACKAGE|PATTERN
              dpm clear                 (clear downloaded .deb cache)
              dpm search TERM
            Options:
              -y, --yes                 automatically confirm package/cache changes
              -n, --no                  automatically cancel package/cache changes
              -f, -fix, --fix-broken    repair broken dependencies
              --no-autoremove           keep automatic orphan dependencies during remove/purge
              --force                   allow removing packages listed in /etc/dpm/no-purge.list
              --verbose                 show detailed diagnostic output
              --all-log                 alias for --verbose
            """);
    }

    private static void VerboseLog(string message)
    {
        if (Verbose)
            Console.Error.WriteLine($"[verbose] {message}");
    }

    private static string T(string message) =>
        Translations.TryGetValue(message, out var translated) ? translated : message;

    private static void VerboseLogOutput(string label, string output)
    {
        if (!Verbose || string.IsNullOrWhiteSpace(output))
            return;

        const int maxOutputLength = 4000;
        var text = output.TrimEnd();
        if (text.Length > maxOutputLength)
            text = text[..maxOutputLength] + $"{Environment.NewLine}... (截断，共 {output.Length} 个字符)";
        foreach (var line in text.Split('\n'))
            Console.Error.WriteLine($"[verbose] {label}: {line.TrimEnd('\r')}");
    }

    private static void RequireCount(string[] args, int count)
    {
        if (args.Length != count) throw new ArgumentException("Invalid arguments. Use dpm --help for usage.");
    }

    private static async Task UpdateAsync()
    {
        var sources = ReadSources();
        if (sources.Count == 0)
            throw new InvalidOperationException($"No deb sources found in {SourceDirectory}.");

        var architecture = await GetArchitectureAsync();
        var keyrings = GetKeyrings();
        VerboseLog($"更新索引: 检测到 {sources.Count} 个源、{keyrings.Count} 个签名密钥，系统架构 {architecture}。");
        if (keyrings.Count == 0)
            throw new InvalidOperationException("No APT signing keyrings found; refusing to use unsigned repository metadata.");

        var applicableSources = sources
            .Where(s => s.Architectures is null || s.Architectures.Contains(architecture, StringComparer.Ordinal))
            .ToList();
        if (applicableSources.Count == 0)
            throw new InvalidOperationException($"No configured repository supports architecture {architecture}.");
        var total = applicableSources.Sum(source => source.IsFlat ? 1 : source.Components.Count);
        var done = 0;
        var unchanged = 0;
        RenderIndexProgress(done, total);
        foreach (var source in applicableSources)
        {
            VerboseLog($"软件源: {source.Uri} {source.Suite} ({string.Join(", ", source.Components)})");
            var components = source.IsFlat ? new string?[] { null } : source.Components.Select(component => (string?)component);
            foreach (var component in components)
            {
                if (!await UpdateIndexAsync(source, component, architecture, keyrings))
                    unchanged++;
                RenderIndexProgress(++done, total);
            }
        }
        if (unchanged > 0)
            Console.WriteLine($"有 {unchanged} 个本地索引与服务器一致，已跳过下载。");
        VerboseLog($"索引更新完成: {done - unchanged} 个下载并验证，{unchanged} 个缓存未变化。");
    }

    private static async Task CheckSourcesAsync()
    {
        var sources = ReadSources();
        if (sources.Count == 0)
            throw new InvalidOperationException($"No deb sources found in {SourceDirectory}.");

        var architecture = await GetArchitectureAsync();
        var keyrings = GetKeyrings();
        if (keyrings.Count == 0)
            throw new InvalidOperationException("No APT signing keyrings found; refusing to use unsigned repository metadata.");

        var applicableSources = sources
            .Where(source => source.Architectures is null ||
                             source.Architectures.Contains(architecture, StringComparer.Ordinal))
            .ToList();
        if (applicableSources.Count == 0)
            throw new InvalidOperationException($"No configured repository supports architecture {architecture}.");

        var failures = 0;
        foreach (var source in applicableSources)
        {
            try
            {
                await ValidateSourceAsync(source, architecture, keyrings);
                Console.WriteLine($"可用: {source.Uri} {source.Suite}");
            }
            catch (Exception ex) when (ex is HttpRequestException or IOException or InvalidDataException or
                                       InvalidOperationException or TaskCanceledException)
            {
                failures++;
                Console.Error.WriteLine($"不可用: {source.Uri} {source.Suite}: {ex.Message}");
            }
        }

        Console.WriteLine($"软件源判定完成：{applicableSources.Count - failures} 个可用，{failures} 个不可用。");
        if (failures > 0)
            throw new InvalidOperationException($"{failures} configured software source(s) failed validation.");
    }

    private static async Task ChangeAllMirrorsAsync()
    {
        var sources = ReadSources();
        var operatingSystem = ReadOperatingSystem();
        var mirrors = GetMirrorCandidates(operatingSystem);
        var matchingSources = sources
            .Where(source => IsSupportedMirrorSource(source, operatingSystem))
            .ToList();
        if (matchingSources.Count == 0)
            throw new InvalidOperationException(
                $"No supported {operatingSystem.Id} mirror source entries were found to test.");

        var keyrings = GetKeyrings();
        if (keyrings.Count == 0)
            throw new InvalidOperationException("No APT signing keyrings found; refusing to use unsigned repository metadata.");

        var architecture = await GetArchitectureAsync();
        var applicableSources = matchingSources
            .Where(source => source.Architectures is null ||
                             source.Architectures.Contains(architecture, StringComparer.Ordinal))
            .GroupBy(source =>
                $"{source.Uri}\n{source.Suite}\n{string.Join(" ", source.Components)}",
                StringComparer.Ordinal)
            .Select(group => group.First())
            .ToList();
        if (applicableSources.Count == 0)
            throw new InvalidOperationException(
                $"No {operatingSystem.Id} mirror source supports architecture {architecture}.");

        Console.WriteLine($"系统: {operatingSystem.PrettyName}，架构: {architecture}");
        Console.WriteLine($"测试套件: {string.Join(", ", applicableSources.Select(source => source.Suite).Distinct(StringComparer.Ordinal))}");
        Console.WriteLine($"正在测试 {mirrors.Length} 个 {operatingSystem.Id} 镜像源...");
        using var concurrency = new SemaphoreSlim(4);
        var results = await Task.WhenAll(mirrors.Select(async mirror =>
        {
            await concurrency.WaitAsync();
            try
            {
                return await TestMirrorAsync(
                    mirror, applicableSources, architecture, keyrings, operatingSystem);
            }
            finally
            {
                concurrency.Release();
            }
        }));

        foreach (var result in results.OrderByDescending(result => result.BytesPerSecond))
        {
            if (result.Error is null)
                Console.WriteLine($"{result.Mirror.Name,-16} {result.BytesPerSecond / 1_000_000:0.00} MB/s");
            else
                Console.WriteLine($"{result.Mirror.Name,-16} 不可用: {result.Error}");
        }

        var fastest = results
            .Where(result => result.Error is null)
            .OrderByDescending(result => result.BytesPerSecond)
            .FirstOrDefault()
            ?? throw new InvalidOperationException(
                $"No {operatingSystem.Id} mirror passed signed metadata validation and speed testing; source files were not changed.");
        Console.WriteLine($"最快镜像源: {fastest.Mirror.Name} ({fastest.BytesPerSecond / 1_000_000:0.00} MB/s)");
        Console.WriteLine($"主仓库: {fastest.Mirror.MainUri}");
        if (!IsUbuntuBased(operatingSystem))
            Console.WriteLine($"安全更新仓库: {fastest.Mirror.SecurityUri}");

        var replacements = matchingSources
            .Select(source => source.Uri)
            .Distinct(StringComparer.Ordinal)
            .ToDictionary(
                sourceUri => sourceUri,
                sourceUri => GetMirrorUri(fastest.Mirror, sourceUri, operatingSystem),
                StringComparer.Ordinal);
        var updates = PrepareMirrorSourceUpdates(replacements);
        if (updates.Count == 0)
            throw new InvalidOperationException("No configured source lines could be updated.");

        Console.WriteLine($"将更新 {updates.Count} 个软件源文件；原文件会保留为 .change-all-mirrors-*.bak。");
        if (!ConfirmAction("是否保存最快镜像源？[y/N] "))
            return;

        SaveMirrorSourceUpdates(updates);
        Console.WriteLine($"已将匹配的软件源切换到 {fastest.Mirror.Name}。原软件源已备份。");
    }

    private static async Task<MirrorTestResult> TestMirrorAsync(
        MirrorCandidate mirror,
        IReadOnlyList<RepositorySource> sources,
        string architecture,
        IReadOnlyList<string> keyrings,
        OperatingSystemDetails operatingSystem)
    {
        using var timeout = new CancellationTokenSource(TimeSpan.FromSeconds(45));
        long totalBytes = 0;
        var totalBenchmarkTime = TimeSpan.Zero;
        try
        {
            foreach (var source in sources)
            {
                var mirrorUri = GetMirrorUri(mirror, source.Uri, operatingSystem);
                var candidateSource = source with { Uri = mirrorUri };
                var validation = await ValidateSourceAsync(
                    candidateSource, architecture, keyrings, timeout.Token);
                var stopwatch = Stopwatch.StartNew();
                totalBytes += await MeasureMirrorSpeedAsync(validation, timeout.Token);
                stopwatch.Stop();
                totalBenchmarkTime += stopwatch.Elapsed;
            }

            var speed = totalBenchmarkTime.TotalSeconds > 0
                ? totalBytes / totalBenchmarkTime.TotalSeconds
                : 0;
            VerboseLog($"镜像测速完成: {mirror.Name} {speed / 1_000_000:0.00} MB/s");
            return new MirrorTestResult(mirror, speed, null);
        }
        catch (Exception ex) when (ex is HttpRequestException or IOException or InvalidDataException or
                                   InvalidOperationException or OperationCanceledException)
        {
            VerboseLog($"镜像不可用: {mirror.Name}: {ex.Message}");
            return new MirrorTestResult(mirror, 0, ex.Message);
        }
    }

    private static async Task<long> MeasureMirrorSpeedAsync(
        ValidatedSource source,
        CancellationToken cancellationToken)
    {
        using var request = new HttpRequestMessage(HttpMethod.Get, source.PackageIndexUri);
        request.Headers.Range = new System.Net.Http.Headers.RangeHeaderValue(0, MirrorBenchmarkBytes - 1);
        using var response = await Http.SendAsync(
            request, HttpCompletionOption.ResponseHeadersRead, cancellationToken);
        if (!response.IsSuccessStatusCode)
            throw new HttpRequestException(
                $"Speed test failed for {source.PackageIndexUri}: HTTP {(int)response.StatusCode} {response.ReasonPhrase}.");

        await using var stream = await response.Content.ReadAsStreamAsync(cancellationToken);
        var buffer = new byte[32 * 1024];
        long received = 0;
        while (received < MirrorBenchmarkBytes)
        {
            var count = (int)Math.Min(buffer.Length, MirrorBenchmarkBytes - received);
            var read = await stream.ReadAsync(buffer.AsMemory(0, count), cancellationToken);
            if (read == 0)
                break;
            received += read;
        }
        if (received == 0)
            throw new InvalidDataException($"Speed test returned no package index data from {source.PackageIndexUri}.");
        return received;
    }

    private static MirrorCandidate[] GetMirrorCandidates(OperatingSystemDetails operatingSystem)
    {
        if (IsUbuntuBased(operatingSystem))
            return UbuntuMirrors;
        if (operatingSystem.Id == "debian" ||
            operatingSystem.IdLike.Contains("debian", StringComparer.Ordinal))
            return DebianMirrors;
        throw new InvalidOperationException(
            $"No mirror catalog is available for OS ID '{operatingSystem.Id}' " +
            $"(ID_LIKE: {string.Join(" ", operatingSystem.IdLike)}).");
    }

    private static bool IsSupportedMirrorSource(
        RepositorySource source,
        OperatingSystemDetails operatingSystem) =>
        !source.IsFlat &&
        (IsUbuntuBased(operatingSystem)
            ? IsUbuntuSource(source.Uri)
            : IsDebianMainSource(source.Uri) || IsDebianSecuritySource(source.Uri));

    private static bool IsUbuntuBased(OperatingSystemDetails operatingSystem) =>
        operatingSystem.Id == "ubuntu" ||
        operatingSystem.IdLike.Contains("ubuntu", StringComparer.Ordinal);

    private static string GetMirrorUri(
        MirrorCandidate mirror,
        string sourceUri,
        OperatingSystemDetails operatingSystem) =>
        !IsUbuntuBased(operatingSystem) && IsDebianSecuritySource(sourceUri)
            ? mirror.SecurityUri
            : mirror.MainUri;

    private static bool IsDebianMainSource(string sourceUri) =>
        Uri.TryCreate(sourceUri, UriKind.Absolute, out var uri) &&
        uri.AbsolutePath.TrimEnd('/').EndsWith("/debian", StringComparison.Ordinal);

    private static bool IsDebianSecuritySource(string sourceUri) =>
        Uri.TryCreate(sourceUri, UriKind.Absolute, out var uri) &&
        uri.AbsolutePath.TrimEnd('/').EndsWith("/debian-security", StringComparison.Ordinal);

    private static bool IsUbuntuSource(string sourceUri) =>
        Uri.TryCreate(sourceUri, UriKind.Absolute, out var uri) &&
        uri.AbsolutePath.TrimEnd('/').EndsWith("/ubuntu", StringComparison.Ordinal);

    private static OperatingSystemDetails ReadOperatingSystem()
    {
        var values = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var line in File.ReadLines("/etc/os-release"))
        {
            var separator = line.IndexOf('=');
            if (separator <= 0)
                continue;
            values[line[..separator]] = line[(separator + 1)..].Trim().Trim('"');
        }
        if (!values.TryGetValue("ID", out var id) || string.IsNullOrWhiteSpace(id) ||
            !values.TryGetValue("PRETTY_NAME", out var prettyName))
            throw new InvalidDataException("/etc/os-release must define ID and PRETTY_NAME.");
        id = id.ToLowerInvariant();
        string[] idLike = values.TryGetValue("ID_LIKE", out var relatedIds)
            ? relatedIds.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries)
                .Select(value => value.ToLowerInvariant())
                .ToArray()
            : Array.Empty<string>();
        return new OperatingSystemDetails(id, prettyName, idLike);
    }

    private static List<MirrorSourceUpdate> PrepareMirrorSourceUpdates(
        IReadOnlyDictionary<string, string> replacements)
    {
        var updates = new List<MirrorSourceUpdate>();
        IEnumerable<string> sourceFiles = Directory.Exists(SourceDirectory)
            ? Directory.EnumerateFiles(SourceDirectory)
                .Where(file => file.EndsWith(".list", StringComparison.Ordinal))
            : Enumerable.Empty<string>();
        foreach (var path in sourceFiles)
        {
            var originalLines = File.ReadAllLines(path);
            var changed = false;
            var updatedLines = originalLines.Select(line =>
            {
                var token = GetSourceUriToken(line);
                if (token is null ||
                    !Uri.TryCreate(token.Value.Value, UriKind.Absolute, out var uri) ||
                    !replacements.TryGetValue(uri.ToString(), out var replacement))
                    return line;
                changed = true;
                return line[..token.Value.Start] + replacement +
                       line[(token.Value.Start + token.Value.Length)..];
            }).ToArray();
            if (changed)
                updates.Add(new MirrorSourceUpdate(path, string.Join(Environment.NewLine, updatedLines) + Environment.NewLine));
        }
        return updates;
    }

    private static (int Start, int Length, string Value)? GetSourceUriToken(string line)
    {
        var tokens = new List<(int Start, int Length)>();
        for (var index = 0; index < line.Length;)
        {
            while (index < line.Length && char.IsWhiteSpace(line[index]))
                index++;
            if (index == line.Length)
                break;
            var start = index;
            while (index < line.Length && !char.IsWhiteSpace(line[index]))
                index++;
            tokens.Add((start, index - start));
        }
        if (tokens.Count < 3 || line.Substring(tokens[0].Start, tokens[0].Length) != "deb")
            return null;

        var sourceToken = 1;
        if (line[tokens[sourceToken].Start] == '[')
        {
            while (sourceToken < tokens.Count &&
                   line[tokens[sourceToken].Start + tokens[sourceToken].Length - 1] != ']')
                sourceToken++;
            sourceToken++;
        }
        if (sourceToken >= tokens.Count)
            return null;
        var token = tokens[sourceToken];
        return (token.Start, token.Length, line.Substring(token.Start, token.Length));
    }

    private static void SaveMirrorSourceUpdates(IReadOnlyList<MirrorSourceUpdate> updates)
    {
        var id = Guid.NewGuid().ToString("N");
        var staged = new List<(MirrorSourceUpdate Update, string TemporaryPath, string BackupPath)>();
        try
        {
            foreach (var update in updates)
            {
                if (new FileInfo(update.Path).LinkTarget is not null)
                    throw new IOException($"Refusing to replace symbolic-link source file '{update.Path}'.");
                var temporaryPath = update.Path + "." + id + ".tmp";
                var backupPath = update.Path + ".change-all-mirrors-" + id + ".bak";
                File.WriteAllText(temporaryPath, update.Content);
                File.SetUnixFileMode(temporaryPath, File.GetUnixFileMode(update.Path));
                File.Copy(update.Path, backupPath);
                staged.Add((update, temporaryPath, backupPath));
            }

            var applied = new List<(MirrorSourceUpdate Update, string BackupPath)>();
            try
            {
                foreach (var item in staged)
                {
                    File.Move(item.TemporaryPath, item.Update.Path, true);
                    applied.Add((item.Update, item.BackupPath));
                }
            }
            catch (Exception writeError)
            {
                var restoreErrors = new List<Exception>();
                foreach (var item in applied.AsEnumerable().Reverse())
                {
                    try
                    {
                        File.Copy(item.BackupPath, item.Update.Path, true);
                    }
                    catch (Exception restoreError)
                    {
                        restoreErrors.Add(restoreError);
                    }
                }
                if (restoreErrors.Count > 0)
                {
                    var errors = new List<Exception> { writeError };
                    errors.AddRange(restoreErrors);
                    throw new AggregateException(
                        "Could not update all source files and one or more original files could not be restored.",
                        errors);
                }
                throw new IOException("Could not update all Debian source files; original files were restored.", writeError);
            }
        }
        finally
        {
            foreach (var item in staged)
            {
                if (File.Exists(item.TemporaryPath))
                    File.Delete(item.TemporaryPath);
            }
        }
    }

    private static async Task<ValidatedSource> ValidateSourceAsync(
        RepositorySource source,
        string architecture,
        IReadOnlyList<string> keyrings,
        CancellationToken cancellationToken = default)
    {
        var distUri = source.IsFlat
            ? EnsureTrailingSlash(source.Uri)
            : EnsureTrailingSlash(source.Uri) + "dists/" + Uri.EscapeDataString(source.Suite) + "/";
        var temp = Path.Combine(Path.GetTempPath(), "dpm-check-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(temp);
        try
        {
            var releasePath = Path.Combine(temp, "Release");
            var inReleasePath = Path.Combine(temp, "InRelease");
            if (await TryDownloadToFileAsync(
                    new Uri(distUri + "InRelease"), inReleasePath, cancellationToken))
                await VerifyInReleaseAsync(inReleasePath, releasePath, keyrings, cancellationToken);
            else
            {
                await DownloadToFileAsync(new Uri(distUri + "Release"), releasePath, cancellationToken);
                var signaturePath = Path.Combine(temp, "Release.gpg");
                await DownloadToFileAsync(new Uri(distUri + "Release.gpg"), signaturePath, cancellationToken);
                await VerifyReleaseAsync(signaturePath, releasePath, keyrings, cancellationToken);
            }

            var releaseText = await File.ReadAllTextAsync(releasePath);
            var checksums = ParseSha256(releaseText);
            string? benchmarkIndexPath = null;
            if (!source.IsFlat)
            {
                var releaseSuite = GetReleaseField(releaseText, "Suite");
                var codename = GetReleaseField(releaseText, "Codename");
                if (!SuiteMatches(source.Suite, releaseSuite, codename))
                    throw new InvalidDataException(
                        $"configured suite '{source.Suite}' does not match signed Release Suite '{releaseSuite ?? "(missing)"}' or Codename '{codename ?? "(missing)"}'.");

                var releaseArchitectures = GetReleaseField(releaseText, "Architectures");
                if (releaseArchitectures is not null &&
                    !releaseArchitectures.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries)
                        .Contains(architecture, StringComparer.Ordinal))
                    throw new InvalidDataException(
                        $"signed Release metadata does not support architecture {architecture}.");

                var releaseComponents = GetReleaseField(releaseText, "Components");
                if (releaseComponents is not null)
                {
                    var declaredComponents = releaseComponents.Split(
                        (char[]?)null, StringSplitOptions.RemoveEmptyEntries);
                    var missingComponents = source.Components
                        .Where(component =>
                            !declaredComponents.Contains(component, StringComparer.Ordinal) &&
                            !declaredComponents.Contains("updates/" + component, StringComparer.Ordinal))
                        .ToArray();
                    if (missingComponents.Length > 0)
                        throw new InvalidDataException(
                            $"signed Release metadata does not provide configured component(s): {string.Join(", ", missingComponents)}.");
                }
            }

            if (source.IsFlat)
            {
                var indexPaths = new[] { "Packages.xz", "Packages.gz", "Packages" };
                var indexPath = indexPaths.FirstOrDefault(checksums.ContainsKey);
                if (indexPath is null)
                    throw new InvalidDataException(
                        $"signed Release metadata has no flat package index for {source.Uri}.");
                benchmarkIndexPath = indexPath;
            }
            else
            {
                foreach (var component in source.Components)
                {
                    var indexPaths = new[]
                    {
                        $"{component}/binary-{architecture}/Packages.xz",
                        $"{component}/binary-{architecture}/Packages.gz",
                        $"{component}/binary-{architecture}/Packages"
                    };
                    var indexPath = indexPaths.FirstOrDefault(checksums.ContainsKey);
                    if (indexPath is null)
                        throw new InvalidDataException(
                            $"signed Release metadata has no package index for {component}/{architecture}.");
                    benchmarkIndexPath ??= indexPath;
                }
            }
            if (benchmarkIndexPath is null)
                throw new InvalidDataException($"No package index found for {source.Uri}.");
            return new ValidatedSource(new Uri(distUri + benchmarkIndexPath));
        }
        finally
        {
            Directory.Delete(temp, true);
        }
    }

    private static string? GetReleaseField(string release, string field)
    {
        var prefix = field + ":";
        foreach (var line in release.Split('\n'))
        {
            var normalized = line.TrimEnd('\r');
            if (normalized.StartsWith(prefix, StringComparison.Ordinal))
                return normalized[prefix.Length..].Trim();
        }
        return null;
    }

    private static bool SuiteMatches(string configuredSuite, string? releaseSuite, string? codename)
    {
        if (configuredSuite.Equals(releaseSuite, StringComparison.Ordinal) ||
            configuredSuite.Equals(codename, StringComparison.Ordinal))
            return true;
        return codename is not null &&
               configuredSuite.StartsWith(codename + "-", StringComparison.Ordinal);
    }

    private static void RenderIndexProgress(int completedIndexes, int totalIndexes)
    {
        var percent = completedIndexes * 100 / totalIndexes;
        var width = 20;
        var filled = percent * width / 100;
        var bar = new string('#', filled) + new string('-', width - filled);
        var message = $"正在更新索引 [{bar}] {percent,3}%";
        if (Console.IsOutputRedirected)
            Console.WriteLine(message);
        else
            Console.Write($"\r{message}\u001b[K");
        if (completedIndexes == totalIndexes)
            Console.WriteLine();
    }

    private static async Task<bool> UpdateIndexAsync(
        RepositorySource source,
        string? component,
        string architecture,
        IReadOnlyList<string> keyrings)
    {
        var distUri = source.IsFlat
            ? EnsureTrailingSlash(source.Uri)
            : EnsureTrailingSlash(source.Uri) + "dists/" + Uri.EscapeDataString(source.Suite) + "/";
        var temp = Path.Combine(Path.GetTempPath(), "dpm-" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(temp);
        try
        {
            var releasePath = Path.Combine(temp, "Release");
            var inReleasePath = Path.Combine(temp, "InRelease");
            if (await TryDownloadToFileAsync(new Uri(distUri + "InRelease"), inReleasePath))
                await VerifyInReleaseAsync(inReleasePath, releasePath, keyrings);
            else
            {
                await DownloadToFileAsync(new Uri(distUri + "Release"), releasePath);
                var signaturePath = Path.Combine(temp, "Release.gpg");
                await DownloadToFileAsync(new Uri(distUri + "Release.gpg"), signaturePath);
                await VerifyReleaseAsync(signaturePath, releasePath, keyrings);
            }

            var releaseText = await File.ReadAllTextAsync(releasePath);
            var checksums = ParseSha256(releaseText);
            string? relativePath = null;
            string? expectedHash = null;
            var indexPaths = source.IsFlat
                ? new[] { "Packages.xz", "Packages.gz", "Packages" }
                : new[]
                {
                    $"{component}/binary-{architecture}/Packages.xz",
                    $"{component}/binary-{architecture}/Packages.gz",
                    $"{component}/binary-{architecture}/Packages"
                };
            foreach (var candidate in indexPaths)
            {
                if (checksums.TryGetValue(candidate, out var hash))
                {
                    relativePath = candidate;
                    expectedHash = hash;
                    break;
                }
            }
            if (relativePath is null || expectedHash is null)
                throw new InvalidDataException(source.IsFlat
                    ? $"No signed flat package index found for {source.Uri}."
                    : $"No signed package index found for {component}/{architecture}.");

            var id = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(
                $"{source.Uri}|{source.Suite}|{component}|{architecture}"))).ToLowerInvariant()[..20];
            var destination = Path.Combine(IndexDirectory, id + ".Packages");
            var sourcePath = Path.ChangeExtension(destination, ".source");
            var metadataPath = Path.ChangeExtension(destination, ".meta");
            var metadata = new IndexCacheMetadata(
                source.Uri,
                source.Suite,
                component ?? "",
                architecture,
                relativePath,
                expectedHash);
            if (File.Exists(destination) && File.Exists(sourcePath) && File.Exists(metadataPath) &&
                File.ReadAllText(sourcePath).Trim() == source.Uri &&
                IsCachedIndexCurrent(metadataPath, metadata))
            {
                VerboseLog($"索引未变化，使用缓存: {source.Uri} {relativePath}");
                return false;
            }

            var compressedPath = Path.Combine(temp, "Packages.download");
            VerboseLog($"下载软件包索引: {source.Uri} {relativePath}");
            await DownloadToFileAsync(new Uri(distUri + relativePath), compressedPath);
            if (!await HasHashAsync(compressedPath, expectedHash))
                throw new InvalidDataException($"SHA256 mismatch for {source.Uri} {relativePath}.");
            VerboseLog($"索引 SHA256 验证成功: {relativePath} ({expectedHash})");

            var stagedIndex = destination + "." + Guid.NewGuid().ToString("N") + ".part";
            var stagedMetadata = metadataPath + "." + Guid.NewGuid().ToString("N") + ".part";
            try
            {
                if (relativePath.EndsWith(".xz", StringComparison.Ordinal))
                    await DecompressAsync("xz", ["-dc", compressedPath], stagedIndex);
                else if (relativePath.EndsWith(".gz", StringComparison.Ordinal))
                    await DecompressAsync("gzip", ["-dc", compressedPath], stagedIndex);
                else
                    File.Copy(compressedPath, stagedIndex, true);
                File.Move(stagedIndex, destination, true);
                await File.WriteAllTextAsync(stagedMetadata, JsonSerializer.Serialize(metadata));
                File.Move(stagedMetadata, metadataPath, true);
            }
            finally
            {
                if (File.Exists(stagedIndex)) File.Delete(stagedIndex);
                if (File.Exists(stagedMetadata)) File.Delete(stagedMetadata);
            }
            var stagedSource = sourcePath + "." + Guid.NewGuid().ToString("N") + ".part";
            try
            {
                await File.WriteAllTextAsync(stagedSource, source.Uri);
                File.Move(stagedSource, sourcePath, true);
            }
            finally
            {
                if (File.Exists(stagedSource)) File.Delete(stagedSource);
            }
            return true;
        }
        finally
        {
            Directory.Delete(temp, true);
        }
    }

    private static bool IsCachedIndexCurrent(string metadataPath, IndexCacheMetadata expected)
    {
        try
        {
            var cached = JsonSerializer.Deserialize<IndexCacheMetadata>(File.ReadAllText(metadataPath));
            return cached == expected;
        }
        catch (JsonException)
        {
            return false;
        }
    }

    private static async Task VerifyReleaseAsync(
        string signature,
        string release,
        IReadOnlyList<string> keyrings,
        CancellationToken cancellationToken = default)
    {
        var arguments = new List<string> { "--status-fd", "1" };
        foreach (var keyring in keyrings)
        {
            arguments.Add("--keyring");
            arguments.Add(keyring);
        }
        arguments.Add(signature);
        arguments.Add(release);
        var result = await RunProcessAsync("gpgv", arguments, cancellationToken);
        if (result.ExitCode != 0 || !result.Output.Contains("[GNUPG:] VALIDSIG ", StringComparison.Ordinal))
            throw new InvalidDataException($"Repository Release signature verification failed: {result.Error.Trim()}");
    }

    private static async Task VerifyInReleaseAsync(
        string inRelease,
        string release,
        IReadOnlyList<string> keyrings,
        CancellationToken cancellationToken = default)
    {
        var arguments = new List<string> { "--status-fd", "1", "--output", release };
        foreach (var keyring in keyrings)
        {
            arguments.Add("--keyring");
            arguments.Add(keyring);
        }
        arguments.Add(inRelease);
        var result = await RunProcessAsync("gpgv", arguments, cancellationToken);
        if (result.ExitCode != 0 || !result.Output.Contains("[GNUPG:] VALIDSIG ", StringComparison.Ordinal))
            throw new InvalidDataException($"Repository InRelease signature verification failed: {result.Error.Trim()}");
    }

    private static Dictionary<string, string> ParseSha256(string release)
    {
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        var lines = release.Split('\n');
        var inSection = false;
        foreach (var raw in lines)
        {
            var line = raw.TrimEnd('\r');
            if (line == "SHA256:") { inSection = true; continue; }
            if (inSection && line.Length > 0 && !char.IsWhiteSpace(line[0])) break;
            if (!inSection || string.IsNullOrWhiteSpace(line)) continue;
            var fields = line.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (fields.Length == 3 && fields[0].Length == 64)
                result[fields[2]] = fields[0].ToLowerInvariant();
        }
        return result;
    }

    private static async Task InstallAsync(
        IReadOnlyList<string> packageArguments,
        bool fixBroken = false)
    {
        var requestedRoots = new List<PackageRecord>(packageArguments.Count);
        foreach (var packageArgument in packageArguments)
        {
            var localPackage = await LoadLocalPackageAsync(packageArgument);
            if (localPackage is not null)
            {
                requestedRoots.Add(localPackage);
                continue;
            }

            var matches = SelectCandidates(packageArgument);
            if (matches.Count == 0)
                throw new InvalidOperationException(
                    $"Package '{packageArgument}' was not found in the package indexes.");
            requestedRoots.AddRange(matches);
        }

        var conflictingRoots = requestedRoots
            .GroupBy(root => root.Name, StringComparer.Ordinal)
            .FirstOrDefault(group => group.Select(root => root.Version).Distinct(StringComparer.Ordinal).Skip(1).Any());
        if (conflictingRoots is not null)
            throw new InvalidOperationException(
                $"Multiple requested versions of package '{conflictingRoots.Key}' cannot be installed in one transaction.");
        requestedRoots = requestedRoots.DistinctBy(root => root.Name, StringComparer.Ordinal).ToList();

        var installed = await GetInstalledAsync();
        var repairRoots = fixBroken ? FindBrokenDependencyRoots(installed) : [];
        var pendingConfiguration = fixBroken ? await GetPendingConfigurationAsync() : "";
        var roots = requestedRoots.Concat(repairRoots)
            .GroupBy(root => root.Name, StringComparer.Ordinal)
            .Select(group =>
            {
                if (group.Select(root => root.Version).Distinct(StringComparer.Ordinal).Skip(1).Any())
                    throw new InvalidOperationException(
                        $"Conflicting versions of package '{group.Key}' prevent automatic repair.");
                return group.First();
            })
            .ToList();

        if (roots.Count == 0 && string.IsNullOrWhiteSpace(pendingConfiguration))
        {
            Console.WriteLine(fixBroken ? "没有发现需要修复的软件包。" : "没有需要安装的软件包。");
            return;
        }

        var plan = ResolveDependenciesForOperation(roots, installed);
        AuditPackageConflicts(plan, installed);
        var orderedPlan = OrderPackagesForInstall(plan, installed);
        var changes = CreatePackageChanges(plan, installed);
        if (!string.IsNullOrWhiteSpace(pendingConfiguration))
            Console.WriteLine("dpkg 检测到尚未配置的软件包；安装依赖后将尝试配置待处理的软件包。");
        if (!ConfirmPackageChanges("安装", changes))
            return;

        if (orderedPlan.Count > 0)
        {
            var files = await DownloadPackagesAsync(orderedPlan);
            await InstallPackagesAsync(files, orderedPlan, "安装");
        }
        if (!string.IsNullOrWhiteSpace(pendingConfiguration))
            await ConfigurePendingPackagesAsync();

        var autoInstalled = ReadDpmAutoInstalled();
        autoInstalled.RemoveWhere(name =>
            requestedRoots.Any(root => PackageNameMatches(name, root.Name)));
        AddNewAutomaticDependencies(
            autoInstalled, plan, installed, requestedRoots.Select(root => root.Name));
        WriteDpmAutoInstalled(autoInstalled);
    }

    private static List<PackageRecord> FindBrokenDependencyRoots(
        IReadOnlyDictionary<string, InstalledPackage> installed)
    {
        var packages = LoadPackages();
        var installedIndex = BuildInstalledDependencyIndex(installed);
        var roots = new Dictionary<string, PackageRecord>(StringComparer.Ordinal);
        var unresolved = new List<string>();

        foreach (var entry in installed)
        foreach (var dependency in ParseDependencyGroups(entry.Value.PreDepends)
                     .Concat(ParseDependencyGroups(entry.Value.Depends)))
        {
            if (dependency.Any(alternative =>
                    GetInstalledCandidates(installedIndex, alternative).Any(candidate =>
                        InstalledPackageSatisfies(candidate.Value, candidate.Key, alternative))))
                continue;

            var candidate = SelectDependencyCandidate(packages, dependency);
            if (candidate is null)
            {
                var expression = string.Join(" | ", dependency.Select(FormatDependency));
                unresolved.Add($"{entry.Key}: {expression}");
                continue;
            }

            if (roots.TryGetValue(candidate.Name, out var existing) &&
                !string.Equals(existing.Version, candidate.Version, StringComparison.Ordinal))
                throw new InvalidOperationException(
                    $"Conflicting versions of {candidate.Name} are needed to repair installed dependencies.");
            roots[candidate.Name] = candidate;
        }

        if (unresolved.Count > 0)
        {
            var details = string.Join(
                Environment.NewLine,
                unresolved.Take(20).Select(dependency => $"  {dependency}"));
            if (unresolved.Count > 20)
                details += $"{Environment.NewLine}  ... 还有 {unresolved.Count - 20} 项";
            throw new InvalidOperationException(
                $"已配置的软件源无法满足以下依赖：{Environment.NewLine}{details}");
        }

        return roots.Values.ToList();
    }

    private static PackageRecord? SelectDependencyCandidate(
        IReadOnlyList<PackageRecord> packages,
        IReadOnlyList<DependencyAlternative> dependency)
    {
        foreach (var alternative in dependency)
        {
            var candidate = packages
                .Where(package => PackageSatisfies(package, alternative))
                .Aggregate<PackageRecord, PackageRecord?>(
                    null,
                    (best, current) =>
                        best is null || CompareVersions(current.Version, best.Version) > 0
                            ? current
                            : best);
            if (candidate is not null)
                return candidate;
        }

        return null;
    }

    private static async Task<string> GetPendingConfigurationAsync()
    {
        var result = await RunProcessAsync("dpkg", ["--audit"]);
        if (result.ExitCode != 0)
            throw new InvalidOperationException($"Could not audit dpkg state: {result.Error.Trim()}");
        var dpmPending = ReadDpmPackages()
            .Where(package => package.Status is "half-installed" or "unpacked" or "half-configured")
            .Select(package => $"{package.Name} {package.Version} ({package.Status})");
        return string.Join(Environment.NewLine,
            new[]
                {
                    result.Output.Trim(),
                    string.Join(Environment.NewLine, dpmPending),
                    ReadDpmTriggerState().Pending.Count == 0 ? "" : "dpm triggers pending"
                }
                .Where(text => !string.IsNullOrWhiteSpace(text)));
    }

    private static async Task ConfigurePendingPackagesAsync()
    {
        var result = await RunProcessAsync("dpkg", ["--audit"]);
        if (result.ExitCode != 0)
            throw new InvalidOperationException($"Could not audit dpkg state: {result.Error.Trim()}");
        if (!string.IsNullOrWhiteSpace(result.Output))
            await RunDpkgAsync(["--configure", "--pending"]);
        await ConfigurePendingDpmPackagesAsync();
    }

    private static async Task<PackageRecord?> LoadLocalPackageAsync(string packageArgument)
    {
        if (HasWildcard(packageArgument))
            return null;

        var isPath = File.Exists(packageArgument) ||
                     Path.IsPathRooted(packageArgument) ||
                     packageArgument.EndsWith(".deb", StringComparison.OrdinalIgnoreCase) ||
                     packageArgument.Contains(Path.DirectorySeparatorChar) ||
                     packageArgument.Contains(Path.AltDirectorySeparatorChar);
        if (!isPath)
            return null;

        var path = Path.GetFullPath(packageArgument);
        if (!File.Exists(path))
            throw new FileNotFoundException($"Local package file was not found: {packageArgument}");

        var fields = await ReadDebControlFieldsAsync(path);
        if (!fields.TryGetValue("Package", out var name) ||
            !fields.TryGetValue("Version", out var version) ||
            !fields.TryGetValue("Architecture", out var packageArchitecture))
            throw new InvalidDataException(
                $"Local package '{packageArgument}' is missing Package, Version, or Architecture metadata.");
        EnsureValidPackageName(name);

        var systemArchitecture = await GetArchitectureAsync();
        if (packageArchitecture != "all" && packageArchitecture != systemArchitecture)
            throw new InvalidDataException(
                $"Local package '{packageArgument}' is for {packageArchitecture}, but this system is {systemArchitecture}.");

        fields.TryGetValue("Description", out var description);
        fields.TryGetValue("Pre-Depends", out var preDepends);
        fields.TryGetValue("Depends", out var depends);
        fields.TryGetValue("Provides", out var provides);
        fields.TryGetValue("Recommends", out var recommends);
        fields.TryGetValue("Conflicts", out var conflicts);
        fields.TryGetValue("Breaks", out var breaks);
        fields.TryGetValue("Section", out var section);
        fields.TryGetValue("Tag", out var tags);
        var isMetaPackage = string.Equals(section, "metapackages", StringComparison.OrdinalIgnoreCase) ||
                            (tags ?? "").Split([',', ' ', '\t', '\r', '\n'],
                                StringSplitOptions.RemoveEmptyEntries)
                            .Contains("role::metapackage", StringComparer.OrdinalIgnoreCase);

        return new PackageRecord(name, version, Path.GetFileName(path), "", description ?? "",
            "", preDepends ?? "", depends ?? "", provides ?? "", recommends ?? "",
            conflicts ?? "", breaks ?? "", isMetaPackage, new FileInfo(path).Length, path);
    }

    private static async Task ReinstallAsync(string packageName)
    {
        var installed = await GetInstalledAsync();
        var matches = installed
            .Where(entry => MatchesPackageName(entry.Key, packageName))
            .Take(HasWildcard(packageName) ? int.MaxValue : 1)
            .ToList();
        if (matches.Count == 0)
            throw new InvalidOperationException($"Package '{packageName}' is not installed.");

        var available = LoadPackages();
        var roots = new List<PackageRecord>();
        foreach (var current in matches)
        {
            var root = available.FirstOrDefault(package =>
                PackageNameMatches(package.Name, current.Key) &&
                package.Version == current.Value.Version);
            if (root is null)
                throw new InvalidOperationException(
                    $"Package '{current.Key}' version {current.Value.Version} is not available in the configured repositories.");
            roots.Add(root);
        }

        var plan = ResolveDependenciesForOperation(roots, installed);
        AuditPackageConflicts(plan, installed);
        var orderedPlan = OrderPackagesForInstall(plan, installed);
        var changes = CreatePackageChanges(plan, installed);
        if (!ConfirmPackageChanges("重新安装", changes))
            return;

        var files = await DownloadPackagesAsync(orderedPlan);
        await InstallPackagesAsync(files, orderedPlan, "重新安装");
        var autoInstalled = ReadDpmAutoInstalled();
        AddNewAutomaticDependencies(autoInstalled, plan, installed, roots.Select(root => root.Name));
        WriteDpmAutoInstalled(autoInstalled);
    }

    private static async Task RemoveAsync(
        IReadOnlyList<string> packageNames,
        bool purge,
        bool noAutoRemove,
        bool force)
    {
        var installed = await GetInstalledAsync();
        var dpmStates = ReadDpmPackages();
        var systemConfigFiles = purge ? await GetSystemConfigFilesAsync() : [];
        var removalSet = new HashSet<string>(StringComparer.Ordinal);
        foreach (var packageName in packageNames)
        {
            var matches = installed
                .Where(entry => MatchesPackageName(entry.Key, packageName))
                .Select(entry => entry.Key)
                .Take(HasWildcard(packageName) ? int.MaxValue : 1)
                .ToList();
            if (matches.Count == 0 && purge)
            {
                matches = dpmStates
                    .Where(package => package.Status == "config-files" &&
                                      MatchesPackageName(package.Name, packageName))
                    .Select(package => package.Name)
                    .Take(HasWildcard(packageName) ? int.MaxValue : 1)
                    .ToList();
                matches.AddRange(systemConfigFiles
                    .Where(name => MatchesPackageName(name, packageName) &&
                                   !matches.Contains(name, StringComparer.Ordinal))
                    .Take(HasWildcard(packageName) ? int.MaxValue : 1));
            }
            if (matches.Count == 0)
                matches = dpmStates
                    .Where(package => (package.Status is "half-installed" or "unpacked" or "half-configured") &&
                                      MatchesPackageName(package.Name, packageName))
                    .Select(package => package.Name)
                    .Take(HasWildcard(packageName) ? int.MaxValue : 1)
                    .ToList();
            if (matches.Count == 0)
                throw new InvalidOperationException($"Installed package '{packageName}' was not found.");
            removalSet.UnionWith(matches);
        }

        var noPurgePackages = ReadNoPurgePackages();
        var protectedPackages = removalSet
            .Where(name => IsNoPurgePackage(name, noPurgePackages))
            .Order(StringComparer.Ordinal)
            .ToList();
        if (protectedPackages.Count > 0 && !force)
        {
            PrintRemovalPackageNames(removalSet, purge);
            Console.Error.WriteLine("警告：不允许这么做，该软件包已被列入禁止卸载名单。");
            throw new InvalidOperationException("卸载操作已被禁止。");
        }

        var autoInstalled = ReadAutoInstalledPackages();
        var orphans = noAutoRemove
            ? []
            : FindOrphanPackages(installed, autoInstalled, removalSet, noPurgePackages);
        removalSet.UnionWith(orphans);
        var dependents = FindBlockingDependents(installed, removalSet);
        if (protectedPackages.Count > 0)
        {
            PrintRemovalPackageNames(removalSet, purge);
            Console.Error.WriteLine("警告：该软件包已被列入禁止卸载名单，但是如你所愿，该软件包将会卸载。");
            if (!ConfirmForceRemoval())
                return;
        }
        if (dependents.Count > 0)
        {
            var details = string.Join(
                Environment.NewLine,
                dependents.Take(20).Select(dependent => $"  {dependent}"));
            var remaining = dependents.Count - 20;
            if (remaining > 0)
                details += $"{Environment.NewLine}  ... 还有 {remaining} 个软件包";
            throw new InvalidOperationException(
                $"无法移除请求的软件包：仍有未计划移除的软件包依赖它们：{Environment.NewLine}{details}");
        }

        var changes = removalSet
            .Select(name =>
            {
                var currentVersion = installed.TryGetValue(name, out var current)
                    ? current.Version
                    : dpmStates.FirstOrDefault(package => package.Name == name)?.Version;
                return new PackageChange(
                    name,
                    currentVersion,
                    null,
                    packageNames.Any(packageName => MatchesPackageName(name, packageName))
                        ? null
                        : "自动安装的孤儿依赖");
            })
            .OrderBy(change => change.Name, StringComparer.Ordinal)
            .ToList();
        var action = purge ? "彻底清除" : "卸载";
        if (protectedPackages.Count == 0 && !ConfirmPackageChanges(action, changes))
        {
            return;
        }

        var systemInstalled = await GetSystemInstalledAsync();
        var removalOrder = OrderPackagesForRemoval(installed, removalSet);
        var progress = new PackageOperationProgress(
            removalOrder,
            purge ? "清除" : "卸载");
        progress.Start();
        try
        {
            for (var index = 0; index < removalOrder.Count;)
            {
                var systemManaged = systemInstalled.Keys.Any(name =>
                                         PackageNameMatches(name, removalOrder[index])) ||
                                     systemConfigFiles.Any(name =>
                                         PackageNameMatches(name, removalOrder[index]));
                var groupStart = index++;
                while (index < removalOrder.Count)
                {
                    var nextSystemManaged = systemInstalled.Keys.Any(name =>
                                                PackageNameMatches(name, removalOrder[index])) ||
                                            systemConfigFiles.Any(name =>
                                                PackageNameMatches(name, removalOrder[index]));
                    if (nextSystemManaged != systemManaged)
                        break;
                    index++;
                }
                var group = removalOrder.Skip(groupStart).Take(index - groupStart).ToArray();
                if (!systemManaged)
                {
                    await RemoveDpmPackagesAsync(
                        group,
                        purge,
                        progress.SetCurrentPackage,
                        progress.SetStage,
                        progress.CompletePackage);
                    continue;
                }

                var dpkgAction = purge ? "--purge" : "--remove";
                await RunDpkgAsync(
                    [dpkgAction, "--", .. group],
                    group.Length,
                    true,
                    group.ToHashSet(StringComparer.Ordinal),
                    progress.CompletePackage,
                    progress.SetCurrentPackage);
                foreach (var packageName in group)
                    progress.CompletePackage(packageName);
            }
            progress.Complete();
        }
        finally
        {
            progress.End();
        }
        var dpmAutoInstalled = ReadDpmAutoInstalled();
        dpmAutoInstalled.ExceptWith(removalSet);
        WriteDpmAutoInstalled(dpmAutoInstalled);
    }

    private static async Task SetHeldPackagesAsync(IReadOnlyList<string> packagePatterns, bool hold)
    {
        var installed = await GetInstalledAsync();
        var heldPackages = ReadHeldPackages();
        var matchedPackages = new HashSet<string>(StringComparer.Ordinal);
        foreach (var pattern in packagePatterns)
        {
            var matches = installed.Keys
                .Where(packageName => MatchesPackageName(packageName, pattern))
                .ToList();
            if (matches.Count == 0)
                throw new InvalidOperationException($"Installed package pattern '{pattern}' matched no packages.");
            matchedPackages.UnionWith(matches);
        }

        foreach (var packageName in matchedPackages.Order(StringComparer.Ordinal))
        {
            var changed = hold ? heldPackages.Add(packageName) : heldPackages.Remove(packageName);
            Console.WriteLine(changed
                ? $"软件包 {packageName} 已{(hold ? "锁定" : "解除锁定")}。"
                : $"软件包 {packageName} 已经{(hold ? "锁定" : "解除锁定")}。");
        }
        WriteHeldPackages(heldPackages);
    }

    private static async Task UpgradeAsync(string? packageName)
    {
        var installed = await GetInstalledAsync();
        var heldPackages = ReadHeldPackages();
        if (packageName is not null && HasWildcard(packageName) &&
            !LoadPackages().Any(package => MatchesPackageName(package.Name, packageName)))
            throw new InvalidOperationException($"Package pattern '{packageName}' matched no packages in the package indexes.");
        var availableCandidates = LoadPackages()
            .Where(p => packageName is null || MatchesPackageName(p.Name, packageName))
            .GroupBy(p => p.Name, StringComparer.Ordinal)
            .Select(group => SelectNewest(group)!)
            .Select(p => new
            {
                Candidate = p,
                Installed = installed.FirstOrDefault(entry => PackageNameMatches(entry.Key, p.Name))
            })
            .Where(item => item.Installed.Key is not null &&
                           IsVersionGreater(item.Candidate.Version, item.Installed.Value.Version))
            .ToList();
        var heldCandidates = availableCandidates
            .Where(item => IsPackageHeld(item.Candidate.Name, heldPackages))
            .ToList();
        var candidates = availableCandidates
            .Where(item => !IsPackageHeld(item.Candidate.Name, heldPackages))
            .ToList();

        if (candidates.Count == 0)
        {
            if (heldCandidates.Count > 0)
                Console.WriteLine($"有 {heldCandidates.Count} 个可升级软件包因 hold 锁定而跳过。");
            else
                Console.WriteLine("没有可升级的软件包。");
            return;
        }
        if (heldCandidates.Count > 0)
            Console.WriteLine($"有 {heldCandidates.Count} 个可升级软件包因 hold 锁定而跳过。");

        var upgradeCandidates = candidates
            .Select(item => item.Candidate)
            .OrderBy(package => package.Name, StringComparer.Ordinal)
            .ToArray();
        var heldBack = new List<(PackageRecord Package, string Reason)>();
        Dictionary<string, PackageRecord> plan;
        try
        {
            plan = ResolveDependencies(upgradeCandidates, installed);
            AuditPackageConflicts(plan, installed);
        }
        catch (InvalidOperationException)
        {
            var compatibleCandidates = new List<PackageRecord>();
            AddCompatibleUpgradeBatch(upgradeCandidates);
            if (compatibleCandidates.Count == 0)
            {
                Console.WriteLine("升级候选存在依赖冲突，没有可安全升级的软件包。");
                PrintHeldBackUpgrades(heldBack);
                return;
            }

            plan = ResolveDependenciesForOperation(compatibleCandidates, installed);
            AuditPackageConflicts(plan, installed);
            PrintHeldBackUpgrades(heldBack);

            void AddCompatibleUpgradeBatch(PackageRecord[] batch)
            {
                try
                {
                    ResolveDependencies(compatibleCandidates.Concat(batch).ToList(), installed);
                    compatibleCandidates.AddRange(batch);
                }
                catch (InvalidOperationException ex)
                {
                    if (batch.Length == 1)
                    {
                        heldBack.Add((batch[0], ex.Message));
                        return;
                    }

                    var midpoint = batch.Length / 2;
                    AddCompatibleUpgradeBatch(batch[..midpoint]);
                    AddCompatibleUpgradeBatch(batch[midpoint..]);
                }
            }
        }

        var orderedPlan = OrderPackagesForInstall(plan, installed);
        var changes = CreatePackageChanges(plan, installed);
        if (!ConfirmPackageChanges("升级", changes))
            return;

        var files = await DownloadPackagesAsync(orderedPlan);
        await InstallPackagesAsync(files, orderedPlan, "升级");
        var autoInstalled = ReadDpmAutoInstalled();
        AddNewAutomaticDependencies(autoInstalled, plan, installed, candidates.Select(item => item.Candidate.Name));
        WriteDpmAutoInstalled(autoInstalled);
    }

    private static void PrintHeldBackUpgrades(
        IReadOnlyList<(PackageRecord Package, string Reason)> heldBack)
    {
        if (heldBack.Count == 0)
            return;

        Console.WriteLine($"因依赖冲突暂缓升级 {heldBack.Count} 个软件包：");
        foreach (var (package, reason) in heldBack.Take(20))
            Console.WriteLine($"  {package.Name} {package.Version}: {reason}");
        if (heldBack.Count > 20)
            Console.WriteLine($"  ……另有 {heldBack.Count - 20} 个软件包");
    }

    private static async Task UpgradeDpmAsync()
    {
        var installed = await GetInstalledAsync();
        if (!installed.TryGetValue("dpm", out var current))
            throw new InvalidOperationException("The dpm package is not registered as installed.");
        if (IsPackageHeld("dpm", ReadHeldPackages()))
        {
            Console.WriteLine("软件包 dpm 已锁定；跳过升级。");
            return;
        }

        VerboseLog($"查询最新 dpm Release: {LatestReleaseApi}");
        using var releaseResponse = await Http.GetAsync(LatestReleaseApi);
        VerboseLog($"GitHub API 响应: {(int)releaseResponse.StatusCode} {releaseResponse.ReasonPhrase}");
        if (!releaseResponse.IsSuccessStatusCode)
            throw new HttpRequestException(
                $"Could not query the latest dpm release: HTTP {(int)releaseResponse.StatusCode} {releaseResponse.ReasonPhrase}.");
        await using var releaseStream = await releaseResponse.Content.ReadAsStreamAsync();
        using var release = await JsonDocument.ParseAsync(releaseStream);

        var releaseRoot = release.RootElement;
        if (!releaseRoot.TryGetProperty("tag_name", out var tagElement) ||
            tagElement.ValueKind != JsonValueKind.String)
            throw new InvalidDataException("The latest GitHub release has no tag name.");
        var tag = tagElement.GetString()!;
        if (!tag.StartsWith('v') || tag.Length == 1)
            throw new InvalidDataException($"Invalid dpm release tag '{tag}'.");
        var targetVersion = tag[1..];
        var versionComparison = CompareVersions(targetVersion, current.Version);
        if (versionComparison == 0)
        {
            Console.WriteLine($"dpm 已是最新版本（{current.Version}）。");
            return;
        }

        var architecture = await GetArchitectureAsync();
        var assetName = $"dpm_{targetVersion}_{architecture}.deb";
        if (!releaseRoot.TryGetProperty("assets", out var assets) ||
            assets.ValueKind != JsonValueKind.Array)
            throw new InvalidDataException("The latest GitHub release has no package assets.");

        JsonElement selectedAsset = default;
        foreach (var asset in assets.EnumerateArray())
        {
            if (asset.TryGetProperty("name", out var nameElement) &&
                nameElement.ValueKind == JsonValueKind.String &&
                nameElement.GetString() == assetName)
            {
                selectedAsset = asset;
                break;
            }
        }

        if (selectedAsset.ValueKind == JsonValueKind.Undefined)
            throw new InvalidDataException(
                $"The latest dpm release does not provide a package for {architecture} ({assetName}).");
        if (!selectedAsset.TryGetProperty("browser_download_url", out var urlElement) ||
            urlElement.ValueKind != JsonValueKind.String ||
            !Uri.TryCreate(urlElement.GetString(), UriKind.Absolute, out var downloadUri) ||
            downloadUri.Scheme != Uri.UriSchemeHttps ||
            downloadUri.Host != "github.com" ||
            !downloadUri.AbsolutePath.StartsWith(
                $"/{GitHubRepository}/releases/download/", StringComparison.Ordinal))
            throw new InvalidDataException("The latest dpm release contains an unexpected package URL.");
        if (!selectedAsset.TryGetProperty("digest", out var digestElement) ||
            digestElement.ValueKind != JsonValueKind.String ||
            !digestElement.GetString()!.StartsWith("sha256:", StringComparison.Ordinal))
            throw new InvalidDataException("The latest dpm package does not provide a SHA256 digest.");

        var expectedHash = digestElement.GetString()!["sha256:".Length..];
        if (expectedHash.Length != 64 || expectedHash.Any(character => !Uri.IsHexDigit(character)))
            throw new InvalidDataException("The latest dpm package has an invalid SHA256 digest.");

        var publisher = releaseRoot.TryGetProperty("author", out var authorElement) &&
                        authorElement.ValueKind == JsonValueKind.Object &&
                        authorElement.TryGetProperty("login", out var loginElement) &&
                        loginElement.ValueKind == JsonValueKind.String
            ? loginElement.GetString()
            : null;
        var releaseNotes = releaseRoot.TryGetProperty("body", out var bodyElement) &&
                           bodyElement.ValueKind == JsonValueKind.String
            ? bodyElement.GetString()?.Trim()
            : null;
        Console.WriteLine($"GitHub Release: dpm {targetVersion} ({architecture})");
        Console.WriteLine($"本地版本: {current.Version}");
        Console.WriteLine($"维护者: {publisher ?? "未知"}");
        Console.WriteLine("更新日志:");
        Console.WriteLine(string.IsNullOrWhiteSpace(releaseNotes) ? "（无）" : releaseNotes);
        if (versionComparison < 0)
            Console.WriteLine("注意：本地版本高于 GitHub Release，将按 GitHub Release 版本回退。");
        var changes = new[]
        {
            new PackageChange("dpm", current.Version, targetVersion)
        };
        if (!ConfirmPackageChanges("升级", changes))
            return;

        var currentLocale = new[]
            {
                Environment.GetEnvironmentVariable("LC_ALL"),
                Environment.GetEnvironmentVariable("LC_MESSAGES"),
                Environment.GetEnvironmentVariable("LANG")
            }
            .FirstOrDefault(locale => !string.IsNullOrWhiteSpace(locale));
        if (IsChineseUtf8Locale(currentLocale))
            downloadUri = new Uri(GitHubProxyPrefix + downloadUri.AbsoluteUri);

        var temporaryPackage = Path.Combine(
            PackageDirectory, $"dpm-upgrade-{Guid.NewGuid():N}.deb");
        try
        {
            Console.WriteLine($"正在下载 dpm {targetVersion} ({architecture})…");
            await DownloadToFileAsync(downloadUri, temporaryPackage);
            if (!await HasHashAsync(temporaryPackage, expectedHash))
                throw new InvalidDataException("Downloaded dpm package SHA256 does not match the GitHub release digest.");

            var fields = await ReadDebControlFieldsAsync(temporaryPackage);
            if (!fields.TryGetValue("Package", out var packageName) ||
                packageName != "dpm" ||
                !fields.TryGetValue("Version", out var packageVersion) ||
                packageVersion != targetVersion ||
                !fields.TryGetValue("Architecture", out var packageArchitecture) ||
                packageArchitecture != architecture)
                throw new InvalidDataException(
                    "Downloaded package metadata does not match the requested dpm release and system architecture.");

            var systemInstalled = await GetSystemInstalledAsync();
            if (systemInstalled.Keys.Any(name => PackageNameMatches(name, "dpm")))
            {
                var dpkgArguments = new List<string>();
                if (versionComparison < 0)
                    dpkgArguments.Add("--force-downgrade");
                dpkgArguments.Add("--install");
                dpkgArguments.Add(temporaryPackage);
                await RunDpkgAsync(
                    dpkgArguments,
                    1,
                    true,
                    new HashSet<string>(["dpm"], StringComparer.Ordinal));
            }
            else
            {
                var package = new PackageRecord(
                    "dpm", targetVersion, Path.GetFileName(temporaryPackage), "", "",
                    "", "", "", "", "", "", "", false, new FileInfo(temporaryPackage).Length);
                await InstallDpmPackageAsync(temporaryPackage, package);
                await ProcessDpmTriggersAsync();
            }
            Console.WriteLine($"dpm 已升级到 {targetVersion}。");
        }
        finally
        {
            if (File.Exists(temporaryPackage))
                File.Delete(temporaryPackage);
        }
    }

    private static bool IsChineseUtf8Locale(string? locale)
    {
        if (string.IsNullOrWhiteSpace(locale))
            return false;
        var normalized = locale.Split('@', 2)[0];
        return normalized.Equals("zh_CN.UTF-8", StringComparison.OrdinalIgnoreCase) ||
               normalized.Equals("zh_CN.utf8", StringComparison.OrdinalIgnoreCase);
    }

    private static void AddNewAutomaticDependencies(
        HashSet<string> autoInstalled,
        IReadOnlyDictionary<string, PackageRecord> plan,
        IReadOnlyDictionary<string, InstalledPackage> installed,
        IEnumerable<string> requestedPackages)
    {
        var requested = requestedPackages.ToHashSet(StringComparer.Ordinal);
        foreach (var package in plan.Values)
        {
            var wasInstalled = installed.Keys.Any(name => PackageNameMatches(name, package.Name));
            if (!wasInstalled && !requested.Contains(package.Name))
                autoInstalled.Add(package.Name);
        }
    }

    private static async Task InstallPackagesAsync(
        IReadOnlyList<string> files,
        IReadOnlyList<PackageRecord> packages,
        string action)
    {
        if (files.Count != packages.Count)
            throw new InvalidOperationException("The downloaded package list does not match the installation plan.");

        if (packages.Count == 0)
            return;

        var progress = new PackageOperationProgress(
            packages.Select(package => package.Name).ToArray(),
            action);
        progress.Start();
        var dpmInstallCount = 0;
        try
        {
            var systemManagedPackages = await GetSystemManagedPackageNamesAsync();
            var index = 0;
            while (index < packages.Count)
            {
                var systemManaged = systemManagedPackages.Any(name =>
                    PackageNameMatches(name, packages[index].Name));
                var groupStart = index++;
                while (index < packages.Count)
                {
                    var nextSystemManaged = systemManagedPackages.Any(name =>
                        PackageNameMatches(name, packages[index].Name));
                    if (nextSystemManaged != systemManaged)
                        break;
                    index++;
                }
                var groupFiles = files.Skip(groupStart).Take(index - groupStart).ToArray();
                var groupPackages = packages.Skip(groupStart).Take(index - groupStart).ToArray();
                if (systemManaged)
                    await InstallSystemPackagesAsync(
                        groupFiles,
                        groupPackages,
                        progress.CompletePackage,
                        progress.SetCurrentPackage);
                else
                {
                    for (var item = 0; item < groupPackages.Length; item++)
                    {
                        progress.SetCurrentPackage(groupPackages[item].Name);
                        await InstallDpmPackageAsync(groupFiles[item], groupPackages[item]);
                        dpmInstallCount++;
                        progress.CompletePackage(groupPackages[item].Name);
                    }
                }
            }

            if (dpmInstallCount > 0)
            {
                progress.SetStage("处理触发器");
                await ProcessDpmTriggersAsync();
            }
            progress.Complete();
        }
        finally
        {
            progress.End();
        }
    }

    private static async Task InstallSystemPackagesAsync(
        IReadOnlyList<string> files,
        IReadOnlyList<PackageRecord> packages,
        Action<string> onPackageCompleted,
        Action<string> onPackageStarted)
    {
        for (var index = 0; index < packages.Count; index++)
            await ValidateSystemPackageFilesAsync(files[index], packages[index]);

        try
        {
            await RunDpkgAsync(
                ["--auto-deconfigure", "--install", .. files],
                files.Count,
                true,
                packages.Select(package => package.Name).ToHashSet(StringComparer.Ordinal),
                onPackageCompleted,
                onPackageStarted);
        }
        catch (InvalidOperationException installError)
        {
            Console.Error.WriteLine("警告: dpkg 安装未完全成功，正在重试配置待配置的软件包。");
            try
            {
                await RunDpkgAsync(
                    ["--configure", "--pending"],
                    packages.Count,
                    true,
                    packages.Select(package => package.Name).ToHashSet(StringComparer.Ordinal),
                    onPackageCompleted,
                    onPackageStarted);
            }
            catch (InvalidOperationException configureError)
            {
                throw new InvalidOperationException(
                    $"{installError.Message} 自动重试配置也失败: {configureError.Message}",
                    installError);
            }

            var installed = await GetSystemInstalledAsync();
            var incomplete = packages
                .Where(package =>
                {
                    var current = installed.FirstOrDefault(entry =>
                        PackageNameMatches(entry.Key, package.Name));
                    return current.Key is null ||
                           !string.Equals(current.Value.Version, package.Version, StringComparison.Ordinal);
                })
                .Select(package => $"{package.Name} {package.Version}")
                .ToList();
            if (incomplete.Count > 0)
                throw new InvalidOperationException(
                    $"{installError.Message} 重试配置后仍未安装或版本不匹配: {string.Join(", ", incomplete)}");

            Console.Error.WriteLine("警告: 重试配置成功，已确认 dpkg 管理的软件包均已安装。");
        }
        SystemPackageFiles = null;
    }

    private static async Task InstallDpmPackageAsync(string packageFile, PackageRecord expected)
    {
        Directory.CreateDirectory(DpmStateDirectory);
        Directory.CreateDirectory(DpmPackageDirectory);
        var workDirectory = Path.Combine(DpmStateDirectory, "tmp", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(workDirectory);
        try
        {
            var (controlArchive, dataArchive) = ExtractDebMembers(packageFile, workDirectory);

            var controlTar = await DecompressArchiveAsync(controlArchive, workDirectory);
            var dataTar = await DecompressArchiveAsync(dataArchive, workDirectory);
            var controlDirectory = Path.Combine(workDirectory, "control");
            var dataDirectory = Path.Combine(workDirectory, "data");
            Directory.CreateDirectory(controlDirectory);
            await ExtractTarToDirectoryAsync(controlTar, controlDirectory);

            var controlText = ReadControlFile(controlDirectory, "control")
                              ?? throw new InvalidDataException($"Package '{expected.Name}' has no control file.");
            var control = ParseParagraphs(controlText).FirstOrDefault()
                          ?? throw new InvalidDataException($"Package '{expected.Name}' has empty control metadata.");
            if (!control.TryGetValue("Package", out var packageName) ||
                !control.TryGetValue("Version", out var version) ||
                !control.TryGetValue("Architecture", out var architecture) ||
                packageName != expected.Name || version != expected.Version)
                throw new InvalidDataException(
                    $"Downloaded package metadata does not match {expected.Name} {expected.Version}.");
            EnsureValidPackageName(packageName);
            var systemArchitecture = await GetArchitectureAsync();
            if (architecture != "all" && architecture != systemArchitecture)
                throw new InvalidDataException(
                    $"Package '{packageName}' is for {architecture}, but this system is {systemArchitecture}.");

            var (paths, directories) = await ExtractTarToDirectoryAsync(dataTar, dataDirectory);

            var states = ReadDpmPackages();
            var previous = states.FirstOrDefault(package => package.Name == packageName);
            var previousVersion = previous?.Version;
            var conffiles = ReadConffiles(controlDirectory);
            if (conffiles.Any(path => !paths.Contains(path, StringComparer.Ordinal)))
                throw new InvalidDataException(
                    $"Package '{packageName}' lists a conffile that is absent from its data archive.");
            var scripts = ReadMaintainerScripts(controlDirectory);
            var triggerDeclarations = ReadTriggerDeclarations(controlDirectory);
            var newState = new DpmPackageState(
                packageName,
                version,
                architecture,
                "unpacked",
                control.GetValueOrDefault("Provides", ""),
                control.GetValueOrDefault("Pre-Depends", ""),
                control.GetValueOrDefault("Depends", ""),
                control.GetValueOrDefault("Recommends", ""),
                paths,
                directories,
                conffiles,
                new Dictionary<string, string>(StringComparer.Ordinal),
                new Dictionary<string, string>(StringComparer.Ordinal),
                scripts,
                triggerDeclarations.Interests,
                triggerDeclarations.Activations);

            ValidateDpmPackageFiles(newState, previous);
            var triggerQueue = Path.Combine(workDirectory, "trigger-queue");
            await RunMaintainerScriptAsync(previous, "prerm", ["upgrade", version], workDirectory, triggerQueue);
            await RunMaintainerScriptAsync(newState, "preinst",
                previousVersion is null ? ["install"] : ["upgrade", previousVersion],
                workDirectory, triggerQueue);

            WriteDpmPackage(newState with { Status = "half-installed" });
            await CopyDpmPackageFilesAsync(dataDirectory, newState, previous);
            if (previous is not null)
                RemoveObsoleteDpmFiles(previous, newState);

            newState = newState with { Status = "unpacked" };
            WriteDpmPackage(newState);
            await RunMaintainerScriptAsync(previous, "postrm", ["upgrade", version], workDirectory, triggerQueue);
            newState = newState with { Status = "half-configured" };
            WriteDpmPackage(newState);
            await RunMaintainerScriptAsync(newState, "postinst",
                previousVersion is null ? ["configure"] : ["configure", previousVersion],
                workDirectory, triggerQueue);
            newState = newState with { Status = "installed" };
            WriteDpmPackage(newState);
            AddRequestedDpmTriggers(triggerQueue);
            ActivateDpmTriggers(newState.TriggerActivations);
        }
        finally
        {
            if (Directory.Exists(workDirectory))
                Directory.Delete(workDirectory, true);
        }
    }

    private static (string ControlArchive, string DataArchive) ExtractDebMembers(
        string packageFile,
        string workDirectory)
    {
        using var input = File.OpenRead(packageFile);
        Span<byte> magic = stackalloc byte[8];
        input.ReadExactly(magic);
        if (!magic.SequenceEqual(Encoding.ASCII.GetBytes("!<arch>\n")))
            throw new InvalidDataException($"'{packageFile}' is not a Debian ar archive.");

        var foundControl = false;
        var foundData = false;
        Span<byte> header = stackalloc byte[60];
        while (input.Position < input.Length)
        {
            if (input.Length - input.Position < header.Length)
                throw new InvalidDataException($"'{packageFile}' has a truncated ar member header.");
            input.ReadExactly(header);
            if (header[58] != (byte)'`' || header[59] != (byte)'\n')
                throw new InvalidDataException($"'{packageFile}' has an invalid ar member header.");
            var memberName = Encoding.ASCII.GetString(header[..16]).Trim().TrimEnd('/');
            var sizeText = Encoding.ASCII.GetString(header.Slice(48, 10)).Trim();
            if (!long.TryParse(sizeText, NumberStyles.None, CultureInfo.InvariantCulture, out var memberSize) ||
                memberSize < 0 || memberSize > input.Length - input.Position)
                throw new InvalidDataException($"'{packageFile}' has an invalid ar member size.");

            var isControl = memberName.StartsWith("control.tar", StringComparison.Ordinal);
            var isData = memberName.StartsWith("data.tar", StringComparison.Ordinal);
            if ((isControl && foundControl) || (isData && foundData))
                throw new InvalidDataException($"'{packageFile}' contains duplicate control or data archives.");
            if ((isControl || isData) &&
                (memberName.Contains('/') || memberName.Contains('\\')))
                throw new InvalidDataException($"'{packageFile}' has an invalid ar member name.");
            var destination = isControl
                ? Path.Combine(workDirectory, memberName)
                : isData
                    ? Path.Combine(workDirectory, memberName)
                    : null;
            if (destination is not null)
            {
                using var output = File.Create(destination);
                CopyExactly(input, output, memberSize);
                if (isControl)
                    foundControl = true;
                else
                    foundData = true;
            }
            else
                input.Seek(memberSize, SeekOrigin.Current);
            if ((memberSize & 1) != 0)
            {
                if (input.Position >= input.Length)
                    throw new InvalidDataException($"'{packageFile}' has missing ar member padding.");
                input.Seek(1, SeekOrigin.Current);
            }
        }

        if (!foundControl || !foundData)
            throw new InvalidDataException($"'{packageFile}' is missing control.tar or data.tar.");
        return (
            Directory.EnumerateFiles(workDirectory).First(path =>
                Path.GetFileName(path).StartsWith("control.tar", StringComparison.Ordinal)),
            Directory.EnumerateFiles(workDirectory).First(path =>
                Path.GetFileName(path).StartsWith("data.tar", StringComparison.Ordinal)));
    }

    private static async Task<Dictionary<string, string>> ReadDebControlFieldsAsync(string packagePath)
    {
        var workDirectory = Path.Combine(DpmStateDirectory, "tmp", Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(workDirectory);
        try
        {
            var (controlArchive, _) = ExtractDebMembers(packagePath, workDirectory);
            var controlTar = await DecompressArchiveAsync(controlArchive, workDirectory);
            var controlDirectory = Path.Combine(workDirectory, "control");
            Directory.CreateDirectory(controlDirectory);
            await ExtractTarToDirectoryAsync(controlTar, controlDirectory);
            var controlText = ReadControlFile(controlDirectory, "control")
                              ?? throw new InvalidDataException($"Local package '{packagePath}' has no control file.");
            return ParseParagraphs(controlText).FirstOrDefault()
                   ?? throw new InvalidDataException($"Local package '{packagePath}' has empty control metadata.");
        }
        finally
        {
            if (Directory.Exists(workDirectory))
                Directory.Delete(workDirectory, true);
        }
    }

    private static void CopyExactly(Stream input, Stream output, long bytesToCopy)
    {
        var buffer = new byte[81920];
        while (bytesToCopy > 0)
        {
            var read = input.Read(buffer, 0, (int)Math.Min(buffer.Length, bytesToCopy));
            if (read == 0)
                throw new EndOfStreamException("Unexpected end of Debian archive member.");
            output.Write(buffer, 0, read);
            bytesToCopy -= read;
        }
    }

    private static async Task<string> DecompressArchiveAsync(string archivePath, string workDirectory)
    {
        var extension = Path.GetExtension(archivePath);
        var destination = Path.Combine(workDirectory, Path.GetFileName(archivePath) + ".tar");
        var command = extension switch
        {
            ".gz" => "gzip",
            ".xz" => "xz",
            ".lzma" => "xz",
            ".bz2" => "bzip2",
            ".lz4" => "lz4",
            ".zst" => "zstd",
            ".tar" => null,
            _ => throw new InvalidDataException($"Unsupported Debian archive compression: {extension}")
        };
        if (command is null)
        {
            File.Copy(archivePath, destination, true);
            return destination;
        }

        await DecompressAsync(command, ["-dc", archivePath], destination);
        return destination;
    }

    private static async Task<(List<string> Paths, List<string> Directories)> ExtractTarToDirectoryAsync(
        string tarPath,
        string destinationDirectory)
    {
        var paths = new List<string>();
        var directories = new List<string>();
        var directoryModes = new Dictionary<string, UnixFileMode>(StringComparer.Ordinal);
        Directory.CreateDirectory(destinationDirectory);
        using var stream = File.OpenRead(tarPath);
        using var reader = new TarReader(stream);
        while (reader.GetNextEntry(false) is { } entry)
        {
            var path = NormalizePackagePath(entry.Name);
            if (path.Length == 0)
                continue;
            var entryPath = Path.Combine(destinationDirectory, path);
            EnsureSafeExtractionParents(destinationDirectory, path);
            switch (entry.EntryType)
            {
                case TarEntryType.Directory:
                    Directory.CreateDirectory(entryPath);
                    if (!directories.Contains(path, StringComparer.Ordinal))
                        directories.Add(path);
                    directoryModes[path] = entry.Mode;
                    break;
                case TarEntryType.SymbolicLink:
                    File.CreateSymbolicLink(entryPath, entry.LinkName);
                    break;
                case TarEntryType.HardLink:
                {
                    var target = Path.Combine(destinationDirectory, NormalizePackagePath(entry.LinkName));
                    if (!File.Exists(target))
                        throw new InvalidDataException($"Package hard link target does not exist: {entry.LinkName}");
                    File.Copy(target, entryPath);
                    break;
                }
                case TarEntryType.RegularFile:
                case TarEntryType.V7RegularFile:
                case TarEntryType.ContiguousFile:
                    await using (var output = new FileStream(
                                     entryPath, FileMode.CreateNew, FileAccess.Write, FileShare.None, 81920, true))
                    {
                        if (entry.DataStream is not null)
                            await entry.DataStream.CopyToAsync(output);
                    }
                    if (!OperatingSystem.IsWindows())
                        File.SetUnixFileMode(entryPath, entry.Mode);
                    break;
                default:
                    throw new InvalidDataException(
                        $"Package contains an unsupported tar entry type: {entry.EntryType} ({entry.Name})");
            }
            if (!paths.Contains(path, StringComparer.Ordinal))
                paths.Add(path);
        }

        if (!OperatingSystem.IsWindows())
        foreach (var directory in directories.OrderByDescending(path => path.Count(character => character == '/')))
            if (directoryModes.TryGetValue(directory, out var mode))
                File.SetUnixFileMode(Path.Combine(destinationDirectory, directory), mode);

        return (paths, directories);
    }

    private static (List<string> Paths, List<string> Directories) ReadTarManifest(string tarPath)
    {
        var paths = new List<string>();
        var directories = new List<string>();
        using var stream = File.OpenRead(tarPath);
        using var reader = new TarReader(stream);
        while (reader.GetNextEntry(false) is { } entry)
        {
            var path = NormalizePackagePath(entry.Name);
            if (path.Length == 0)
                continue;
            if (!paths.Contains(path, StringComparer.Ordinal))
                paths.Add(path);
            if (entry.EntryType == TarEntryType.Directory &&
                !directories.Contains(path, StringComparer.Ordinal))
                directories.Add(path);
        }
        return (paths, directories);
    }

    private static void EnsureSafeExtractionParents(string root, string relativePath)
    {
        var parent = Path.GetDirectoryName(relativePath);
        if (string.IsNullOrEmpty(parent))
            return;
        var current = root;
        foreach (var segment in parent.Split(Path.DirectorySeparatorChar, StringSplitOptions.RemoveEmptyEntries))
        {
            current = Path.Combine(current, segment);
            if (File.Exists(current) || Directory.Exists(current))
            {
                if ((File.GetAttributes(current) & FileAttributes.ReparsePoint) != 0)
                    throw new InvalidDataException($"Package archive traverses a symbolic link: {relativePath}");
                if (!Directory.Exists(current))
                    throw new InvalidDataException($"Package archive has a file as a parent: {relativePath}");
            }
            else
                Directory.CreateDirectory(current);
        }
    }

    private static string NormalizePackagePath(string path)
    {
        while (path.StartsWith("./", StringComparison.Ordinal))
            path = path[2..];
        if (path.StartsWith('/') || Path.IsPathRooted(path))
            throw new InvalidDataException($"Package contains an absolute path: {path}");
        var segments = path.Split('/', StringSplitOptions.RemoveEmptyEntries);
        if (segments.Any(segment => segment is "." or ".."))
            throw new InvalidDataException($"Package contains an unsafe path: {path}");
        return string.Join('/', segments);
    }

    private static List<string> ReadConffiles(string controlDirectory)
    {
        var text = ReadControlFile(controlDirectory, "conffiles");
        if (text is null)
            return [];
        return text.Split('\n')
            .Select(line => line.Trim().Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries).FirstOrDefault())
            .Where(item => !string.IsNullOrWhiteSpace(item))
            .Select(item => NormalizePackagePath(item!.TrimStart('/')))
            .Distinct(StringComparer.Ordinal)
            .ToList();
    }

    private static Dictionary<string, string> ReadMaintainerScripts(string controlDirectory)
    {
        var scripts = new Dictionary<string, string>(StringComparer.Ordinal);
        foreach (var name in new[] { "preinst", "postinst", "prerm", "postrm" })
        {
            var script = ReadControlFile(controlDirectory, name);
            if (script is not null)
                scripts[name] = script;
        }
        return scripts;
    }

    private static string? ReadControlFile(string controlDirectory, string fileName)
    {
        var path = Path.Combine(controlDirectory, fileName);
        if (!File.Exists(path) && !Directory.Exists(path) &&
            new FileInfo(path).LinkTarget is null)
            return null;
        var attributes = File.GetAttributes(path);
        if ((attributes & (FileAttributes.Directory | FileAttributes.ReparsePoint)) != 0)
            throw new InvalidDataException($"Package control entry must be a regular file: {fileName}");
        return File.ReadAllText(path);
    }

    private static (List<string> Interests, List<string> Activations) ReadTriggerDeclarations(string controlDirectory)
    {
        var interests = new List<string>();
        var activations = new List<string>();
        var text = ReadControlFile(controlDirectory, "triggers");
        if (text is null)
            return (interests, activations);
        foreach (var line in text.Split('\n'))
        {
            var fields = line.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (fields.Length != 2)
                continue;
            if (fields[0].StartsWith("interest", StringComparison.Ordinal))
                interests.Add(fields[1]);
            else if (fields[0].StartsWith("activate", StringComparison.Ordinal))
                activations.Add(fields[1]);
        }
        return (interests.Distinct(StringComparer.Ordinal).ToList(),
            activations.Distinct(StringComparer.Ordinal).ToList());
    }

    private static void ValidateDpmPackageFiles(DpmPackageState package, DpmPackageState? previous)
    {
        var previousFiles = previous?.Files.ToHashSet(StringComparer.Ordinal) ?? [];
        var systemFiles = GetSystemPackageFiles();
        var dpmPackages = ReadDpmPackages();
        foreach (var path in package.Files)
        {
            if (package.Directories.Contains(path, StringComparer.Ordinal))
                continue;
            var fullPath = "/" + path;
            if (!previousFiles.Contains(path) && systemFiles.Contains(fullPath))
                throw new InvalidOperationException(
                    $"Package '{package.Name}' would overwrite a file owned by the system package manager: {fullPath}");
            var currentPathExists = File.Exists(fullPath) || Directory.Exists(fullPath) ||
                                    new FileInfo(fullPath).LinkTarget is not null;
            if (currentPathExists && !previousFiles.Contains(path) &&
                !package.Conffiles.Contains(path, StringComparer.Ordinal))
                throw new InvalidOperationException(
                    $"Package '{package.Name}' would overwrite an unmanaged file: {fullPath}");
            var otherOwner = dpmPackages.FirstOrDefault(installed =>
                installed.Name != package.Name &&
                installed.Files.Contains(path, StringComparer.Ordinal) &&
                !(package.Directories.Contains(path, StringComparer.Ordinal) &&
                  installed.Directories.Contains(path, StringComparer.Ordinal)));
            if (otherOwner is not null)
                throw new InvalidOperationException(
                    $"Package '{package.Name}' conflicts with dpm-managed package '{otherOwner.Name}' at {fullPath}.");
        }
    }

    private static HashSet<string> GetSystemPackageFiles()
    {
        if (SystemPackageFiles is not null)
            return SystemPackageFiles;
        var files = new HashSet<string>(StringComparer.Ordinal);
        const string infoDirectory = "/var/lib/dpkg/info";
        if (Directory.Exists(infoDirectory))
        {
            foreach (var listFile in Directory.EnumerateFiles(infoDirectory, "*.list"))
            foreach (var line in File.ReadLines(listFile))
                if (line.StartsWith('/') && !line.Contains("/../", StringComparison.Ordinal))
                    files.Add(Path.GetFullPath(line));
        }
        SystemPackageFiles = files;
        return files;
    }

    private static async Task CopyDpmPackageFilesAsync(
        string sourceDirectory,
        DpmPackageState package,
        DpmPackageState? previous)
    {
        var oldFiles = previous?.Files.ToHashSet(StringComparer.Ordinal) ?? [];
        var conffiles = package.Conffiles.ToHashSet(StringComparer.Ordinal);
        var createdDirectories = new List<string>();
        foreach (var relativePath in package.Files
                     .ToList()
                     .OrderBy(path => path.Count(character => character == '/'))
                     .ThenBy(path => path, StringComparer.Ordinal))
        {
            var sourcePath = Path.Combine(sourceDirectory, relativePath);
            var targetPath = Path.Combine("/", relativePath);
            FileAttributes attributes;
            try
            {
                attributes = File.GetAttributes(sourcePath);
            }
            catch (FileNotFoundException)
            {
                throw new InvalidDataException($"Extracted package path is missing: {relativePath}");
            }
            var isSymlink = (attributes & FileAttributes.ReparsePoint) != 0;
            var isDirectory = !isSymlink && (attributes & FileAttributes.Directory) != 0;
            if (isDirectory)
            {
                if (File.Exists(targetPath) && !Directory.Exists(targetPath))
                    throw new InvalidOperationException($"Cannot create package directory over a file: {targetPath}");
                var targetExisted = Directory.Exists(targetPath);
                Directory.CreateDirectory(targetPath);
                if (!targetExisted)
                    createdDirectories.Add(relativePath);
                continue;
            }

            var targetExists = File.Exists(targetPath) || Directory.Exists(targetPath);
            var preserveConffile = conffiles.Contains(relativePath) && targetExists &&
                                   (!oldFiles.Contains(relativePath) ||
                                    previous is null ||
                                    PreviousConffileWasModified(previous, relativePath, targetPath));
            if (preserveConffile)
            {
                var newPath = targetPath + ".dpm-new";
                var newRelativePath = relativePath + ".dpm-new";
                if (File.Exists(newPath) || Directory.Exists(newPath) ||
                    new FileInfo(newPath).LinkTarget is not null)
                {
                    if (!oldFiles.Contains(newRelativePath) || previous is null ||
                        !previous.FileHashes.TryGetValue(newRelativePath, out var oldHash) ||
                        !string.Equals(GetDpmPathHash(newPath), oldHash, StringComparison.Ordinal))
                        throw new InvalidOperationException(
                            $"Cannot replace an unmanaged or modified file: {newPath}");
                    File.Delete(newPath);
                }
                await CopyPackageFileAsync(sourcePath, newPath, isSymlink);
                if (!package.Files.Contains(newRelativePath, StringComparer.Ordinal))
                    package.Files.Add(newRelativePath);
                package.FileHashes[newRelativePath] = await GetDpmPathHashAsync(newPath);
                package.FileHashes[relativePath] = await GetDpmPathHashAsync(targetPath);
                continue;
            }
            if (targetExists && !oldFiles.Contains(relativePath))
                throw new InvalidOperationException(
                    $"Package '{package.Name}' would overwrite an unmanaged file: {targetPath}");

            var targetIsSymlink = (File.Exists(targetPath) || Directory.Exists(targetPath)) &&
                                  (File.GetAttributes(targetPath) & FileAttributes.ReparsePoint) != 0;
            if (Directory.Exists(targetPath) && !targetIsSymlink)
                throw new InvalidOperationException($"Cannot install a package file over a directory: {targetPath}");
            Directory.CreateDirectory(Path.GetDirectoryName(targetPath)!);
            if (File.Exists(targetPath) || Directory.Exists(targetPath) ||
                new FileInfo(targetPath).LinkTarget is not null)
                File.Delete(targetPath);
            await CopyPackageFileAsync(sourcePath, targetPath, isSymlink);
            package.FileHashes[relativePath] = await GetDpmPathHashAsync(targetPath);
        }

        if (!OperatingSystem.IsWindows())
        foreach (var relativePath in createdDirectories.OrderByDescending(
                     path => path.Count(character => character == '/')))
        {
            var sourcePath = Path.Combine(sourceDirectory, relativePath);
            var targetPath = Path.Combine("/", relativePath);
            File.SetUnixFileMode(targetPath, File.GetUnixFileMode(sourcePath));
        }

        foreach (var conffile in package.Conffiles)
        {
            var sourcePath = Path.Combine(sourceDirectory, conffile);
            if (File.Exists(sourcePath))
                package.ConffileHashes[conffile] = await GetFileSha256Async(sourcePath);
        }

    }

    private static async Task CopyPackageFileAsync(
        string sourcePath,
        string targetPath,
        bool isSymlink)
    {
        if (isSymlink)
        {
            var target = (File.GetAttributes(sourcePath) & FileAttributes.Directory) != 0
                ? new DirectoryInfo(sourcePath).LinkTarget
                : new FileInfo(sourcePath).LinkTarget;
            target ??= new FileInfo(sourcePath).LinkTarget;
            target ??= new DirectoryInfo(sourcePath).LinkTarget;
            if (target is null)
                throw new InvalidDataException($"Package symlink has no target: {sourcePath}");
            File.CreateSymbolicLink(targetPath, target);
            return;
        }

        var temporaryPath = targetPath + ".dpm-tmp-" + Guid.NewGuid().ToString("N");
        try
        {
            await using (var source = File.OpenRead(sourcePath))
            await using (var destination = new FileStream(
                             temporaryPath, FileMode.CreateNew, FileAccess.Write, FileShare.None, 81920, true))
                await source.CopyToAsync(destination);
            File.Move(temporaryPath, targetPath, true);
            if (!OperatingSystem.IsWindows())
            {
                try
                {
                    File.SetUnixFileMode(targetPath, File.GetUnixFileMode(sourcePath));
                }
                catch (PlatformNotSupportedException)
                {
                }
            }
        }
        finally
        {
            if (File.Exists(temporaryPath))
                File.Delete(temporaryPath);
        }
    }

    private static void RemoveObsoleteDpmFiles(DpmPackageState previous, DpmPackageState current)
    {
        var currentFiles = current.Files.ToHashSet(StringComparer.Ordinal);
        foreach (var path in previous.Files.Where(path => !currentFiles.Contains(path)))
        {
            if (previous.Conffiles.Contains(path, StringComparer.Ordinal))
                continue;
            DeleteDpmPath(previous, path);
        }
    }

    private static bool PreviousConffileWasModified(
        DpmPackageState package,
        string relativePath,
        string targetPath)
    {
        if (!package.ConffileHashes.TryGetValue(relativePath, out var expectedHash))
            return true;
        using var stream = File.OpenRead(targetPath);
        var actualHash = Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
        return !CryptographicOperations.FixedTimeEquals(
            Encoding.ASCII.GetBytes(actualHash),
            Encoding.ASCII.GetBytes(expectedHash));
    }

    private static async Task<string> GetFileSha256Async(string path)
    {
        await using var stream = File.OpenRead(path);
        return Convert.ToHexString(await SHA256.HashDataAsync(stream)).ToLowerInvariant();
    }

    private static string GetDpmPathHash(string path)
    {
        var attributes = File.GetAttributes(path);
        if ((attributes & FileAttributes.ReparsePoint) != 0)
        {
            var linkTarget = (attributes & FileAttributes.Directory) != 0
                ? new DirectoryInfo(path).LinkTarget
                : new FileInfo(path).LinkTarget;
            return "link:" + (linkTarget ?? "");
        }
        using var stream = File.OpenRead(path);
        return Convert.ToHexString(SHA256.HashData(stream)).ToLowerInvariant();
    }

    private static async Task<string> GetDpmPathHashAsync(string path)
    {
        var attributes = File.GetAttributes(path);
        if ((attributes & FileAttributes.ReparsePoint) != 0)
        {
            var linkTarget = (attributes & FileAttributes.Directory) != 0
                ? new DirectoryInfo(path).LinkTarget
                : new FileInfo(path).LinkTarget;
            return "link:" + (linkTarget ?? "");
        }
        await using var stream = File.OpenRead(path);
        return Convert.ToHexString(await SHA256.HashDataAsync(stream)).ToLowerInvariant();
    }

    private static void DeleteDpmPath(DpmPackageState package, string relativePath)
    {
        var path = Path.Combine("/", relativePath);
        if (Directory.Exists(path) && (File.GetAttributes(path) & FileAttributes.ReparsePoint) == 0)
        {
            try
            {
                Directory.Delete(path, false);
            }
            catch (IOException)
            {
            }
        }
        else if (File.Exists(path) || Directory.Exists(path) ||
                 new FileInfo(path).LinkTarget is not null || new DirectoryInfo(path).LinkTarget is not null)
        {
            if (!package.FileHashes.TryGetValue(relativePath, out var expectedHash) ||
                !string.Equals(GetDpmPathHash(path), expectedHash, StringComparison.Ordinal))
            {
                Console.Error.WriteLine($"警告: 已保留被修改或不再匹配的文件 {path}");
                return;
            }
            File.Delete(path);
        }
    }

    private static async Task RemoveDpmPackagesAsync(
        IReadOnlyList<string> packageNames,
        bool purge,
        Action<string> onPackageStarted,
        Action<string, string> onStageChanged,
        Action<string> onPackageCompleted)
    {
        var states = ReadDpmPackages();
        foreach (var packageName in packageNames)
        {
            var package = states.FirstOrDefault(item => item.Name == packageName)
                          ?? throw new InvalidOperationException($"dpm package state is missing for '{packageName}'.");
            var workDirectory = Path.Combine(DpmStateDirectory, "tmp", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(workDirectory);
            try
            {
                onPackageStarted(package.Name);
                onStageChanged(package.Name, "准备");
                var triggerQueue = Path.Combine(workDirectory, "trigger-queue");
                await RunMaintainerScriptAsync(package, "prerm", ["remove"], workDirectory, triggerQueue);
                onStageChanged(package.Name, "运行卸载前脚本");
                var files = package.Files
                    .OrderByDescending(path => path.Count(character => character == '/'))
                    .ToList();
                for (var index = 0; index < files.Count; index++)
                {
                    var path = files[index];
                    if (purge || !package.Conffiles.Contains(path, StringComparer.Ordinal))
                        DeleteDpmPath(package, path);
                    onStageChanged(package.Name, $"删除文件 {index + 1}/{files.Count}");
                }
                onStageChanged(package.Name, "运行卸载脚本");
                await RunMaintainerScriptAsync(package, "postrm",
                    purge ? ["purge"] : ["remove"], workDirectory, triggerQueue);

                if (purge || package.Conffiles.Count == 0)
                    DeleteDpmPackage(package.Name);
                else
                {
                    var configOnly = package with
                    {
                        Status = "config-files",
                        Files = package.Conffiles,
                        Scripts = package.Scripts.Where(item => item.Key == "postrm")
                            .ToDictionary(item => item.Key, item => item.Value, StringComparer.Ordinal)
                    };
                    WriteDpmPackage(configOnly);
                }
                AddRequestedDpmTriggers(triggerQueue);
                onStageChanged(package.Name, "处理触发器");
                await ProcessDpmTriggersAsync();
                onPackageCompleted(package.Name);
            }
            finally
            {
                if (Directory.Exists(workDirectory))
                    Directory.Delete(workDirectory, true);
            }
        }
    }

    private static async Task RunMaintainerScriptAsync(
        DpmPackageState? package,
        string scriptName,
        IReadOnlyList<string> arguments,
        string workDirectory,
        string triggerQueue)
    {
        if (package is null || !package.Scripts.TryGetValue(scriptName, out var script))
            return;
        var scriptsDirectory = Path.Combine(workDirectory, "scripts");
        Directory.CreateDirectory(scriptsDirectory);
        var scriptPath = Path.Combine(scriptsDirectory, scriptName);
        await File.WriteAllTextAsync(scriptPath, script);
        if (!OperatingSystem.IsWindows())
            File.SetUnixFileMode(scriptPath, UnixFileMode.UserRead | UnixFileMode.UserWrite |
                                             UnixFileMode.UserExecute | UnixFileMode.GroupRead |
                                             UnixFileMode.GroupExecute | UnixFileMode.OtherRead |
                                             UnixFileMode.OtherExecute);
        var compatDirectory = Path.Combine(workDirectory, "compat");
        Directory.CreateDirectory(compatDirectory);
        var triggerShim = Path.Combine(compatDirectory, "dpkg-trigger");
        if (!File.Exists(triggerShim))
        {
            await File.WriteAllTextAsync(triggerShim,
                "#!/bin/sh\nfor arg do\n  case \"$arg\" in --*) ;; *) printf '%s\\n' \"$arg\" >> \"$DPM_TRIGGER_QUEUE\" ;; esac\ndone\n");
            if (!OperatingSystem.IsWindows())
                File.SetUnixFileMode(triggerShim, UnixFileMode.UserRead | UnixFileMode.UserWrite |
                                                   UnixFileMode.UserExecute | UnixFileMode.GroupRead |
                                                   UnixFileMode.GroupExecute | UnixFileMode.OtherRead |
                                                   UnixFileMode.OtherExecute);
        }

        var start = new ProcessStartInfo(scriptPath) { UseShellExecute = false, WorkingDirectory = "/" };
        foreach (var argument in arguments)
            start.ArgumentList.Add(argument);
        start.Environment["PATH"] = compatDirectory + Path.PathSeparator + Environment.GetEnvironmentVariable("PATH");
        start.Environment["DPM_TRIGGER_QUEUE"] = triggerQueue;
        start.Environment["DPKG_ADMINDIR"] = DpmStateDirectory;
        start.Environment["DPKG_ROOT"] = "/";
        start.Environment["DPKG_MAINTSCRIPT_PACKAGE"] = package.Name;
        start.Environment["DPKG_MAINTSCRIPT_ARCH"] = package.Architecture;
        start.Environment["DPKG_MAINTSCRIPT_VERSION"] = package.Version;
        start.Environment["DPKG_MAINTSCRIPT_NAME"] = scriptName;
        using var process = Process.Start(start)
                           ?? throw new InvalidOperationException($"Could not start {package.Name} {scriptName}.");
        await process.WaitForExitAsync();
        if (process.ExitCode != 0)
            throw new InvalidOperationException(
                $"Maintainer script {scriptName} for {package.Name} failed with exit code {process.ExitCode}.");
    }

    private static void AddRequestedDpmTriggers(string queuePath)
    {
        if (!File.Exists(queuePath))
            return;
        ActivateDpmTriggers(File.ReadLines(queuePath)
            .Select(line => line.Trim())
            .Where(line => line.Length > 0));
    }

    private static void ActivateDpmTriggers(IEnumerable<string> triggerNames)
    {
        var triggers = ReadDpmTriggerState();
        var states = ReadDpmPackages().Where(package => package.Status == "installed").ToList();
        foreach (var trigger in triggerNames.Distinct(StringComparer.Ordinal))
        foreach (var package in states.Where(package =>
                     package.TriggerInterests.Contains(trigger, StringComparer.Ordinal)))
        {
            if (!triggers.Pending.TryGetValue(package.Name, out var pending))
                triggers.Pending[package.Name] = pending = [];
            if (!pending.Contains(trigger, StringComparer.Ordinal))
                pending.Add(trigger);
        }
        WriteDpmTriggerState(triggers);
    }

    private static async Task ProcessDpmTriggersAsync()
    {
        for (var pass = 0; pass < 100; pass++)
        {
            var triggers = ReadDpmTriggerState();
            if (triggers.Pending.Count == 0)
                return;
            var states = ReadDpmPackages();
            var processedAny = false;
            foreach (var pending in triggers.Pending.ToList())
            {
                var package = states.FirstOrDefault(state =>
                    state.Name == pending.Key && state.Status == "installed");
                if (package is null)
                {
                    triggers.Pending.Remove(pending.Key);
                    continue;
                }

                var pendingTriggers = pending.Value.ToList();
                triggers.Pending.Remove(pending.Key);
                WriteDpmTriggerState(triggers);
                var workDirectory = Path.Combine(DpmStateDirectory, "tmp", Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(workDirectory);
                try
                {
                    await RunMaintainerScriptAsync(
                        package, "postinst", ["triggered", .. pendingTriggers], workDirectory,
                        Path.Combine(workDirectory, "trigger-queue"));
                    AddRequestedDpmTriggers(Path.Combine(workDirectory, "trigger-queue"));
                }
                catch
                {
                    var updated = ReadDpmTriggerState();
                    updated.Pending[package.Name] = pendingTriggers;
                    WriteDpmTriggerState(updated);
                    throw;
                }
                finally
                {
                    if (Directory.Exists(workDirectory))
                        Directory.Delete(workDirectory, true);
                }
                processedAny = true;
                triggers = ReadDpmTriggerState();
            }
            if (!processedAny)
                return;
        }
        throw new InvalidOperationException("dpm trigger processing exceeded 100 passes.");
    }

    private static async Task ConfigurePendingDpmPackagesAsync()
    {
        var packages = ReadDpmPackages();
        var incompleteUnpacks = packages.Where(package => package.Status == "half-installed").ToList();
        if (incompleteUnpacks.Count > 0)
            throw new InvalidOperationException(
                $"dpm could not finish unpacking {string.Join(", ", incompleteUnpacks.Select(package => package.Name))}; retry installation or remove the package.");
        foreach (var package in packages
                     .Where(package => package.Status is "unpacked" or "half-configured"))
        {
            var workDirectory = Path.Combine(DpmStateDirectory, "tmp", Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(workDirectory);
            try
            {
                await RunMaintainerScriptAsync(
                    package, "postinst", ["configure"], workDirectory,
                    Path.Combine(workDirectory, "trigger-queue"));
                WriteDpmPackage(package with { Status = "installed" });
                AddRequestedDpmTriggers(Path.Combine(workDirectory, "trigger-queue"));
            }
            finally
            {
                if (Directory.Exists(workDirectory))
                    Directory.Delete(workDirectory, true);
            }
        }
        await ProcessDpmTriggersAsync();
    }

    private static void CheckDpmStatus()
    {
        var pendingPackages = ReadDpmPackages()
            .Where(package => package.Status != "installed" && package.Status != "config-files")
            .Select(package => $"{package.Name} {package.Version}: {package.Status}")
            .ToList();
        var pendingTriggers = ReadDpmTriggerState().Pending;
        foreach (var package in pendingPackages)
            Console.WriteLine(package);
        foreach (var pending in pendingTriggers)
            Console.WriteLine($"{pending.Key}: triggers pending ({string.Join(", ", pending.Value)})");
        if (pendingPackages.Count == 0 && pendingTriggers.Count == 0)
            Console.WriteLine("dpm package database is consistent.");
    }

    private static void CheckDpmFiles()
    {
        var missing = new List<(string Package, string Path)>();
        var changed = new List<(string Package, string Path)>();
        foreach (var package in ReadDpmPackages().Where(package => package.Status == "installed"))
        foreach (var relativePath in package.Files)
        {
            var path = Path.Combine("/", relativePath);
            if (!File.Exists(path) && !Directory.Exists(path) &&
                new FileInfo(path).LinkTarget is null && new DirectoryInfo(path).LinkTarget is null)
            {
                missing.Add((package.Name, path));
                continue;
            }
            if (package.FileHashes.TryGetValue(relativePath, out var expectedHash) &&
                !string.Equals(GetDpmPathHash(path), expectedHash, StringComparison.Ordinal))
                changed.Add((package.Name, path));
        }

        foreach (var (packageName, path) in missing)
            Console.WriteLine($"missing: {packageName}: {path}");
        foreach (var (packageName, path) in changed)
            Console.WriteLine($"changed: {packageName}: {path}");
        if (missing.Count == 0 && changed.Count == 0)
            Console.WriteLine("All dpm-managed package files match the recorded state.");
    }

    private static List<DpmPackageState> ReadDpmPackages()
    {
        if (!Directory.Exists(DpmPackageDirectory))
            return [];
        return Directory.EnumerateFiles(DpmPackageDirectory, "*.json")
            .Select(path => JsonSerializer.Deserialize<DpmPackageState>(File.ReadAllText(path))
                            ?? throw new InvalidDataException($"Invalid dpm package database entry: {path}"))
            .ToList();
    }

    private static void WriteDpmPackage(DpmPackageState package)
    {
        EnsureValidPackageName(package.Name);
        Directory.CreateDirectory(DpmPackageDirectory);
        WriteJsonAtomically(Path.Combine(DpmPackageDirectory, package.Name + ".json"), package);
    }

    private static void EnsureValidPackageName(string packageName)
    {
        if (packageName.Length == 0 ||
            !(packageName[0] is >= 'a' and <= 'z' or >= '0' and <= '9') ||
            packageName.Any(character =>
                !(character is >= 'a' and <= 'z' or >= '0' and <= '9' or '+' or '-' or '.')))
            throw new InvalidDataException($"Invalid Debian package name: {packageName}");
    }

    private static void DeleteDpmPackage(string packageName)
    {
        var path = Path.Combine(DpmPackageDirectory, packageName + ".json");
        if (File.Exists(path))
            File.Delete(path);
    }

    private static DpmTriggerState ReadDpmTriggerState()
    {
        if (!File.Exists(DpmTriggerFile))
            return new DpmTriggerState(new Dictionary<string, List<string>>(StringComparer.Ordinal));
        return JsonSerializer.Deserialize<DpmTriggerState>(File.ReadAllText(DpmTriggerFile))
               ?? throw new InvalidDataException("Invalid dpm trigger database.");
    }

    private static void WriteDpmTriggerState(DpmTriggerState triggers)
    {
        Directory.CreateDirectory(DpmStateDirectory);
        WriteJsonAtomically(DpmTriggerFile, triggers);
    }

    private static void WriteJsonAtomically<T>(string path, T value)
    {
        var temporaryFile = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllText(temporaryFile, JsonSerializer.Serialize(value));
            File.Move(temporaryFile, path, true);
        }
        finally
        {
            if (File.Exists(temporaryFile))
                File.Delete(temporaryFile);
        }
    }

    private static HashSet<string> FindOrphanPackages(
        IReadOnlyDictionary<string, InstalledPackage> installed,
        IReadOnlySet<string> autoInstalled,
        IReadOnlySet<string> removed,
        IReadOnlySet<string> noPurgePackages)
    {
        var dependencyIndex = BuildInstalledDependencyIndex(installed);
        var reachable = new HashSet<string>(StringComparer.Ordinal);
        var pending = new Queue<string>();
        foreach (var packageName in installed.Keys)
        {
            if (!removed.Contains(packageName) &&
                (!IsAutoInstalled(packageName, autoInstalled) ||
                 IsNoPurgePackage(packageName, noPurgePackages)))
            {
                reachable.Add(packageName);
                pending.Enqueue(packageName);
            }
        }

        while (pending.TryDequeue(out var packageName))
        {
            if (!installed.TryGetValue(packageName, out var package))
                continue;

            foreach (var dependency in ParseDependencyGroups(package.PreDepends)
                         .Concat(ParseDependencyGroups(package.Depends))
                         .Concat(ParseDependencyGroups(package.Recommends)))
            {
                var automaticCandidates = dependency
                    .SelectMany(alternative => GetInstalledCandidates(dependencyIndex, alternative))
                    .Where(candidate => !removed.Contains(candidate.Key) &&
                                        IsAutoInstalled(candidate.Key, autoInstalled))
                    .DistinctBy(candidate => candidate.Key)
                    .Where(candidate => dependency.Any(alternative =>
                        InstalledPackageSatisfies(candidate.Value, candidate.Key, alternative)))
                    .ToList();
                if (automaticCandidates.Count == 0)
                    continue;

                var satisfiedByManualPackage = dependency
                    .SelectMany(alternative => GetInstalledCandidates(dependencyIndex, alternative))
                    .Where(candidate => !removed.Contains(candidate.Key) &&
                                        !IsAutoInstalled(candidate.Key, autoInstalled))
                    .DistinctBy(candidate => candidate.Key)
                    .Any(candidate => dependency.Any(alternative =>
                        InstalledPackageSatisfies(candidate.Value, candidate.Key, alternative)));
                if (satisfiedByManualPackage)
                    continue;

                foreach (var candidate in automaticCandidates)
                {
                    if (reachable.Add(candidate.Key))
                        pending.Enqueue(candidate.Key);
                }
            }
        }

        return installed.Keys
            .Where(name => IsAutoInstalled(name, autoInstalled) &&
                           !removed.Contains(name) &&
                           !IsNoPurgePackage(name, noPurgePackages) &&
                           !reachable.Contains(name))
            .ToHashSet(StringComparer.Ordinal);
    }

    private static List<string> OrderPackagesForRemoval(
        IReadOnlyDictionary<string, InstalledPackage> installed,
        IReadOnlySet<string> removed)
    {
        var index = BuildInstalledDependencyIndex(installed);
        var dependentsByDependency = removed.ToDictionary(
            name => name,
            _ => new HashSet<string>(StringComparer.Ordinal),
            StringComparer.Ordinal);
        foreach (var packageName in removed)
        {
            if (!installed.TryGetValue(packageName, out var package))
                continue;
            foreach (var dependency in ParseDependencyGroups(package.PreDepends)
                         .Concat(ParseDependencyGroups(package.Depends)))
            foreach (var candidate in dependency
                         .SelectMany(alternative => GetInstalledCandidates(index, alternative))
                         .DistinctBy(candidate => candidate.Key))
            {
                if (candidate.Key != packageName &&
                    removed.Contains(candidate.Key) &&
                    dependency.Any(alternative =>
                        InstalledPackageSatisfies(candidate.Value, candidate.Key, alternative)))
                    dependentsByDependency[candidate.Key].Add(packageName);
            }
        }

        var states = new Dictionary<string, byte>(StringComparer.Ordinal);
        var ordered = new List<string>(removed.Count);
        foreach (var packageName in removed.Order(StringComparer.Ordinal))
            Visit(packageName);
        return ordered;

        void Visit(string packageName)
        {
            if (states.TryGetValue(packageName, out var state) && state != 0)
                return;
            states[packageName] = 1;
            foreach (var dependent in dependentsByDependency[packageName].Order(StringComparer.Ordinal))
                Visit(dependent);
            states[packageName] = 2;
            ordered.Add(packageName);
        }
    }

    private static List<string> FindBlockingDependents(
        IReadOnlyDictionary<string, InstalledPackage> installed,
        IReadOnlySet<string> removed)
    {
        var dependencyIndex = BuildInstalledDependencyIndex(installed);
        var dependents = new List<string>();
        foreach (var entry in installed)
        {
            if (removed.Contains(entry.Key))
                continue;

            AddBlockingDependencies(entry.Key, entry.Value.PreDepends, "Pre-Depends");
            AddBlockingDependencies(entry.Key, entry.Value.Depends, "Depends");
        }

        return dependents;

        void AddBlockingDependencies(string packageName, string expression, string field)
        {
            foreach (var dependency in ParseDependencyGroups(expression))
            {
                var candidates = dependency
                    .SelectMany(alternative => GetInstalledCandidates(dependencyIndex, alternative))
                    .DistinctBy(candidate => candidate.Key)
                    .Where(candidate => dependency.Any(alternative =>
                        InstalledPackageSatisfies(candidate.Value, candidate.Key, alternative)))
                    .ToList();
                if (!candidates.Any(candidate => removed.Contains(candidate.Key)) ||
                    candidates.Any(candidate => !removed.Contains(candidate.Key)))
                    continue;

                var alternatives = string.Join(" | ", dependency.Select(FormatDependency));
                dependents.Add($"{packageName} ({field}: {alternatives})");
            }
        }
    }

    private static InstalledDependencyIndex BuildInstalledDependencyIndex(
        IReadOnlyDictionary<string, InstalledPackage> installed)
    {
        var byName = new Dictionary<string, List<KeyValuePair<string, InstalledPackage>>>(StringComparer.Ordinal);
        var byProvide = new Dictionary<string, List<KeyValuePair<string, InstalledPackage>>>(StringComparer.Ordinal);

        foreach (var entry in installed)
        {
            var packageName = GetPackageBaseName(entry.Key);
            if (!byName.TryGetValue(packageName, out var namedPackages))
                byName[packageName] = namedPackages = [];
            namedPackages.Add(entry);

            foreach (var provide in SplitDependencyExpression(entry.Value.Provides, ','))
            {
                var provided = ParseDependencyAlternative(provide);
                if (provided is null) continue;
                if (!byProvide.TryGetValue(provided.Name, out var providers))
                    byProvide[provided.Name] = providers = [];
                providers.Add(entry);
            }
        }

        return new InstalledDependencyIndex(byName, byProvide);
    }

    private static IEnumerable<KeyValuePair<string, InstalledPackage>> GetInstalledCandidates(
        InstalledDependencyIndex index,
        DependencyAlternative dependency)
    {
        if (index.ByName.TryGetValue(dependency.Name, out var namedPackages))
        {
            foreach (var package in namedPackages)
                yield return package;
        }

        if (index.ByProvide.TryGetValue(dependency.Name, out var providers))
        {
            foreach (var provider in providers)
                yield return provider;
        }
    }

    private static bool InstalledPackageSatisfies(
        InstalledPackage package,
        string packageName,
        DependencyAlternative dependency)
    {
        return (PackageNameMatches(packageName, dependency.Name) &&
                VersionSatisfies(package.Version, dependency)) ||
               InstalledProvides(package.Provides, dependency);
    }

    private static bool IsAutoInstalled(string packageName, IReadOnlySet<string> autoInstalled) =>
        autoInstalled.Contains(packageName) || autoInstalled.Contains(GetPackageBaseName(packageName));

    private static string GetPackageBaseName(string packageName)
    {
        var separator = packageName.IndexOf(':');
        return separator >= 0 ? packageName[..separator] : packageName;
    }

    private static HashSet<string> ReadAutoInstalledPackages() => ReadDpmAutoInstalled();

    private static HashSet<string> ReadDpmAutoInstalled()
    {
        return ReadPackageStateFile(AutoInstalledFile);
    }

    private static HashSet<string> ReadHeldPackages()
    {
        return ReadPackageStateFile(HeldPackagesFile);
    }

    private static HashSet<string> ReadNoPurgePackages()
    {
        var packages = new HashSet<string>(DefaultNoPurgePackages, StringComparer.Ordinal);
        if (!File.Exists(NoPurgeFile))
            return packages;

        foreach (var line in File.ReadLines(NoPurgeFile))
        {
            var package = line.Split('#', 2)[0].Trim();
            if (package.Length > 0)
                packages.Add(package);
        }
        return packages;
    }

    private static bool IsNoPurgePackage(string packageName, IEnumerable<string> noPurgePackages) =>
        noPurgePackages.Any(pattern => MatchesPackageName(packageName, pattern));

    private static bool IsPackageHeld(string packageName, IReadOnlySet<string> heldPackages) =>
        heldPackages.Any(heldName =>
            PackageNameMatches(packageName, heldName) ||
            PackageNameMatches(heldName, packageName));

    private static HashSet<string> ReadPackageStateFile(string path)
    {
        if (!File.Exists(path))
            return new HashSet<string>(StringComparer.Ordinal);
        return File.ReadLines(path)
            .Select(line => line.Trim())
            .Where(line => line.Length > 0)
            .ToHashSet(StringComparer.Ordinal);
    }

    private static void WriteDpmAutoInstalled(IEnumerable<string> packages)
        => WritePackageStateFile(AutoInstalledFile, packages);

    private static void WriteHeldPackages(IEnumerable<string> packages)
        => WritePackageStateFile(HeldPackagesFile, packages);

    private static void WritePackageStateFile(string path, IEnumerable<string> packages)
    {
        Directory.CreateDirectory(DpmStateDirectory);
        var temporaryFile = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllLines(temporaryFile, packages.Order(StringComparer.Ordinal));
            File.Move(temporaryFile, path, true);
        }
        finally
        {
            if (File.Exists(temporaryFile))
                File.Delete(temporaryFile);
        }
    }

    private static Dictionary<string, PackageRecord> ResolveDependenciesForOperation(
        IReadOnlyList<PackageRecord> roots,
        IReadOnlyDictionary<string, InstalledPackage> installed)
    {
        const int maxSolutions = 5;
        const int maxAttempts = 64;
        var pendingChoices = new Queue<Dictionary<string, string>>();
        var visitedChoices = new HashSet<string>(StringComparer.Ordinal);
        var solutions = new List<Dictionary<string, PackageRecord>>();
        var solutionSignatures = new HashSet<string>(StringComparer.Ordinal);
        Exception? firstFailure = null;
        var attempts = 0;
        var noChoices = new Dictionary<string, string>(StringComparer.Ordinal);
        var initialDecisions = new List<DependencyDecision>();
        try
        {
            var plan = ResolveDependencies(roots, installed, noChoices, initialDecisions);
            LogDependencyPlan(roots, plan);
            return plan;
        }
        catch (DependencyResolutionException exception)
        {
            firstFailure = exception;
            EnqueueAlternatives(initialDecisions.Append(exception.Decision), noChoices);
        }
        catch (InvalidOperationException exception)
        {
            throw CreateDependencyFailure(exception);
        }

        while (pendingChoices.Count > 0 && attempts++ < maxAttempts && solutions.Count < maxSolutions)
        {
            var choices = pendingChoices.Dequeue();
            var choiceSignature = string.Join("\n", choices.OrderBy(entry => entry.Key, StringComparer.Ordinal)
                .Select(entry => $"{entry.Key}={entry.Value}"));
            if (!visitedChoices.Add(choiceSignature))
                continue;

            var decisions = new List<DependencyDecision>();
            try
            {
                var plan = ResolveDependencies(roots, installed, choices, decisions);
                var signature = string.Join("\n", plan.Values
                    .OrderBy(package => package.Name, StringComparer.Ordinal)
                    .Select(package => $"{package.Name}={package.Version}"));
                if (solutionSignatures.Add(signature))
                    solutions.Add(plan);
                EnqueueAlternatives(decisions, choices);
            }
            catch (DependencyResolutionException exception)
            {
                firstFailure ??= exception;
                EnqueueAlternatives(decisions.Append(exception.Decision), choices);
            }
            catch (InvalidOperationException exception)
            {
                firstFailure ??= exception;
            }

        }

        if (solutions.Count == 0)
            throw CreateDependencyFailure(firstFailure);

        if (solutions.Count == 1)
        {
            LogDependencyPlan(roots, solutions[0]);
            return solutions[0];
        }

        var changesBySolution = solutions
            .Select(solution => CreatePackageChanges(solution, installed))
            .ToList();
        Console.WriteLine($"找到 {solutions.Count} 种依赖解决方案：");
        for (var index = 0; index < solutions.Count; index++)
        {
            Console.WriteLine($"方案 {index + 1}：");
            foreach (var change in changesBySolution[index])
            {
                var versions = change.CurrentVersion is null
                    ? change.TargetVersion
                    : change.TargetVersion is null
                        ? change.CurrentVersion
                        : $"{change.CurrentVersion} -> {change.TargetVersion}";
                Console.WriteLine($"  {change.Name,-36} {versions}");
            }
        }

        if (Confirmation == ConfirmationMode.Yes)
        {
            Console.WriteLine("已指定 -y，自动选择第一个依赖解决方案。");
            LogDependencyPlan(roots, solutions[0]);
            return solutions[0];
        }
        if (Confirmation == ConfirmationMode.No || Console.IsInputRedirected)
        {
            Console.WriteLine(Confirmation == ConfirmationMode.No
                ? "已指定 -n，自动选择第一个方案；稍后将取消操作。"
                : "检测到非交互输入，默认选择第一个方案；后续确认将取消操作。");
            LogDependencyPlan(roots, solutions[0]);
            return solutions[0];
        }

        while (true)
        {
            Console.Write($"选择依赖解决方案 [1-{solutions.Count}]（默认 1，q 取消）：");
            var response = Console.ReadLine()?.Trim();
            if (string.IsNullOrEmpty(response) || response == "1")
                return solutions[0];
            if (response.Equals("q", StringComparison.OrdinalIgnoreCase))
                throw new OperationCanceledException("用户取消了依赖解决方案选择。");
            if (int.TryParse(response, NumberStyles.None, CultureInfo.InvariantCulture, out var selected) &&
                selected >= 1 && selected <= solutions.Count)
            {
                LogDependencyPlan(roots, solutions[selected - 1]);
                return solutions[selected - 1];
            }
            Console.WriteLine("请输入有效的方案编号，或输入 q 取消。");
        }

        static void LogDependencyPlan(
            IReadOnlyList<PackageRecord> requestedRoots,
            IReadOnlyDictionary<string, PackageRecord> resolvedPlan)
        {
            VerboseLog($"依赖方案: {requestedRoots.Count} 个请求包，最终包含 {resolvedPlan.Count} 个包。");
            foreach (var package in resolvedPlan.Values.OrderBy(package => package.Name, StringComparer.Ordinal))
                VerboseLog($"  {package.Name} {package.Version}");
        }

        void EnqueueAlternatives(
            IEnumerable<DependencyDecision> availableDecisions,
            IReadOnlyDictionary<string, string> currentChoices)
        {
            foreach (var decision in availableDecisions)
            foreach (var candidate in decision.Candidates)
            {
                var candidateIdentity = GetDependencyCandidateIdentity(candidate);
                if (currentChoices.TryGetValue(decision.Key, out var current) &&
                    string.Equals(current, candidateIdentity, StringComparison.Ordinal))
                    continue;

                var alternative = new Dictionary<string, string>(currentChoices, StringComparer.Ordinal)
                {
                    [decision.Key] = candidateIdentity
                };
                var signature = string.Join("\n", alternative.OrderBy(entry => entry.Key, StringComparer.Ordinal)
                    .Select(entry => $"{entry.Key}={entry.Value}"));
                if (!visitedChoices.Contains(signature))
                    pendingChoices.Enqueue(alternative);
            }
        }

        static InvalidOperationException CreateDependencyFailure(Exception? failure)
        {
            var reason = failure?.Message ?? "没有找到可行的依赖组合。";
            return new InvalidOperationException(
                $"无法解决软件包依赖：{reason}{Environment.NewLine}" +
                "可选处理方案：1. 检查并启用包含所需软件包/版本的软件源，然后运行 dpm update 重试；" +
                "2. 换用满足依赖的软件包版本或本地 .deb；3. 取消本次操作。");
        }
    }

    private static Dictionary<string, PackageRecord> ResolveDependencies(
        IReadOnlyList<PackageRecord> roots,
        IReadOnlyDictionary<string, InstalledPackage> installed,
        IReadOnlyDictionary<string, string>? dependencyChoices = null,
        List<DependencyDecision>? decisions = null)
    {
        var packages = LoadPackages();
        var availableByName = packages
            .GroupBy(package => package.Name, StringComparer.Ordinal)
            .ToDictionary(group => group.Key, group => group.ToList(), StringComparer.Ordinal);
        var availableByProvide = new Dictionary<string, List<PackageRecord>>(StringComparer.Ordinal);
        foreach (var package in packages)
        foreach (var provide in SplitDependencyExpression(package.Provides, ','))
        {
            var provided = ParseDependencyAlternative(provide);
            if (provided is null) continue;
            if (!availableByProvide.TryGetValue(provided.Name, out var providers))
                availableByProvide[provided.Name] = providers = [];
            providers.Add(package);
        }
        var selected = new Dictionary<string, PackageRecord>(StringComparer.Ordinal);
        var selectedByName = new Dictionary<string, List<PackageRecord>>(StringComparer.Ordinal);
        var selectedByProvide = new Dictionary<string, List<PackageRecord>>(StringComparer.Ordinal);
        var installedIndex = BuildInstalledDependencyIndex(installed);
        var visiting = new HashSet<string>(StringComparer.Ordinal);
        var resolved = new HashSet<string>(StringComparer.Ordinal);
        foreach (var root in roots)
            AddSelected(root);

        foreach (var root in roots)
            ResolvePackage(root);
        return selected;

        void AddSelected(PackageRecord package)
        {
            selected[package.Name] = package;
            AddIndexedPackage(selectedByName, GetPackageBaseName(package.Name), package);
            if (!string.Equals(package.Name, GetPackageBaseName(package.Name), StringComparison.Ordinal))
                AddIndexedPackage(selectedByName, package.Name, package);
            foreach (var provide in SplitDependencyExpression(package.Provides, ','))
            {
                var provided = ParseDependencyAlternative(provide);
                if (provided is not null)
                    AddIndexedPackage(selectedByProvide, provided.Name, package);
            }
        }

        void ResolvePackage(PackageRecord package)
        {
            if (resolved.Contains(package.Name) || !visiting.Add(package.Name))
                return;
            try
            {
                var dependencyGroups = ParseDependencyGroups(package.PreDepends)
                    .Concat(ParseDependencyGroups(package.Depends))
                    .Select(dependency => (Dependency: dependency, Optional: false))
                    .Concat(ParseDependencyGroups(package.Recommends)
                        .Select(dependency => (Dependency: dependency, Optional: true)));

                foreach (var (dependency, optional) in dependencyGroups)
                {
                    var satisfiedBySelected = dependency.Any(alternative =>
                        GetPackageCandidates(selectedByName, selectedByProvide, alternative).Any(candidate =>
                            PackageSatisfies(candidate, alternative)));
                    if (satisfiedBySelected)
                        continue;

                    var satisfiedByInstalled = dependency.Any(alternative =>
                        GetInstalledCandidates(installedIndex, alternative).Any(entry =>
                            !selectedByName.ContainsKey(GetPackageBaseName(entry.Key)) &&
                            InstalledPackageSatisfies(entry.Value, entry.Key, alternative)));
                    if (satisfiedByInstalled)
                    {
                        ExpandInstalledMetapackage(dependency);
                        continue;
                    }

                    var candidateOptions = new List<PackageRecord>();
                    foreach (var alternative in dependency)
                    {
                        var alternatives = new List<PackageRecord>();
                        if (availableByName.TryGetValue(alternative.Name, out var namedPackages))
                            alternatives.AddRange(namedPackages);
                        if (availableByProvide.TryGetValue(alternative.Name, out var providers))
                            alternatives.AddRange(providers);

                        var candidatesForAlternative = alternatives
                            .Where(package => PackageSatisfies(package, alternative))
                            .DistinctBy(package => $"{package.Name}\n{package.Version}\n{package.Filename}")
                            .OrderByDescending(package => package.Version, Comparer<string>.Create(CompareVersions))
                            .ToList();
                        candidateOptions.AddRange(candidatesForAlternative);
                    }
                    candidateOptions = candidateOptions
                        .DistinctBy(GetDependencyCandidateIdentity)
                        .ToList();
                    if (candidateOptions.Count == 0)
                    {
                        if (optional)
                            continue;

                        var expression = string.Join(" | ", dependency.Select(FormatDependency));
                        throw new InvalidOperationException(
                            $"Cannot resolve dependency '{expression}' required by {package.Name} {package.Version}.");
                    }

                    var expressionText = string.Join(" | ", dependency.Select(FormatDependency));
                    var decisionKey = $"{package.Name}={package.Version}:{expressionText}";
                    var decision = new DependencyDecision(
                        decisionKey,
                        expressionText,
                        package.Name,
                        candidateOptions);
                    decisions?.Add(decision);
                    var candidate = dependencyChoices is not null &&
                                    dependencyChoices.TryGetValue(decisionKey, out var selectedIdentity)
                        ? candidateOptions.FirstOrDefault(option =>
                            string.Equals(GetDependencyCandidateIdentity(option), selectedIdentity,
                                StringComparison.Ordinal))
                        : candidateOptions[0];
                    if (candidate is null)
                        throw new DependencyResolutionException(decision);

                    if (selected.TryGetValue(candidate.Name, out var alreadySelected))
                    {
                        if (!dependency.Any(alternative => PackageSatisfies(alreadySelected, alternative)))
                            throw new DependencyResolutionException(decision,
                                $"Conflicting dependency requirements select incompatible versions of {candidate.Name}.");
                    }
                    else
                    {
                        AddSelected(candidate);
                        ResolvePackage(candidate);
                    }
                }
                resolved.Add(package.Name);
            }
            finally
            {
                visiting.Remove(package.Name);
            }
        }

        void ExpandInstalledMetapackage(IReadOnlyList<DependencyAlternative> dependency)
        {
            foreach (var alternative in dependency)
            {
                foreach (var entry in GetInstalledCandidates(installedIndex, alternative))
                {
                    var packageName = GetPackageBaseName(entry.Key);
                    if (selectedByName.ContainsKey(packageName) ||
                        !InstalledPackageSatisfies(entry.Value, entry.Key, alternative) ||
                        !availableByName.TryGetValue(packageName, out var availableVersions))
                        continue;

                    var installedMetapackage = availableVersions.FirstOrDefault(candidate =>
                        candidate.IsMetaPackage &&
                        string.Equals(candidate.Version, entry.Value.Version, StringComparison.Ordinal));
                    if (installedMetapackage is null)
                        continue;

                    ResolvePackage(installedMetapackage);
                    return;
                }
            }
        }
    }

    private static string GetDependencyCandidateIdentity(PackageRecord package) =>
        $"{package.Name}\n{package.Version}\n{package.Filename}";

    private static void AddIndexedPackage(
        IDictionary<string, List<PackageRecord>> index,
        string name,
        PackageRecord package)
    {
        if (!index.TryGetValue(name, out var packages))
            index[name] = packages = [];
        packages.Add(package);
    }

    private static IEnumerable<PackageRecord> GetPackageCandidates(
        IReadOnlyDictionary<string, List<PackageRecord>> byName,
        IReadOnlyDictionary<string, List<PackageRecord>> byProvide,
        DependencyAlternative dependency)
    {
        if (byName.TryGetValue(dependency.Name, out var namedPackages))
        {
            foreach (var package in namedPackages)
                yield return package;
        }
        if (byProvide.TryGetValue(dependency.Name, out var providers))
        {
            foreach (var package in providers)
                yield return package;
        }
    }

    private static IReadOnlyList<PackageRecord> OrderPackagesForInstall(
        IReadOnlyDictionary<string, PackageRecord> plan,
        IReadOnlyDictionary<string, InstalledPackage> installed)
    {
        var dependencies = plan.Values.ToDictionary(
            package => package.Name,
            _ => new HashSet<string>(StringComparer.Ordinal),
            StringComparer.Ordinal);

        foreach (var package in plan.Values)
        foreach (var group in ParseDependencyGroups(package.PreDepends))
        {
            PackageRecord? selectedDependency = null;
            foreach (var alternative in group)
            {
                selectedDependency = plan.Values
                    .Where(candidate => PackageSatisfies(candidate, alternative))
                    .OrderBy(candidate => candidate.Name, StringComparer.Ordinal)
                    .FirstOrDefault();
                if (selectedDependency is not null)
                    break;
            }

            if (selectedDependency is not null)
            {
                dependencies[package.Name].Add(selectedDependency.Name);
                continue;
            }

            var satisfiedByInstalled = group.Any(alternative =>
                installed.Any(entry =>
                    !plan.Values.Any(candidate => PackageNameMatches(entry.Key, candidate.Name)) &&
                    InstalledPackageSatisfies(entry.Value, entry.Key, alternative)));
            if (!satisfiedByInstalled)
            {
                var expression = string.Join(" | ", group.Select(FormatDependency));
                throw new InvalidOperationException(
                    $"Cannot order unresolved pre-dependency '{expression}' required by {package.Name} {package.Version}.");
            }
        }

        var states = new Dictionary<string, byte>(StringComparer.Ordinal);
        var ordered = new List<PackageRecord>(plan.Count);
        foreach (var package in plan.Values.OrderBy(package => package.Name, StringComparer.Ordinal))
            Visit(package);
        return ordered;

        void Visit(PackageRecord package)
        {
            if (states.TryGetValue(package.Name, out var state))
            {
                if (state == 1)
                    throw new InvalidOperationException(
                        $"Circular Pre-Depends detected while ordering package {package.Name}.");
                return;
            }

            states[package.Name] = 1;
            foreach (var dependencyName in dependencies[package.Name].Order(StringComparer.Ordinal))
                Visit(plan[dependencyName]);
            states[package.Name] = 2;
            ordered.Add(package);
        }
    }

    private static List<PackageChange> CreatePackageChanges(
        IReadOnlyDictionary<string, PackageRecord> plan,
        IReadOnlyDictionary<string, InstalledPackage> installed)
    {
        return plan.Values
            .OrderBy(package => package.Name, StringComparer.Ordinal)
            .Select(package =>
            {
                var current = installed.FirstOrDefault(entry => PackageNameMatches(entry.Key, package.Name));
                return new PackageChange(
                    package.Name,
                    current.Key is null ? null : current.Value.Version,
                    package.Version);
            })
            .ToList();
    }

    private static IEnumerable<List<DependencyAlternative>> ParseDependencyGroups(string expression)
    {
        foreach (var group in SplitDependencyExpression(expression, ','))
        {
            var alternatives = SplitDependencyExpression(group, '|')
                .Select(ParseDependencyAlternative)
                .Where(alternative => alternative is not null)
                .Cast<DependencyAlternative>()
                .ToList();
            if (alternatives.Count > 0)
                yield return alternatives;
        }
    }

    private static IEnumerable<string> SplitDependencyExpression(string expression, char separator)
    {
        var start = 0;
        var depth = 0;
        for (var i = 0; i < expression.Length; i++)
        {
            if (expression[i] == '(') depth++;
            else if (expression[i] == ')') depth--;
            else if (expression[i] == separator && depth == 0)
            {
                yield return expression[start..i].Trim();
                start = i + 1;
            }
        }
        if (start < expression.Length)
            yield return expression[start..].Trim();
    }

    private static DependencyAlternative? ParseDependencyAlternative(string expression)
    {
        var value = expression.Trim();
        if (value.Length == 0) return null;
        var versionStart = value.IndexOf('(');
        string? relation = null;
        string? version = null;
        if (versionStart >= 0)
        {
            var versionEnd = value.IndexOf(')', versionStart + 1);
            if (versionEnd < 0 || !string.IsNullOrWhiteSpace(value[(versionEnd + 1)..]))
                throw new InvalidDataException($"Malformed package dependency: {expression}");
            var versionFields = value[(versionStart + 1)..versionEnd]
                .Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (versionFields.Length == 2)
            {
                relation = versionFields[0];
                version = versionFields[1];
            }
            else if (versionFields.Length == 1)
            {
                foreach (var candidate in new[] { "<<", "<=", ">>", ">=", "==", "=", "<", ">" })
                {
                    if (!versionFields[0].StartsWith(candidate, StringComparison.Ordinal) ||
                        versionFields[0].Length == candidate.Length)
                        continue;
                    relation = candidate;
                    version = versionFields[0][candidate.Length..];
                    break;
                }
            }
            if (relation is null || version is null ||
                relation is not ("=" or "==" or "<<" or "<" or "<=" or ">>" or ">" or ">="))
                throw new InvalidDataException($"Malformed package version constraint: {expression}");
            value = value[..versionStart].Trim();
        }

        var qualifier = value.IndexOf(':');
        var name = qualifier >= 0 ? value[..qualifier] : value;
        if (name.Length == 0 || name.Any(character =>
                !char.IsAsciiLetterOrDigit(character) && character is not ('+' or '-' or '.')))
            throw new InvalidDataException($"Malformed package dependency: {expression}");
        return new DependencyAlternative(name, relation, version);
    }

    private static bool PackageSatisfies(PackageRecord package, DependencyAlternative dependency)
    {
        if (PackageNameMatches(package.Name, dependency.Name) &&
            VersionSatisfies(package.Version, dependency))
            return true;

        foreach (var provide in SplitDependencyExpression(package.Provides, ','))
        {
            var provided = ParseDependencyAlternative(provide);
            if (provided is null || !PackageNameMatches(provided.Name, dependency.Name))
                continue;
            if (dependency.Relation is null)
                return true;
            if (provided.Version is not null && VersionSatisfies(provided.Version, dependency))
                return true;
        }
        return false;
    }

    private static bool InstalledProvides(string provides, DependencyAlternative dependency)
    {
        foreach (var provide in SplitDependencyExpression(provides, ','))
        {
            var provided = ParseDependencyAlternative(provide);
            if (provided is null || !PackageNameMatches(provided.Name, dependency.Name))
                continue;
            if (dependency.Relation is null)
                return true;
            if (provided.Version is not null && VersionSatisfies(provided.Version, dependency))
                return true;
        }
        return false;
    }

    private static bool VersionSatisfies(string version, DependencyAlternative dependency)
    {
        if (dependency.Relation is null || dependency.Version is null)
            return true;
        var comparison = CompareVersions(version, dependency.Version);
        return dependency.Relation switch
        {
            "=" or "==" => comparison == 0,
            "<<" or "<" => comparison < 0,
            "<=" => comparison <= 0,
            ">>" or ">" => comparison > 0,
            ">=" => comparison >= 0,
            _ => throw new InvalidDataException($"Unsupported Debian version relation '{dependency.Relation}'.")
        };
    }

    private static string FormatDependency(DependencyAlternative dependency) =>
        dependency.Relation is null || dependency.Version is null
            ? dependency.Name
            : $"{dependency.Name} ({dependency.Relation} {dependency.Version})";

    private static bool IsVersionGreater(string candidate, string current)
        => CompareVersions(candidate, current) > 0;

    private static bool ConfirmPackageChanges(string action, IReadOnlyList<PackageChange> changes)
    {
        Console.WriteLine($"下列软件包将会{action}：");
        foreach (var change in changes)
        {
            var versions = change.CurrentVersion is null
                ? change.TargetVersion
                : change.TargetVersion is null
                    ? change.CurrentVersion
                    : $"{change.CurrentVersion} -> {change.TargetVersion}";
            var reason = change.Reason is null ? "" : $" ({change.Reason})";
            Console.WriteLine($"  {change.Name,-36} {versions}{reason}");
        }
        Console.WriteLine($"共 {changes.Count} 个软件包。");

        return ConfirmAction("是否继续？[y/N] ");
    }

    private static void PrintRemovalPackageNames(IEnumerable<string> packageNames, bool purge)
    {
        Console.WriteLine($"下列软件包将会{(purge ? "彻底清除" : "卸载")}：");
        foreach (var packageName in packageNames.Order(StringComparer.Ordinal))
            Console.WriteLine($"  {packageName}");
    }

    private static bool ConfirmForceRemoval()
    {
        Console.Write("确认操作吗？[y/N] ");
        if (Console.IsInputRedirected)
        {
            Console.WriteLine("检测到非交互输入，默认取消操作。");
            return false;
        }

        var response = Console.ReadLine()?.Trim();
        if (response is "y" or "Y" or "yes" or "YES" or "是")
            return true;
        Console.WriteLine("已取消。");
        return false;
    }

    private static bool ConfirmAction(string prompt)
    {
        if (Confirmation == ConfirmationMode.Yes)
        {
            Console.WriteLine("已指定 -y，自动确认。");
            return true;
        }
        if (Confirmation == ConfirmationMode.No)
        {
            Console.WriteLine("已指定 -n，自动取消。");
            return false;
        }
        if (Console.IsInputRedirected)
        {
            Console.WriteLine("检测到非交互输入，默认取消操作。");
            return false;
        }

        Console.Write(prompt);
        var response = Console.ReadLine()?.Trim();
        if (response is "y" or "Y" or "yes" or "YES" or "是")
            return true;
        Console.WriteLine("已取消。");
        return false;
    }

    private static async Task DownloadAsync(string packageName)
    {
        var candidates = SelectCandidates(packageName);
        if (candidates.Count == 0)
            throw new InvalidOperationException($"Package '{packageName}' was not found in the package indexes.");
        var files = await DownloadPackagesAsync(candidates);
        foreach (var file in files)
            Console.WriteLine($"已下载: {file}");
    }

    private static void ClearPackageCache()
    {
        var cachedPackages = Directory.EnumerateFiles(PackageDirectory, "*.deb", SearchOption.TopDirectoryOnly)
            .Select(path => new FileInfo(path))
            .ToList();
        var totalBytes = cachedPackages.Sum(file => file.Length);
        Console.WriteLine($"将清理 {cachedPackages.Count} 个已下载软件包，释放 {FormatBytes(totalBytes)}。");
        if (!ConfirmAction("是否继续？[y/N] "))
            return;

        foreach (var file in cachedPackages)
            file.Delete();
        Console.WriteLine($"已清理软件包缓存，共删除 {cachedPackages.Count} 个文件。");
    }

    private static string FormatBytes(long bytes)
    {
        string[] units = ["B", "KB", "MB", "GB", "TB"];
        var size = (double)bytes;
        var unit = 0;
        while (size >= 1024 && unit < units.Length - 1)
        {
            size /= 1024;
            unit++;
        }
        return $"{size:0.##} {units[unit]}";
    }

    private static async Task<List<string>> DownloadPackagesAsync(IEnumerable<PackageRecord> packages)
    {
        var packageList = packages.ToList();
        var cachedFiles = new Dictionary<PackageRecord, string>();
        var pending = new List<PackageRecord>();
        foreach (var package in packageList)
        {
            if (package.LocalPath is not null)
            {
                if (!File.Exists(package.LocalPath))
                    throw new FileNotFoundException($"Local package file was not found: {package.LocalPath}");
                cachedFiles[package] = package.LocalPath;
                continue;
            }

            var destination = GetPackageCachePath(package);
            if (File.Exists(destination) && await HasHashAsync(destination, package.Sha256))
            {
                VerboseLog($"使用已验证的软件包缓存: {package.Name} {package.Version} ({destination})");
                cachedFiles[package] = destination;
            }
            else
                pending.Add(package);
        }

        var progress = pending.Count == 0 ? null : new PackageDownloadProgress(pending);
        foreach (var package in pending)
            cachedFiles[package] = await DownloadPackageAsync(package, progress);

        return packageList.Select(package => cachedFiles[package]).ToList();
    }

    private static async Task<string> DownloadPackageAsync(
        PackageRecord package,
        PackageDownloadProgress? progress = null)
    {
        var destination = GetPackageCachePath(package);
        if (File.Exists(destination) && await HasHashAsync(destination, package.Sha256))
        {
            VerboseLog($"使用已验证的软件包缓存: {package.Name} {package.Version} ({destination})");
            return destination;
        }

        var temp = destination + "." + Guid.NewGuid().ToString("N") + ".part";
        try
        {
            var relative = GetPackageRelativePath(package);
            var uri = new Uri(EnsureTrailingSlash(package.RepositoryUri) + relative);
            var downloadedBytes = await DownloadPackageWithProgressAsync(uri, temp, package, progress);
            if (!await HasHashAsync(temp, package.Sha256))
                throw new InvalidDataException($"SHA256 mismatch for package {package.Name}; downloaded file was rejected.");
            VerboseLog($"软件包 SHA256 验证成功: {package.Name} {package.Version} ({package.Sha256})");
            File.Move(temp, destination, true);
            progress?.CompletePackage(downloadedBytes);
            return destination;
        }
        finally
        {
            if (File.Exists(temp)) File.Delete(temp);
        }
    }

    private static string GetPackageCachePath(PackageRecord package)
    {
        var relative = GetPackageRelativePath(package);
        return Path.Combine(PackageDirectory, Path.GetFileName(relative));
    }

    private static string GetPackageRelativePath(PackageRecord package)
    {
        if (string.IsNullOrWhiteSpace(package.Filename) || string.IsNullOrWhiteSpace(package.Sha256))
            throw new InvalidDataException($"Package {package.Name} is missing its filename or SHA256.");
        var relative = package.Filename.Replace('\\', '/');
        if (relative.StartsWith("./", StringComparison.Ordinal))
            relative = relative[2..];
        if (relative.StartsWith('/') || relative.Split('/').Any(part => part is "" or "." or ".."))
            throw new InvalidDataException($"Unsafe package path in index for {package.Name}.");
        return relative;
    }

    private static async Task<long> DownloadPackageWithProgressAsync(
        Uri uri,
        string path,
        PackageRecord package,
        PackageDownloadProgress? progress)
    {
        VerboseLog($"下载软件包 {package.Name} {package.Version}: {uri}");
        using var response = await Http.GetAsync(uri, HttpCompletionOption.ResponseHeadersRead);
        VerboseLog($"HTTP 响应: {(int)response.StatusCode} {response.ReasonPhrase} ({uri})");
        if (!response.IsSuccessStatusCode)
            throw new HttpRequestException($"Download failed for {uri}: HTTP {(int)response.StatusCode} {response.ReasonPhrase}.");

        var totalBytes = response.Content.Headers.ContentLength;
        await using var input = await response.Content.ReadAsStreamAsync();
        await using var output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 81920, true);
        var buffer = new byte[81920];
        long downloaded = 0;
        var stopwatch = Stopwatch.StartNew();
        var lastUpdate = TimeSpan.Zero;
        progress?.StartPackage(package, totalBytes);
        RenderDownloadProgress(package.Name, downloaded, totalBytes, stopwatch.Elapsed, progress, totalBytes is 0);

        while (true)
        {
            var read = await input.ReadAsync(buffer);
            if (read == 0) break;
            await output.WriteAsync(buffer.AsMemory(0, read));
            downloaded += read;
            if (stopwatch.Elapsed - lastUpdate >= TimeSpan.FromMilliseconds(200))
            {
                RenderDownloadProgress(package.Name, downloaded, totalBytes, stopwatch.Elapsed, progress);
                lastUpdate = stopwatch.Elapsed;
            }
        }

        await output.FlushAsync();
        stopwatch.Stop();
        RenderDownloadProgress(package.Name, downloaded, totalBytes, stopwatch.Elapsed, progress, true);
        VerboseLog($"软件包下载完成: {package.Name} {package.Version}，{downloaded} 字节，耗时 {stopwatch.Elapsed.TotalSeconds:0.0} 秒");
        return downloaded;
    }

    private static void RenderDownloadProgress(
        string packageName,
        long downloadedBytes,
        long? totalBytes,
        TimeSpan elapsed,
        PackageDownloadProgress? progress,
        bool complete = false)
    {
        var packageMessage = FormatPackageDownloadProgress(packageName, downloadedBytes, totalBytes, elapsed, complete);
        if (progress is null)
            WriteProgressLine(packageMessage, complete);
        else
            progress.Render(packageMessage, downloadedBytes);
    }

    private static string FormatPackageDownloadProgress(
        string packageName,
        long downloadedBytes,
        long? totalBytes,
        TimeSpan elapsed,
        bool complete)
    {
        var percent = totalBytes is > 0
            ? Math.Clamp((int)(downloadedBytes * 100L / totalBytes.Value), 0, complete ? 100 : 99)
            : complete ? 100 : 0;
        const int width = 16;
        var filled = percent * width / 100;
        var bar = new string('#', filled) + new string(' ', width - filled);
        var seconds = elapsed.TotalSeconds;
        var speed = seconds > 0 ? downloadedBytes / seconds / 1_000_000d : 0d;
        var remaining = totalBytes is > 0 && speed > 0
            ? $"{Math.Ceiling(Math.Max(0, totalBytes.Value - downloadedBytes) / (speed * 1_000_000d)):0}s"
            : totalBytes is > 0 ? "--" : "?";
        return $"{packageName} {speed:0.00} MB/s [{bar}] {percent}% {remaining}";
    }

    private static void WriteProgressLine(string message, bool complete)
    {
        if (Console.IsOutputRedirected)
            Console.WriteLine(message);
        else
            Console.Write($"\r{message}\u001b[K");
        if (complete)
            Console.WriteLine();
    }

    private static PackageRecord? SelectCandidate(string name) =>
        SelectNewest(LoadPackages().Where(p => PackageNameMatches(p.Name, name)));

    private static List<PackageRecord> SelectCandidates(string pattern) =>
        LoadPackages()
            .Where(package => MatchesPackageName(package.Name, pattern))
            .GroupBy(package => package.Name, StringComparer.Ordinal)
            .Select(group => SelectNewest(group)!)
            .OrderBy(package => package.Name, StringComparer.Ordinal)
            .ToList();

    private static PackageRecord? SelectNewest(IEnumerable<PackageRecord> packages)
    {
        PackageRecord? selected = null;
        foreach (var package in packages)
        {
            if (selected is null || CompareVersions(package.Version, selected.Version) > 0)
                selected = package;
        }
        return selected;
    }

    private static int CompareVersions(string left, string right)
    {
        var leftEpochEnd = left.IndexOf(':');
        var rightEpochEnd = right.IndexOf(':');
        var leftEpoch = leftEpochEnd < 0 ? "0" : left[..leftEpochEnd];
        var rightEpoch = rightEpochEnd < 0 ? "0" : right[..rightEpochEnd];
        if (!IsAsciiDigits(leftEpoch) || !IsAsciiDigits(rightEpoch))
            throw new InvalidDataException($"Invalid Debian package version: {left} or {right}.");

        var epochComparison = CompareNumericStrings(leftEpoch, rightEpoch);
        if (epochComparison != 0)
            return epochComparison;

        var leftUpstream = leftEpochEnd < 0 ? left : left[(leftEpochEnd + 1)..];
        var rightUpstream = rightEpochEnd < 0 ? right : right[(rightEpochEnd + 1)..];
        var leftRevisionEnd = leftUpstream.LastIndexOf('-');
        var rightRevisionEnd = rightUpstream.LastIndexOf('-');
        var leftRevision = leftRevisionEnd < 0 ? "0" : leftUpstream[(leftRevisionEnd + 1)..];
        var rightRevision = rightRevisionEnd < 0 ? "0" : rightUpstream[(rightRevisionEnd + 1)..];
        var leftVersion = leftRevisionEnd < 0 ? leftUpstream : leftUpstream[..leftRevisionEnd];
        var rightVersion = rightRevisionEnd < 0 ? rightUpstream : rightUpstream[..rightRevisionEnd];

        var upstreamComparison = CompareVersionPart(leftVersion, rightVersion);
        return upstreamComparison != 0
            ? upstreamComparison
            : CompareVersionPart(leftRevision, rightRevision);
    }

    private static List<PackageRecord> LoadPackages()
    {
        if (PackageCache is not null)
            return PackageCache;
        var result = new List<PackageRecord>();
        if (!Directory.Exists(IndexDirectory))
            return PackageCache = result;
        foreach (var index in Directory.EnumerateFiles(IndexDirectory, "*.Packages", SearchOption.AllDirectories))
        {
            var sourceFile = Path.ChangeExtension(index, ".source");
            if (!File.Exists(sourceFile)) continue;
            var sourceUri = File.ReadAllText(sourceFile).Trim();
            foreach (var fields in ParseParagraphs(File.ReadAllText(index)))
            {
                if (!fields.TryGetValue("Package", out var name) ||
                    !fields.TryGetValue("Version", out var version) ||
                    !fields.TryGetValue("Filename", out var filename))
                    continue;
                fields.TryGetValue("SHA256", out var hash);
                var size = fields.TryGetValue("Size", out var sizeText) &&
                           long.TryParse(sizeText, NumberStyles.None, CultureInfo.InvariantCulture, out var parsedSize) &&
                           parsedSize >= 0
                    ? parsedSize
                    : (long?)null;
                fields.TryGetValue("Description", out var description);
                fields.TryGetValue("Pre-Depends", out var preDepends);
                fields.TryGetValue("Depends", out var depends);
                fields.TryGetValue("Provides", out var provides);
                fields.TryGetValue("Recommends", out var recommends);
                fields.TryGetValue("Conflicts", out var conflicts);
                fields.TryGetValue("Breaks", out var breaks);
                fields.TryGetValue("Section", out var section);
                fields.TryGetValue("Tag", out var tags);
                var isMetaPackage = string.Equals(section, "metapackages", StringComparison.OrdinalIgnoreCase) ||
                                    (tags ?? "").Split([',', ' ', '\t', '\r', '\n'],
                                        StringSplitOptions.RemoveEmptyEntries)
                                    .Contains("role::metapackage", StringComparer.OrdinalIgnoreCase);
                result.Add(new PackageRecord(name, version, filename, hash ?? "", description ?? "",
                    sourceUri, preDepends ?? "", depends ?? "", provides ?? "", recommends ?? "",
                    conflicts ?? "", breaks ?? "", isMetaPackage, size));
            }
        }
        return PackageCache = result;
    }

    private static bool IsAsciiDigits(string value) =>
        value.Length > 0 && value.All(character => character is >= '0' and <= '9');

    private static int CompareNumericStrings(string left, string right)
    {
        left = left.TrimStart('0');
        right = right.TrimStart('0');
        var lengthComparison = left.Length.CompareTo(right.Length);
        return lengthComparison != 0
            ? lengthComparison
            : string.Compare(left, right, StringComparison.Ordinal);
    }

    private static int CompareVersionPart(string left, string right)
    {
        var leftIndex = 0;
        var rightIndex = 0;
        while (leftIndex < left.Length || rightIndex < right.Length)
        {
            while ((leftIndex < left.Length && !IsAsciiDigit(left[leftIndex])) ||
                   (rightIndex < right.Length && !IsAsciiDigit(right[rightIndex])))
            {
                var leftIsNonDigit = leftIndex < left.Length && !IsAsciiDigit(left[leftIndex]);
                var rightIsNonDigit = rightIndex < right.Length && !IsAsciiDigit(right[rightIndex]);
                var leftOrder = leftIsNonDigit ? VersionCharacterOrder(left[leftIndex]) : 0;
                var rightOrder = rightIsNonDigit ? VersionCharacterOrder(right[rightIndex]) : 0;
                if (leftOrder != rightOrder)
                    return leftOrder.CompareTo(rightOrder);
                if (leftIsNonDigit) leftIndex++;
                if (rightIsNonDigit) rightIndex++;
            }

            while (leftIndex < left.Length && left[leftIndex] == '0') leftIndex++;
            while (rightIndex < right.Length && right[rightIndex] == '0') rightIndex++;

            var leftDigitStart = leftIndex;
            var rightDigitStart = rightIndex;
            while (leftIndex < left.Length && IsAsciiDigit(left[leftIndex])) leftIndex++;
            while (rightIndex < right.Length && IsAsciiDigit(right[rightIndex])) rightIndex++;
            var leftDigitLength = leftIndex - leftDigitStart;
            var rightDigitLength = rightIndex - rightDigitStart;
            var digitLengthComparison = leftDigitLength.CompareTo(rightDigitLength);
            if (digitLengthComparison != 0)
                return digitLengthComparison;
            if (leftDigitLength > 0)
            {
                var digitComparison = string.Compare(
                    left, leftDigitStart, right, rightDigitStart, leftDigitLength,
                    StringComparison.Ordinal);
                if (digitComparison != 0)
                    return digitComparison;
            }
        }

        return 0;
    }

    private static bool IsAsciiDigit(char character) => character is >= '0' and <= '9';

    private static int VersionCharacterOrder(char character)
    {
        if (character == '~') return -1;
        if (character == '\0') return 0;
        if (char.IsAsciiLetter(character)) return character;
        return character + 256;
    }

    private static IEnumerable<Dictionary<string, string>> ParseParagraphs(string text)
    {
        var fields = new Dictionary<string, string>(StringComparer.Ordinal);
        string? current = null;
        foreach (var raw in text.Split('\n'))
        {
            var line = raw.TrimEnd('\r');
            if (line.Length == 0)
            {
                if (fields.Count > 0) yield return fields;
                fields = new Dictionary<string, string>(StringComparer.Ordinal);
                current = null;
            }
            else if (char.IsWhiteSpace(line[0]) && current is not null)
                fields[current] += "\n" + line.TrimStart();
            else
            {
                var colon = line.IndexOf(':');
                if (colon <= 0) continue;
                current = line[..colon];
                fields[current] = line[(colon + 1)..].Trim();
            }
        }
        if (fields.Count > 0) yield return fields;
    }

    private static void Search(string term)
    {
        var matches = LoadPackages()
            .Where(p => (HasWildcard(term)
                            ? MatchesPackageName(p.Name, term)
                            : p.Name.Contains(term, StringComparison.OrdinalIgnoreCase)) ||
                        p.Description.Contains(term, StringComparison.OrdinalIgnoreCase))
            .GroupBy(p => p.Name, StringComparer.Ordinal)
            .Select(group => SelectNewest(group)!)
            .OrderBy(p => p.Name, StringComparer.Ordinal)
            .Take(200)
            .ToList();
        foreach (var package in matches)
            Console.WriteLine($"{package.Name,-36} {package.Version,-18} {package.Description.Split('\n')[0]}");
        Console.WriteLine($"找到 {matches.Count} 个软件包。");
    }

    private static async Task<Dictionary<string, InstalledPackage>> GetInstalledAsync()
    {
        var installed = await GetSystemInstalledAsync();
        foreach (var package in ReadDpmPackages().Where(package => package.Status == "installed"))
        {
            if (installed.Keys.Any(name => PackageNameMatches(name, package.Name)))
                continue;
            installed[package.Name] = new InstalledPackage(
                package.Version,
                package.Provides,
                package.PreDepends,
                package.Depends,
                package.Recommends,
                true,
                package);
        }
        return installed;
    }

    private static async Task<Dictionary<string, InstalledPackage>> GetSystemInstalledAsync()
    {
        var result = await RunProcessAsync("dpkg-query",
            ["-W", "-f=${binary:Package}\\t${Version}\\t${db:Status-Status}\\t${Provides}\\t${Pre-Depends}\\t${Depends}\\t${Recommends}\\n"]);
        if (result.ExitCode != 0) throw new InvalidOperationException("Could not query installed packages.");
        var installed = new Dictionary<string, InstalledPackage>(StringComparer.Ordinal);
        foreach (var line in result.Output.Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            var fields = line.Split('\t', 7);
            if (fields.Length == 7 && fields[2] == "installed")
                installed[fields[0]] = new InstalledPackage(fields[1], fields[3], fields[4], fields[5], fields[6]);
        }
        return installed;
    }

    private static async Task<List<string>> GetSystemConfigFilesAsync()
    {
        var result = await RunProcessAsync(
            "dpkg-query",
            ["-W", "-f=${binary:Package}\\t${db:Status-Status}\\n"]);
        if (result.ExitCode != 0)
            throw new InvalidOperationException("Could not query system package configuration state.");
        return result.Output.Split('\n', StringSplitOptions.RemoveEmptyEntries)
            .Select(line => line.Split('\t', 2))
            .Where(fields => fields.Length == 2 && fields[1] == "config-files")
            .Select(fields => fields[0])
            .ToList();
    }

    private static async Task<List<string>> GetSystemManagedPackageNamesAsync()
    {
        var result = await RunProcessAsync(
            "dpkg-query",
            ["-W", "-f=${binary:Package}\\t${db:Status-Status}\\n"]);
        if (result.ExitCode != 0)
            throw new InvalidOperationException("Could not query system package ownership.");
        return result.Output.Split('\n', StringSplitOptions.RemoveEmptyEntries)
            .Select(line => line.Split('\t', 2))
            .Where(fields => fields.Length == 2 && fields[1] != "not-installed")
            .Select(fields => fields[0])
            .ToList();
    }

    private static async Task RunDpkgAsync(
        IReadOnlyList<string> arguments,
        int expectedPackageCount = 0,
        bool showProgress = false,
        IReadOnlySet<string>? progressPackages = null,
        Action<string>? onPackageCompleted = null,
        Action<string>? onPackageStarted = null)
    {
        VerboseLog($"执行 dpkg: {string.Join(' ', arguments.Select(FormatLogArgument))}");
        var start = new ProcessStartInfo("dpkg")
        {
            UseShellExecute = false,
            RedirectStandardOutput = showProgress,
            RedirectStandardError = showProgress
        };
        if (showProgress)
            start.ArgumentList.Add("--status-fd=2");
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        using var process = Process.Start(start) ?? throw new InvalidOperationException("Could not start dpkg.");
        var outputTask = showProgress ? process.StandardOutput.ReadToEndAsync() : null;
        var errorOutput = showProgress
            ? await ReadDpkgProgressAsync(
                process, expectedPackageCount, progressPackages, onPackageCompleted, onPackageStarted)
            : "";
        await process.WaitForExitAsync();
        if (outputTask is not null)
            await outputTask;
        if (showProgress && onPackageCompleted is null && process.ExitCode == 0)
            RenderDpkgProgress(expectedPackageCount, expectedPackageCount, null, "完成", true);
        else if (showProgress && onPackageCompleted is null && !Console.IsOutputRedirected)
            Console.WriteLine();
        if (process.ExitCode != 0)
        {
            var detail = string.Join(' ', errorOutput.Split('\n', StringSplitOptions.RemoveEmptyEntries)
                .Select(line => line.Trim())
                .Where(line => line.Length > 0));
            var message = $"dpkg 执行失败，退出码 {process.ExitCode}.";
            if (detail.Length > 0) message += $" 详情: {detail}";
            throw new InvalidOperationException(message);
        }
        VerboseLog("dpkg 执行成功。");
    }

    private static async Task<string> ReadDpkgProgressAsync(
        Process process,
        int totalPackages,
        IReadOnlySet<string>? progressPackages,
        Action<string>? onPackageCompleted = null,
        Action<string>? onPackageStarted = null)
    {
        var completed = new HashSet<string>(StringComparer.Ordinal);
        var diagnostics = new StringBuilder();
        string? currentPackage = null;
        string? currentStage = null;

        while (await process.StandardError.ReadLineAsync() is { } line)
        {
            if (line.StartsWith("processing: ", StringComparison.Ordinal))
            {
                var fields = line["processing: ".Length..].Split(':', 2);
                if (fields.Length != 2)
                    continue;

                currentStage = fields[0].Trim();
                currentPackage = fields[1].Trim();
                if (currentStage is not ("install" or "configure" or "remove" or "purge") ||
                    !IsExpectedProgressPackage(currentPackage))
                    continue;

                VerboseLog($"dpkg 阶段: {currentStage} {currentPackage}");
                if (onPackageStarted is not null)
                    onPackageStarted(currentPackage);
                else if (onPackageCompleted is null)
                    RenderDpkgProgress(completed.Count, totalPackages, currentPackage, currentStage);
            }
            else if (line.StartsWith("status: ", StringComparison.Ordinal))
            {
                var fields = line["status: ".Length..].Split(':', 2);
                if (fields.Length == 2)
                {
                    var package = fields[0].Trim();
                    var status = fields[1].Trim();
                    var isCurrentPackage = string.Equals(package, currentPackage, StringComparison.Ordinal);
                    var isExpectedPackage = IsExpectedProgressPackage(package);
                    var isCompleted = currentStage switch
                    {
                        "install" or "configure" => status == "installed",
                        "remove" => status is "config-files" or "not-installed",
                        "purge" => status == "not-installed",
                        _ => false
                    };
                    if (isCurrentPackage && isExpectedPackage && isCompleted &&
                        completed.Add(package))
                    {
                        VerboseLog($"dpkg 状态: {package} {status}");
                        currentPackage = package;
                        if (onPackageCompleted is null)
                            RenderDpkgProgress(completed.Count, totalPackages, currentPackage, currentStage);
                        else
                            onPackageCompleted(package);
                    }
                }
            }
            else
            {
                diagnostics.AppendLine(line);
                VerboseLog($"dpkg: {line}");
            }
        }
        return diagnostics.ToString();

        bool IsExpectedProgressPackage(string package) =>
            progressPackages is null ||
            progressPackages.Any(expected =>
                PackageNameMatches(package, expected) || PackageNameMatches(expected, package));
    }

    private static void RenderDpkgProgress(
        int completed,
        int total,
        string? package,
        string? stage,
        bool forceComplete = false)
    {
        if (total <= 0) return;
        var percent = forceComplete ? 100 : Math.Clamp(completed * 100 / total, 0, 99);
        const int width = 16;
        var filled = percent * width / 100;
        var bar = new string('#', filled) + new string('-', width - filled);
        var action = stage switch
        {
            "install" or "configure" => "安装",
            "remove" => "卸载",
            "purge" => "清除",
            "完成" => "完成",
            _ => "处理"
        };
        var detail = string.IsNullOrWhiteSpace(package) ? "" : $" {package}";
        var message = $"{action} [{bar}] {percent,3}% {completed}/{total}{detail}";
        if (Console.IsOutputRedirected)
        {
            if (forceComplete)
                Console.WriteLine($"完成 ({total}/{total})");
        }
        else
            Console.Write($"\r{message}\u001b[K");

        if (forceComplete || percent == 100)
            Console.WriteLine();
    }

    private sealed class PackageOperationProgress(IReadOnlyList<string> packages, string action)
    {
        private readonly HashSet<string> _completed = new(StringComparer.Ordinal);
        private bool _finished;
        private string? _currentPackage;

        public void Start() => Draw(false);

        public void SetCurrentPackage(string packageName)
        {
            _currentPackage = FindPackageName(packageName) ?? packageName;
            Draw(false);
        }

        public void SetStage(string packageName, string stage)
        {
            _currentPackage = $"{FindPackageName(packageName) ?? packageName} {stage}";
            Draw(false);
        }

        public void SetStage(string stage)
        {
            _currentPackage = stage;
            Draw(false);
        }

        public void CompletePackage(string packageName)
        {
            var package = FindPackageName(packageName);
            if (package is null || !_completed.Add(package))
                return;
            _currentPackage = package;
            Draw(false);
        }

        public void Complete()
        {
            _finished = true;
            _currentPackage = null;
            Draw(true);
        }

        public void End()
        {
            if (!_finished && !Console.IsOutputRedirected)
                Console.WriteLine();
        }

        private void Draw(bool complete)
        {
            var total = packages.Count;
            if (total == 0)
                return;
            var completed = _completed.Count;
            var percent = complete ? 100 : Math.Min(99, completed * 100 / total);
            const int width = 20;
            var filled = percent * width / 100;
            var bar = new string('#', filled) + new string('-', width - filled);
            var detail = _currentPackage is null ? "" : $" {_currentPackage}";
            var message = $"{action} [{bar}] [{completed}/{total}] {percent}%{detail}";
            if (Console.IsOutputRedirected)
                Console.WriteLine(message);
            else
                Console.Write($"\r{message}\u001b[K");
            if (complete)
                Console.WriteLine();
        }

        private string? FindPackageName(string packageName) =>
            packages.FirstOrDefault(expected =>
                PackageNameMatches(expected, packageName) ||
                PackageNameMatches(packageName, expected));
    }

    private static async Task DecompressAsync(string command, IReadOnlyList<string> arguments, string destination)
    {
        using var output = File.Create(destination);
        var start = new ProcessStartInfo(command) { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false };
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        using var process = Process.Start(start) ?? throw new InvalidOperationException($"Could not start {command}.");
        var stderrTask = process.StandardError.ReadToEndAsync();
        await process.StandardOutput.BaseStream.CopyToAsync(output);
        await process.WaitForExitAsync();
        var stderr = await stderrTask;
        if (process.ExitCode != 0) throw new InvalidDataException($"{command} failed: {stderr}");
    }

    private static async Task<ProcessResult> RunProcessAsync(
        string command,
        IReadOnlyList<string> arguments,
        CancellationToken cancellationToken = default)
    {
        VerboseLog($"执行子进程: {command} {string.Join(' ', arguments.Select(FormatLogArgument))}");
        var start = new ProcessStartInfo(command) { RedirectStandardOutput = true, RedirectStandardError = true, UseShellExecute = false };
        foreach (var argument in arguments) start.ArgumentList.Add(argument);
        using var process = Process.Start(start) ?? throw new InvalidOperationException($"Could not start {command}.");
        var outputTask = process.StandardOutput.ReadToEndAsync();
        var errorTask = process.StandardError.ReadToEndAsync();
        try
        {
            await process.WaitForExitAsync(cancellationToken);
        }
        catch (OperationCanceledException)
        {
            if (!process.HasExited)
            {
                try
                {
                    process.Kill(true);
                }
                catch (InvalidOperationException) when (process.HasExited)
                {
                }
            }
            await process.WaitForExitAsync();
            await Task.WhenAll(outputTask, errorTask);
            throw;
        }
        var output = await outputTask;
        var error = await errorTask;
        VerboseLog($"子进程结束: {command}，退出码 {process.ExitCode}");
        VerboseLogOutput($"{command} stdout", output);
        VerboseLogOutput($"{command} stderr", error);
        return new ProcessResult(process.ExitCode, output, error);
    }

    private static string FormatLogArgument(string argument) =>
        "\"" + argument.Replace("\\", "\\\\", StringComparison.Ordinal)
            .Replace("\"", "\\\"", StringComparison.Ordinal) + "\"";

    private static async Task DownloadToFileAsync(
        Uri uri,
        string path,
        CancellationToken cancellationToken = default)
    {
        VerboseLog($"HTTP 下载: {uri}");
        using var response = await Http.GetAsync(
            uri, HttpCompletionOption.ResponseHeadersRead, cancellationToken);
        VerboseLog($"HTTP 响应: {(int)response.StatusCode} {response.ReasonPhrase} ({uri})");
        if (!response.IsSuccessStatusCode)
            throw new HttpRequestException($"Download failed for {uri}: HTTP {(int)response.StatusCode} {response.ReasonPhrase}.");
        await using var input = await response.Content.ReadAsStreamAsync(cancellationToken);
        await using var output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 81920, true);
        await input.CopyToAsync(output, cancellationToken);
        VerboseLog($"HTTP 下载完成: {path} ({output.Length} 字节)");
    }

    private static async Task<bool> TryDownloadToFileAsync(
        Uri uri,
        string path,
        CancellationToken cancellationToken = default)
    {
        VerboseLog($"HTTP 尝试下载: {uri}");
        using var response = await Http.GetAsync(
            uri, HttpCompletionOption.ResponseHeadersRead, cancellationToken);
        if (response.StatusCode == System.Net.HttpStatusCode.NotFound)
        {
            VerboseLog($"HTTP 资源不存在: {uri}");
            return false;
        }
        VerboseLog($"HTTP 响应: {(int)response.StatusCode} {response.ReasonPhrase} ({uri})");
        if (!response.IsSuccessStatusCode)
            throw new HttpRequestException($"Download failed for {uri}: HTTP {(int)response.StatusCode} {response.ReasonPhrase}.");
        await using var input = await response.Content.ReadAsStreamAsync(cancellationToken);
        await using var output = new FileStream(path, FileMode.Create, FileAccess.Write, FileShare.None, 81920, true);
        await input.CopyToAsync(output, cancellationToken);
        VerboseLog($"HTTP 下载完成: {path} ({output.Length} 字节)");
        return true;
    }

    private static async Task<bool> HasHashAsync(string path, string expected)
    {
        await using var stream = File.OpenRead(path);
        var actual = Convert.ToHexString(await SHA256.HashDataAsync(stream)).ToLowerInvariant();
        return CryptographicOperations.FixedTimeEquals(Encoding.ASCII.GetBytes(actual), Encoding.ASCII.GetBytes(expected.ToLowerInvariant()));
    }

    private static Dictionary<string, string> LoadTranslations()
    {
        var locale = Environment.GetEnvironmentVariable("LANG")
                      ?? Environment.GetEnvironmentVariable("LC_ALL")
                      ?? "C";
        var language = locale.Split(['_', '.', '-'], StringSplitOptions.RemoveEmptyEntries)
            .FirstOrDefault();
        if (string.Equals(language, "zh", StringComparison.OrdinalIgnoreCase))
            language = "zh_CN";
        if (string.IsNullOrWhiteSpace(language) ||
            string.Equals(language, "C", StringComparison.OrdinalIgnoreCase) ||
            string.Equals(language, "POSIX", StringComparison.OrdinalIgnoreCase))
            return new Dictionary<string, string>(StringComparer.Ordinal);

        var candidates = new[]
        {
            $"/usr/share/locale/{locale.Replace('.', '_').Split('_')[0]}/LC_MESSAGES/dpm.mo",
            $"/usr/share/locale/{language}/LC_MESSAGES/dpm.mo",
            $"/usr/share/dpm/locale/{language}/LC_MESSAGES/dpm.mo"
        };
        foreach (var path in candidates.Distinct(StringComparer.Ordinal))
        {
            if (!File.Exists(path))
                continue;
            try
            {
                return ParseMoTranslations(path);
            }
            catch
            {
                // An invalid catalog must not prevent package operations.
            }
        }
        return new Dictionary<string, string>(StringComparer.Ordinal);
    }

    private static Dictionary<string, string> ParseMoTranslations(string path)
    {
        var result = new Dictionary<string, string>(StringComparer.Ordinal);
        using var stream = File.OpenRead(path);
        using var reader = new BinaryReader(stream, Encoding.ASCII);
        var magic = reader.ReadUInt32();
        if (magic != 0x950412de && magic != 0xde120495)
            throw new InvalidDataException("Invalid GNU MO catalog.");
        var littleEndian = magic == 0x950412de;
        Func<byte[], uint> readUInt32 = bytes =>
            littleEndian ? BitConverter.ToUInt32(bytes, 0) : BinaryPrimitives.ReadUInt32BigEndian(bytes);
        reader.ReadUInt32();
        var originalCount = readUInt32(reader.ReadBytes(4));
        var translatedCount = readUInt32(reader.ReadBytes(4));
        var originalTableOffset = readUInt32(reader.ReadBytes(4));
        var translatedTableOffset = readUInt32(reader.ReadBytes(4));
        stream.Seek(originalTableOffset, SeekOrigin.Begin);
        var originalEntries = new (uint Length, uint Offset)[originalCount];
        for (var i = 0; i < originalCount; i++)
            originalEntries[i] = (readUInt32(reader.ReadBytes(4)), readUInt32(reader.ReadBytes(4)));
        stream.Seek(translatedTableOffset, SeekOrigin.Begin);
        var translatedEntries = new (uint Length, uint Offset)[translatedCount];
        for (var i = 0; i < translatedCount; i++)
            translatedEntries[i] = (readUInt32(reader.ReadBytes(4)), readUInt32(reader.ReadBytes(4)));
        for (var i = 0; i < originalCount; i++)
        {
            stream.Seek(originalEntries[i].Offset, SeekOrigin.Begin);
            var original = Encoding.UTF8.GetString(reader.ReadBytes((int)originalEntries[i].Length));
            stream.Seek(translatedEntries[i].Offset, SeekOrigin.Begin);
            var translated = Encoding.UTF8.GetString(reader.ReadBytes((int)translatedEntries[i].Length));
            if (original.Length > 0 && translated.Length > 0)
                result[original] = translated;
        }
        return result;
    }

    private static void AuditPackageConflicts(
        IReadOnlyDictionary<string, PackageRecord> plan,
        IReadOnlyDictionary<string, InstalledPackage> installed)
    {
        var conflicts = new List<string>();
        foreach (var package in plan.Values)
        {
            foreach (var expression in new[] { package.Conflicts, package.Breaks })
            {
                foreach (var group in ParseDependencyGroups(expression))
                {
                    foreach (var alternative in group)
                    {
                        var counterpart = plan.Values.FirstOrDefault(candidate =>
                            candidate.Name != package.Name &&
                            PackageSatisfies(candidate, alternative));
                        if (counterpart is not null)
                        {
                            conflicts.Add($"{package.Name} {package.Version} conflicts with " +
                                          $"{counterpart.Name} {counterpart.Version}: {FormatDependency(alternative)}");
                            continue;
                        }

                        var installedCounterpart = installed.FirstOrDefault(entry =>
                            PackageNameMatches(entry.Key, alternative.Name) &&
                            !plan.ContainsKey(GetPackageBaseName(entry.Key)) &&
                            VersionSatisfies(entry.Value.Version, alternative));
                        if (installedCounterpart.Key is not null)
                            conflicts.Add($"{package.Name} {package.Version} conflicts with installed " +
                                          $"{installedCounterpart.Key} {installedCounterpart.Value.Version}: " +
                                          FormatDependency(alternative));
                    }
                }
            }
        }
        if (conflicts.Count == 0)
            return;

        var unique = conflicts.Distinct(StringComparer.Ordinal).ToList();
        Console.Error.WriteLine(T("Dependency conflict(s) detected:"));
        foreach (var conflict in unique)
            Console.Error.WriteLine($"  - {conflict}");
        Console.Error.WriteLine(T("Suggested solutions:"));
        Console.Error.WriteLine("  1. Remove or replace one of the conflicting packages.");
        Console.Error.WriteLine("  2. Use dpm hold on the installed package and choose a compatible version.");
        Console.Error.WriteLine("  3. Enable a repository that provides compatible package versions, then run dpm update.");
        throw new InvalidOperationException(T("The package transaction would create dependency conflicts."));
    }

    private static void ManageSources(string[] args)
    {
        if (args.Length < 2)
            throw new ArgumentException("Usage: dpm source list|add|remove");

        switch (args[1])
        {
            case "list":
                RequireCount(args, 2);
                if (!Directory.Exists(SourceDirectory))
                {
                    Console.WriteLine(T("No repository sources configured."));
                    return;
                }
                var entries = Directory.EnumerateFiles(SourceDirectory, "*.list")
                    .SelectMany(File.ReadLines)
                    .Select(line => line.Trim())
                    .Where(line => line.Length > 0 && !line.StartsWith('#'))
                    .ToList();
                if (entries.Count == 0)
                    Console.WriteLine(T("No repository sources configured."));
                else
                    foreach (var entry in entries)
                        Console.WriteLine(entry);
                return;

            case "add":
                if (args.Length < 5)
                    throw new ArgumentException("Usage: dpm source add URI SUITE COMPONENT [COMPONENT ...]");
                if (!Uri.TryCreate(args[2], UriKind.Absolute, out var uri) ||
                    uri.Scheme is not ("http" or "https"))
                    throw new InvalidDataException($"Invalid repository URI: {args[2]}");
                var suite = args[3];
                var components = args.Skip(4).ToArray();
                if (suite.Length == 0 || components.Any(component => component.Length == 0))
                    throw new InvalidDataException("Repository suite and components cannot be empty.");
                Directory.CreateDirectory(SourceDirectory);
                var sourcePath = Path.Combine(SourceDirectory, "dpm-managed.list");
                var sourceLine = $"deb {uri} {suite} {string.Join(" ", components)}";
                var existing = File.Exists(sourcePath)
                    ? File.ReadAllLines(sourcePath).ToList()
                    : new List<string>();
                if (existing.Contains(sourceLine, StringComparer.Ordinal))
                {
                    Console.WriteLine($"Repository source is already configured: {sourceLine}");
                    return;
                }
                existing.Add(sourceLine);
                WriteTextAtomically(sourcePath, string.Join(Environment.NewLine, existing) + Environment.NewLine);
                Console.WriteLine($"{T("Added repository source:")} {sourceLine}");
                return;

            case "remove":
                if (args.Length < 4)
                    throw new ArgumentException("Usage: dpm source remove URI SUITE [COMPONENT ...]");
                if (!Uri.TryCreate(args[2], UriKind.Absolute, out var removeUri) ||
                    removeUri.Scheme is not ("http" or "https"))
                    throw new InvalidDataException($"Invalid repository URI: {args[2]}");
                if (!Directory.Exists(SourceDirectory))
                {
                    Console.WriteLine("No repository sources configured.");
                    return;
                }
                var removed = false;
                foreach (var path in Directory.EnumerateFiles(SourceDirectory, "*.list"))
                {
                    var lines = File.ReadAllLines(path).ToList();
                    var filtered = lines.Where(line =>
                    {
                        var fields = line.Trim().Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
                        var match = fields.Length >= 4 &&
                                    fields[0] == "deb" &&
                                    Uri.TryCreate(fields[1], UriKind.Absolute, out var lineUri) &&
                                    UriCompare(lineUri, removeUri) &&
                                    fields[2] == args[3] &&
                                    (args.Length == 4 ||
                                     fields.Skip(3).SequenceEqual(args.Skip(4), StringComparer.Ordinal));
                        removed |= match;
                        return !match;
                    }).ToList();
                    if (filtered.Count != lines.Count)
                        WriteTextAtomically(path, string.Join(Environment.NewLine, filtered) +
                                                  (filtered.Count > 0 ? Environment.NewLine : ""));
                }
                Console.WriteLine(removed
                    ? T("Removed matching repository source(s).")
                    : T("No matching repository source was found."));
                return;

            default:
                throw new ArgumentException("Usage: dpm source list|add|remove");
        }
    }

    private static bool UriCompare(Uri left, Uri right) =>
        string.Equals(left.GetComponents(UriComponents.SchemeAndServer | UriComponents.Path, UriFormat.Unescaped),
            right.GetComponents(UriComponents.SchemeAndServer | UriComponents.Path, UriFormat.Unescaped),
            StringComparison.OrdinalIgnoreCase);

    private static void WriteTextAtomically(string path, string content)
    {
        var temporary = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
        try
        {
            File.WriteAllText(temporary, content);
            File.Move(temporary, path, true);
        }
        finally
        {
            if (File.Exists(temporary))
                File.Delete(temporary);
        }
    }

    private static List<RepositorySource> ReadSources()
    {
        var result = new List<RepositorySource>();
        if (!Directory.Exists(SourceDirectory)) return result;
        foreach (var file in Directory.EnumerateFiles(SourceDirectory).Where(f => f.EndsWith(".list", StringComparison.Ordinal)))
        foreach (var raw in File.ReadLines(file))
        {
            var line = raw.Trim();
            if (line.Length == 0 || line.StartsWith('#')) continue;
            var parts = line.Split((char[]?)null, StringSplitOptions.RemoveEmptyEntries);
            if (parts.Length < 3 || parts[0] != "deb")
                throw new InvalidDataException($"Unsupported source entry in {file}: {line}");
            var start = 1;
            string? configuredArchitecture = null;
            if (parts[start].StartsWith('['))
            {
                var end = Array.FindIndex(parts, start, p => p.EndsWith(']'));
                if (end < 0 || end == start) throw new InvalidDataException($"Malformed source options in {file}: {line}");
                var option = parts.Skip(start).Take(end - start + 1).Select(p => p.Trim('[', ']')).FirstOrDefault(p => p.StartsWith("arch=", StringComparison.Ordinal));
                if (option is not null) configuredArchitecture = option["arch=".Length..];
                start = end + 1;
            }
            if (parts.Length < start + 2 || !Uri.TryCreate(parts[start], UriKind.Absolute, out var uri) ||
                uri.Scheme is not ("http" or "https"))
                throw new InvalidDataException($"Invalid source URI in {file}: {line}");
            var isFlat = parts[start + 1] == "./";
            if (!isFlat && parts.Length < start + 3)
                throw new InvalidDataException($"Missing repository components in {file}: {line}");
            if (isFlat && parts.Length != start + 2)
                throw new InvalidDataException($"Flat repository entries must not specify components in {file}: {line}");
            result.Add(new RepositorySource(
                uri.ToString(),
                parts[start + 1],
                isFlat ? [] : parts.Skip(start + 2).ToList(),
                configuredArchitecture?.Split(',', StringSplitOptions.RemoveEmptyEntries),
                isFlat));
        }
        return result;
    }

    private static List<string> GetKeyrings()
    {
        var directories = new[] { "/etc/apt/trusted.gpg.d", "/usr/share/keyrings" };
        var keyrings = directories.Where(Directory.Exists)
            .SelectMany(d => Directory.EnumerateFiles(d))
            .Where(p => p.EndsWith(".gpg", StringComparison.Ordinal))
            .ToList();
        if (File.Exists("/etc/apt/trusted.gpg")) keyrings.Add("/etc/apt/trusted.gpg");
        return keyrings;
    }

    private static async Task<string> GetArchitectureAsync()
    {
        var result = await RunProcessAsync("dpkg", ["--print-architecture"]);
        if (result.ExitCode != 0) throw new InvalidOperationException("Could not determine system architecture.");
        return result.Output.Trim();
    }

    private static bool PackageNameMatches(string indexed, string requested) =>
        indexed.Equals(requested, StringComparison.Ordinal) ||
        indexed.StartsWith(requested + ":", StringComparison.Ordinal);

    private static bool MatchesPackageName(string indexed, string requested)
    {
        if (!HasWildcard(requested))
            return PackageNameMatches(indexed, requested);

        var candidate = requested.Contains(':')
            ? indexed
            : indexed.Split(':', 2)[0];
        return WildcardMatch(candidate, requested);
    }

    private static bool HasWildcard(string pattern) =>
        pattern.Contains('*') ||
        pattern.Contains('?');

    private static bool WildcardMatch(string value, string pattern)
    {
        var valueIndex = 0;
        var patternIndex = 0;
        var starIndex = -1;
        var retryValueIndex = -1;

        while (valueIndex < value.Length)
        {
            if (patternIndex < pattern.Length &&
                (pattern[patternIndex] == '?' || pattern[patternIndex] == value[valueIndex]))
            {
                patternIndex++;
                valueIndex++;
            }
            else if (patternIndex < pattern.Length && pattern[patternIndex] == '*')
            {
                starIndex = patternIndex++;
                retryValueIndex = valueIndex;
            }
            else if (starIndex >= 0)
            {
                patternIndex = starIndex + 1;
                valueIndex = ++retryValueIndex;
            }
            else
                return false;
        }

        while (patternIndex < pattern.Length && pattern[patternIndex] == '*')
            patternIndex++;
        return patternIndex == pattern.Length;
    }

    private static string EnsureTrailingSlash(string value) => value.EndsWith('/') ? value : value + "/";

    private static uint GetEffectiveUid() => geteuid();

    private sealed class PackageDownloadProgress
    {
        private readonly int _packageCount;
        private readonly Stopwatch _stopwatch = Stopwatch.StartNew();
        private long? _totalBytes;
        private long _completedBytes;
        private long _currentBytes;
        private long? _currentExpectedBytes;
        private int _completedPackages;
        private string _currentPackageLine = "";
        private bool _started;

        public PackageDownloadProgress(IReadOnlyList<PackageRecord> packages)
        {
            _packageCount = packages.Count;
            if (packages.All(package => package.Size.HasValue))
                _totalBytes = packages.Sum(package => package.Size!.Value);
        }

        public void StartPackage(PackageRecord package, long? responseBytes)
        {
            _currentBytes = 0;
            _currentExpectedBytes = responseBytes is >= 0 ? responseBytes : package.Size;
            if (_totalBytes is long total && package.Size is long indexedSize &&
                _currentExpectedBytes is long expectedSize)
            {
                _totalBytes = Math.Max(0, total - indexedSize + expectedSize);
            }
        }

        public void Render(string packageLine, long downloadedBytes)
        {
            _currentPackageLine = packageLine;
            _currentBytes = downloadedBytes;
            Draw();
        }

        public void CompletePackage(long downloadedBytes)
        {
            if (_totalBytes is long total && _currentExpectedBytes is long expectedSize)
                _totalBytes = Math.Max(0, total - expectedSize + downloadedBytes);
            _completedBytes += downloadedBytes;
            _currentBytes = 0;
            _completedPackages++;
            _currentPackageLine = "";
            Draw();
            if (_completedPackages == _packageCount && !Console.IsOutputRedirected)
                Console.WriteLine();
        }

        private void Draw()
        {
            var bytesTransferred = _completedBytes + _currentBytes;
            var percent = _totalBytes is > 0
                ? Math.Clamp((int)(bytesTransferred * 100d / _totalBytes.Value), 0, 99)
                : Math.Clamp(_completedPackages * 100 / _packageCount, 0, 99);
            if (_completedPackages == _packageCount)
                percent = 100;

            const int width = 20;
            var filled = percent * width / 100;
            var bar = new string('#', filled) + new string(' ', width - filled);
            var seconds = _stopwatch.Elapsed.TotalSeconds;
            var speed = seconds > 0 ? bytesTransferred / seconds / 1_000_000d : 0d;
            var remaining = _totalBytes is long totalBytes && speed > 0
                ? Math.Ceiling(Math.Max(0, totalBytes - bytesTransferred) / (speed * 1_000_000d))
                : _completedPackages == _packageCount ? 0 : (double?)null;
            var eta = remaining is double secondsRemaining
                ? FormatRemainingTime(secondsRemaining)
                : "?";
            var summary = $"总共[{_completedPackages}/{_packageCount}] [{bar}] {percent}% {speed:0.00} MB/s {eta}";

            if (Console.IsOutputRedirected)
            {
                Console.WriteLine(_currentPackageLine);
                Console.WriteLine(summary);
            }
            else if (!_started)
            {
                Console.WriteLine(_currentPackageLine);
                Console.Write(summary);
                _started = true;
            }
            else
                Console.Write($"\u001b[1A\r{_currentPackageLine}\u001b[K\n\r{summary}\u001b[K");
        }

        private static string FormatRemainingTime(double seconds)
        {
            var totalSeconds = (long)Math.Ceiling(seconds);
            var hours = totalSeconds / 3600;
            var minutes = totalSeconds % 3600 / 60;
            var remainingSeconds = totalSeconds % 60;
            return $"{hours}h {minutes}m {remainingSeconds}s";
        }
    }

    [System.Runtime.InteropServices.DllImport("libc")]
    private static extern uint geteuid();

    private sealed record RepositorySource(
        string Uri,
        string Suite,
        List<string> Components,
        string[]? Architectures,
        bool IsFlat);
    private sealed record MirrorCandidate(string Name, string MainUri, string SecurityUri);
    private sealed record MirrorTestResult(MirrorCandidate Mirror, double BytesPerSecond, string? Error);
    private sealed record MirrorSourceUpdate(string Path, string Content);
    private sealed record OperatingSystemDetails(string Id, string PrettyName, string[] IdLike);
    private sealed record ValidatedSource(Uri PackageIndexUri);
    private sealed record IndexCacheMetadata(
        string SourceUri,
        string Suite,
        string Component,
        string Architecture,
        string IndexPath,
        string Sha256);
    private sealed record PackageRecord(
        string Name,
        string Version,
        string Filename,
        string Sha256,
        string Description,
        string RepositoryUri,
        string PreDepends,
        string Depends,
        string Provides,
        string Recommends,
        string Conflicts,
        string Breaks,
        bool IsMetaPackage,
        long? Size,
        string? LocalPath = null);
    private sealed record DependencyAlternative(string Name, string? Relation, string? Version);
    private sealed record DependencyDecision(
        string Key,
        string Expression,
        string RequiringPackage,
        IReadOnlyList<PackageRecord> Candidates);
    private sealed class DependencyResolutionException : InvalidOperationException
    {
        public DependencyResolutionException(DependencyDecision decision, string? message = null)
            : base(message ??
                   $"依赖 '{decision.Expression}' 需要由 {decision.RequiringPackage} 提供，但当前方案与其他依赖冲突。")
        {
            Decision = decision;
        }

        public DependencyDecision Decision { get; }
    }

    private sealed record PackageChange(string Name, string? CurrentVersion, string? TargetVersion, string? Reason = null);
    private sealed record InstalledPackage(
        string Version,
        string Provides,
        string PreDepends,
        string Depends,
        string Recommends,
        bool IsDpmManaged = false,
        DpmPackageState? DpmState = null);
    private sealed record DpmPackageState(
        string Name,
        string Version,
        string Architecture,
        string Status,
        string Provides,
        string PreDepends,
        string Depends,
        string Recommends,
        List<string> Files,
        List<string> Directories,
        List<string> Conffiles,
        Dictionary<string, string> ConffileHashes,
        Dictionary<string, string> FileHashes,
        Dictionary<string, string> Scripts,
        List<string> TriggerInterests,
        List<string> TriggerActivations);
    private sealed record DpmTriggerState(Dictionary<string, List<string>> Pending);
    private sealed record InstalledDependencyIndex(
        IReadOnlyDictionary<string, List<KeyValuePair<string, InstalledPackage>>> ByName,
        IReadOnlyDictionary<string, List<KeyValuePair<string, InstalledPackage>>> ByProvide);
    private sealed record ProcessResult(int ExitCode, string Output, string Error);
    private enum ConfirmationMode
    {
        Prompt,
        Yes,
        No
    }
}
