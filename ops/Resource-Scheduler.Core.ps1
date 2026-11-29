# Shared by every worktree on this Windows account. No process is stopped here.
# Keep admission + reservation atomic; a snapshot alone is not a reservation.
. "$PSScriptRoot/Resource-Memory.ps1"
. "$PSScriptRoot/Resource-OwnedProcess.Core.ps1"
. "$PSScriptRoot/Resource-RecorderOwnedProcess.Core.ps1"
function Get-IW7ResourceRoot {
    Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'IW7Paris/ResourceScheduler'
}
function Get-IW7ResourceSnapshot {
    Get-IW7NativeMemorySnapshot
}
function Test-IW7ResourceBudget($Snapshot, [long]$PhysicalBytes, [long]$CommitBytes) {
    if (!$Snapshot -or $Snapshot.PhysicalTotal -le 0 -or $Snapshot.CommitLimit -le 0 -or
        $Snapshot.PhysicalAvailable -lt 0 -or $Snapshot.PhysicalAvailable -gt $Snapshot.PhysicalTotal -or
        $Snapshot.Committed -lt 0 -or $Snapshot.Committed -gt $Snapshot.CommitLimit -or
        $PhysicalBytes -lt 0 -or $CommitBytes -lt 0) { throw 'Invalid resource snapshot or reservation.' }
    # Owner decision 2026-10-13: memory is fresh telemetry, not numeric admission.
    # Keep these compatibility fields for existing launchers/watchdogs. Ownership
    # and lifecycle checks below still serialize the complete heavy-workload group.
    [pscustomobject]@{
        Policy = 'TelemetryOnly'
        Allowed = $true
        PhysicalUsedPercent = [math]::Round(100 * (1 - $Snapshot.PhysicalAvailable / $Snapshot.PhysicalTotal), 2)
        CommitUsedPercent = [math]::Round(100 * $Snapshot.Committed / $Snapshot.CommitLimit, 2)
        PhysicalReserve = 0L
        CommitReserve = 0L
        AdditionalPhysical = $PhysicalBytes
        AdditionalCommit = $CommitBytes
        HighWater = $false
    }
}
function Initialize-IW7FastProc {
    if ('IW7FastProc' -as [type]) { return $true }
    $src = @'
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;

public sealed class IW7FastProcRow {
    public int PID { get; set; }
    public int ParentPID { get; set; }
    public string CreatedUtc { get; set; }
    public string Image { get; set; }
    public string Name { get; set; }
    public bool Lab { get; set; }
    public bool BaseClientTest { get; set; }
    public bool Heavy { get; set; }
    public bool IdleNode { get; set; }
    public long WorkingSet { get; set; }
    public long PrivateBytes { get; set; }
}

public static class IW7FastProc {
    const RegexOptions RXO = RegexOptions.IgnoreCase | RegexOptions.Compiled;
    static readonly Regex RxProbeExcl = new Regex(@"(?:^|\s)-(?:dedicated|paris-isolated-lab|paris-debugger|paris-server-test|paris-server-client-test)(?:\s|$)", RXO);
    static readonly Regex RxCpMode = new Regex(@"(?:^|\s)-cpMode(?:\s|$)", RXO);
    static readonly Regex RxCap64 = new Regex(@"(?:^|\s)-paris-capacity-64(?:\s|$)", RXO);
    static readonly Regex RxCapProd = new Regex(@"(?:^|\s)-paris-capacity-production(?:\s|$)", RXO);
    static readonly Regex RxCapProbe = new Regex(@"(?:^|\s)-paris-capacity-client-probe(?:\s|$)", RXO);
    static readonly Regex RxNetIp = new Regex(@"(?:^|\s)\+set\s+net_ip\s+127\.0\.0\.1(?:\s|$)", RXO);
    static readonly Regex RxNetPort = new Regex(@"(?:^|\s)\+set\s+net_port\s+27[1-9][0-9]{2}(?:\s|$)", RXO);
    static readonly Regex RxIsolatedLab = new Regex(@"(?:^|\s)-paris-isolated-lab(?:\s|$)", RXO);
    static readonly Regex RxClientTest = new Regex(@"(?:^|\s)-paris-server-client-test(?:\s|$)", RXO);
    static readonly Regex RxDedicated = new Regex(@"(?:^|\s)-dedicated(?:\s|$)", RXO);
    static readonly Regex RxIdleMode = new Regex(@"(?:^|\s)/nodemode:\d", RXO);
    static readonly Regex RxIdleReuse = new Regex(@"(?:^|\s)/nodeReuse:true", RXO);

    static bool IsHeavyName(string name) {
        if (string.IsNullOrEmpty(name) || !name.EndsWith(".exe", StringComparison.OrdinalIgnoreCase)) return false;
        if (name.StartsWith("iw7", StringComparison.OrdinalIgnoreCase)) return true;
        if (name.StartsWith("zonetool", StringComparison.OrdinalIgnoreCase)) return true;
        return name.Equals("MSBuild.exe", StringComparison.OrdinalIgnoreCase)
            || name.Equals("cl.exe", StringComparison.OrdinalIgnoreCase)
            || name.Equals("link.exe", StringComparison.OrdinalIgnoreCase)
            || name.Equals("java.exe", StringComparison.OrdinalIgnoreCase);
    }

    static bool IsNormalCapacityClientProbe(string cmd) {
        if (string.IsNullOrEmpty(cmd)) return false;
        if (cmd.IndexOf("paris-capacity-client-probe", StringComparison.OrdinalIgnoreCase) < 0) return false;
        if (RxProbeExcl.IsMatch(cmd)) return false;
        return RxCpMode.IsMatch(cmd) && RxCap64.IsMatch(cmd) && RxCapProd.IsMatch(cmd) && RxCapProbe.IsMatch(cmd)
            && RxNetIp.IsMatch(cmd) && RxNetPort.IsMatch(cmd);
    }

    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct PROCESSENTRY32W {
        public uint dwSize, cntUsage, th32ProcessID;
        public IntPtr th32DefaultHeapID;
        public uint th32ModuleID, cntThreads, th32ParentProcessID;
        public int pcPriClassBase;
        public uint dwFlags;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)]
        public string szExeFile;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct UNICODE_STRING {
        public ushort Length, MaximumLength;
        public IntPtr Buffer;
    }
    [StructLayout(LayoutKind.Sequential)]
    struct PROCESS_MEMORY_COUNTERS_EX {
        public uint cb, PageFaultCount;
        public UIntPtr PeakWorkingSetSize, WorkingSetSize, QuotaPeakPagedPoolUsage, QuotaPagedPoolUsage,
            QuotaPeakNonPagedPoolUsage, QuotaNonPagedPoolUsage, PagefileUsage, PeakPagefileUsage, PrivateUsage;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    static extern IntPtr CreateToolhelp32Snapshot(uint flags, uint pid);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool Process32FirstW(IntPtr snap, ref PROCESSENTRY32W entry);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool Process32NextW(IntPtr snap, ref PROCESSENTRY32W entry);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern IntPtr OpenProcess(uint access, bool inherit, uint pid);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool CloseHandle(IntPtr h);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool QueryFullProcessImageNameW(IntPtr h, uint flags, StringBuilder buf, ref int size);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool GetProcessTimes(IntPtr h, out long ct, out long et, out long kt, out long ut);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool K32GetProcessMemoryInfo(IntPtr h, out PROCESS_MEMORY_COUNTERS_EX pmc, uint cb);
    [DllImport("ntdll.dll")]
    static extern int NtQueryInformationProcess(IntPtr h, uint infoClass, IntPtr buf, uint len, out uint retLen);

    static string QueryCommandLine(IntPtr h, ref IntPtr buf, ref int bufSize) {
        for (int attempt = 0; attempt < 3; attempt++) {
            uint retLen;
            int st = NtQueryInformationProcess(h, 60, buf, (uint)bufSize, out retLen);
            if (st == 0) {
                var us = (UNICODE_STRING)Marshal.PtrToStructure(buf, typeof(UNICODE_STRING));
                if (us.Length > 0 && us.Buffer != IntPtr.Zero)
                    return Marshal.PtrToStringUni(us.Buffer, us.Length / 2);
                return "";
            }
            uint ust = (uint)st;
            if ((ust == 0xC0000004 || ust == 0xC0000023 || ust == 0x80000005) && retLen > bufSize) {
                int newSize = (int)retLen + 64;
                Marshal.FreeHGlobal(buf);
                buf = Marshal.AllocHGlobal(newSize);
                bufSize = newSize;
                continue;
            }
            return "";
        }
        return "";
    }

    public static IW7FastProcRow[] Snapshot() {
        IntPtr snap = CreateToolhelp32Snapshot(2, 0);
        if (snap == IntPtr.Zero || snap == new IntPtr(-1)) throw new InvalidOperationException("CreateToolhelp32Snapshot failed");
        var list = new List<IW7FastProcRow>(256);
        int cmdBufSize = 8192;
        IntPtr cmdBuf = Marshal.AllocHGlobal(cmdBufSize);
        try {
            var pe = new PROCESSENTRY32W();
            pe.dwSize = (uint)Marshal.SizeOf(typeof(PROCESSENTRY32W));
            if (!Process32FirstW(snap, ref pe)) return list.ToArray();
            var imgBuf = new StringBuilder(1024);
            var pmc = new PROCESS_MEMORY_COUNTERS_EX();
            uint pmcSize = (uint)Marshal.SizeOf(typeof(PROCESS_MEMORY_COUNTERS_EX));
            pmc.cb = pmcSize;
            do {
                var row = new IW7FastProcRow();
                row.PID = (int)pe.th32ProcessID;
                row.ParentPID = (int)pe.th32ParentProcessID;
                string name = pe.szExeFile ?? "";
                row.Name = name;
                row.Heavy = IsHeavyName(name);
                string cmd = "";
                if (pe.th32ProcessID != 0) {
                    IntPtr h = OpenProcess(0x1000, false, pe.th32ProcessID);
                    if (h != IntPtr.Zero) {
                        try {
                            int sz = imgBuf.Capacity;
                            imgBuf.Length = 0;
                            if (QueryFullProcessImageNameW(h, 0, imgBuf, ref sz)) row.Image = imgBuf.ToString();
                            long ct, et, kt, ut;
                            if (GetProcessTimes(h, out ct, out et, out kt, out ut) && ct > 0)
                                row.CreatedUtc = DateTime.FromFileTimeUtc(ct).ToString("o");
                            if (K32GetProcessMemoryInfo(h, out pmc, pmcSize)) {
                                row.WorkingSet = (long)pmc.WorkingSetSize.ToUInt64();
                                row.PrivateBytes = (long)pmc.PrivateUsage.ToUInt64();
                            }
                            cmd = QueryCommandLine(h, ref cmdBuf, ref cmdBufSize);
                        } finally {
                            CloseHandle(h);
                        }
                    }
                }
                if (cmd.Length > 0) {
                    bool probe = IsNormalCapacityClientProbe(cmd);
                    row.Lab = probe || (cmd.IndexOf("-paris-isolated-lab", StringComparison.OrdinalIgnoreCase) >= 0 && RxIsolatedLab.IsMatch(cmd));
                    row.BaseClientTest = probe || (cmd.IndexOf("-paris-server-client-test", StringComparison.OrdinalIgnoreCase) >= 0 && RxClientTest.IsMatch(cmd) && !(cmd.IndexOf("-dedicated", StringComparison.OrdinalIgnoreCase) >= 0 && RxDedicated.IsMatch(cmd)));
                    row.IdleNode = name.Equals("MSBuild.exe", StringComparison.OrdinalIgnoreCase)
                        && cmd.IndexOf("/nodemode:", StringComparison.OrdinalIgnoreCase) >= 0 && cmd.IndexOf("/nodeReuse:true", StringComparison.OrdinalIgnoreCase) >= 0
                        && RxIdleMode.IsMatch(cmd) && RxIdleReuse.IsMatch(cmd);
                }
                list.Add(row);
            } while (Process32NextW(snap, ref pe));
        } finally {
            Marshal.FreeHGlobal(cmdBuf);
            CloseHandle(snap);
        }
        return list.ToArray();
    }
}
'@
    $loaded = $false
    try {
        $bytes = [Text.Encoding]::UTF8.GetBytes($src)
        $sha = ([BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($bytes)) -replace '-', '').Substring(0, 12).ToLowerInvariant()
        $cacheDir = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'IW7Paris\cache'
        $dll = Join-Path $cacheDir ("IW7FastProc-$sha-$($PSVersionTable.PSVersion.Major).dll")
        if ([IO.File]::Exists($dll)) {
            Add-Type -Path $dll
            $loaded = $true
        } else {
            [IO.Directory]::CreateDirectory($cacheDir) | Out-Null
            $tmp = Join-Path $cacheDir ("IW7FastProc-$sha-$PID.tmp.dll")
            Add-Type -TypeDefinition $src -OutputAssembly $tmp
            try { [IO.File]::Move($tmp, $dll) } catch { Remove-Item -LiteralPath $tmp -Force -ErrorAction SilentlyContinue }
            if ([IO.File]::Exists($dll)) {
                Add-Type -Path $dll
                $loaded = $true
            }
        }
    } catch { }
    if (-not $loaded -and -not ('IW7FastProc' -as [type])) {
        try { Add-Type -TypeDefinition $src } catch { return $false }
    }
    return [bool]('IW7FastProc' -as [type])
}

function Get-IW7ResourceProcesses {
    # Do not persist command lines: lab commands contain passwords.
    if (Initialize-IW7FastProc) {
        try {
            return @([IW7FastProc]::Snapshot())
        } catch { }
    }
    @(Get-CimInstance Win32_Process -OperationTimeoutSec 5 -ErrorAction Stop | ForEach-Object {
        $normalCapacityProbe=Test-IW7NormalCapacityClientProbe $_.CommandLine
        [pscustomobject]@{
            PID = [int]$_.ProcessId
            ParentPID = [int]$_.ParentProcessId
            CreatedUtc = if ($_.CreationDate) { $_.CreationDate.ToUniversalTime().ToString('o') } else { $null }
            Image = $_.ExecutablePath
            Name = $_.Name
            Lab = [bool]($normalCapacityProbe -or $_.CommandLine -match '(?:^|\s)-paris-isolated-lab(?:\s|$)')
            BaseClientTest = [bool]($normalCapacityProbe -or ($_.CommandLine -match '(?:^|\s)-paris-server-client-test(?:\s|$)' -and $_.CommandLine -notmatch '(?:^|\s)-dedicated(?:\s|$)'))
            Heavy = [bool]($_.Name -match '^(?:iw7.*|zonetool.*|MSBuild|cl|link|java)\.exe$')
            # an MSBuild worker node kept for reuse (/nodemode /nodeReuse:true): it outlives its build by about 15 minutes, idle
            IdleNode = [bool]($_.Name -eq 'MSBuild.exe' -and $_.CommandLine -match '(?:^|\s)/nodemode:\d' -and $_.CommandLine -match '(?:^|\s)/nodeReuse:true')
            WorkingSet = [long]$_.WorkingSetSize
            PrivateBytes = [long]$_.PrivatePageCount
        }
    })
}
function Test-IW7NormalCapacityClientProbe([string]$CommandLine) {
    # Classification only; admission still requires this exact declared image,
    # one complete Runtime reservation and registration of its real identity.
    if(!$CommandLine -or $CommandLine -match '(?:^|\s)-(?:dedicated|paris-isolated-lab|paris-debugger|paris-server-test|paris-server-client-test)(?:\s|$)'){return $false}
    foreach($flag in @('cpMode','paris-capacity-64','paris-capacity-production','paris-capacity-client-probe')){
        if($CommandLine -notmatch ('(?:^|\s)-'+$flag+'(?:\s|$)')){return $false}
    }
    $CommandLine -match '(?:^|\s)\+set\s+net_ip\s+127\.0\.0\.1(?:\s|$)' -and
        $CommandLine -match '(?:^|\s)\+set\s+net_port\s+27[1-9][0-9]{2}(?:\s|$)'
}
function Test-IW7ResourceIdentity($Record, $Process) {
    $Record -and $Process -and $Record.PID -eq $Process.PID -and $Record.CreatedUtc -and
        $Process.CreatedUtc -and
        [math]::Abs((([datetimeoffset]$Record.CreatedUtc).UtcDateTime - ([datetimeoffset]$Process.CreatedUtc).UtcDateTime).Ticks) -le 10 -and
        $Record.Image -and $Record.Image -eq $Process.Image
}
function Get-IW7CanonicalScope([string]$Scope) {
    if (![IO.Path]::IsPathRooted($Scope)) { throw 'Resource scope must be an absolute path.' }
    [IO.Path]::GetFullPath($Scope).TrimEnd('\', '/').ToLowerInvariant()
}
function Test-IW7ProcessInScope($Process, [string]$Scope) {
    $Process.Image -and $Process.Image.StartsWith($Scope + [IO.Path]::DirectorySeparatorChar, [StringComparison]::OrdinalIgnoreCase)
}
function Test-IW7ReservedProcess($Process, $Lease) {
    if (Test-IW7ProcessInScope $Process $Lease.Scope) { return $true }
    $declared=$Lease.PSObject.Properties['BaseClientImage']
    $fixture=$Process.PSObject.Properties['BaseClientTest']
    return $declared -and $declared.Value -and $fixture -and $fixture.Value -and $Process.Lab -and
        $Process.Image -and [IO.Path]::GetFullPath($Process.Image) -eq $declared.Value
}
function Get-IW7ShareableRuntimeLeaseLimit {
    # Decision 2026-11-10 (admission by memory): a guard against runaway requests,
    # not the real limit. The real limit is memory (Get-IW7ShareableMemoryPlan).
    24
}
function Get-IW7ShareableReserveBytes {
    # Memory kept free for the owner's desktop and own game. IW7_SHAREABLE_RESERVE_GB
    # overrides it when it is a number from 2 to 64; anything else is ignored.
    $raw=[Environment]::GetEnvironmentVariable('IW7_SHAREABLE_RESERVE_GB')
    $gb=0.0
    if ($raw -and [double]::TryParse($raw.Trim(),[Globalization.NumberStyles]::AllowDecimalPoint,[Globalization.CultureInfo]::InvariantCulture,[ref]$gb) -and
        $gb -ge 2 -and $gb -le 64) { return [long]($gb*1GB) }
    [long]8GB
}
function Get-IW7ShareableFloorBytes {
    # Decision 2026-11-18 (QA rig, a87): a shareable session is admitted only if, after it has taken what it declares, the machine still has this much MEASURED free memory
    # (available minus what running sessions have still to take, minus the request). The reserve above bounds what is DECLARED; before this floor nothing bounded what was left
    # FREE, so admitted sessions could take the last gigabyte and the next process of anything, owner's game included, met an out-of-memory failure. IW7_SHAREABLE_FLOOR_GB
    # overrides it when it is a number from 0 to 16 (0: no floor, the old rule); anything else is ignored.
    $raw=[Environment]::GetEnvironmentVariable('IW7_SHAREABLE_FLOOR_GB')
    $gb=0.0
    if ($raw -and [double]::TryParse($raw.Trim(),[Globalization.NumberStyles]::AllowDecimalPoint,[Globalization.CultureInfo]::InvariantCulture,[ref]$gb) -and
        $gb -ge 0 -and $gb -le 16) { return [long]($gb*1GB) }
    [long]2GB
}
function Format-IW7Gb([long]$Bytes) {
    ($Bytes/1GB).ToString('0.0',[Globalization.CultureInfo]::InvariantCulture)+' GB'
}
# ---------------------------------------------------------------------------------------------------------------
# Measured budgets (18 Nov 2026). A lease declares what its job might need at most; the plan used to keep every
# declared byte not yet taken as "promised" for as long as the lease lived, so a session that had settled at 5 GB of
# a declared 8 GB kept 3 GB from everyone else for hours (measured: a client session 8 GB declared, 5.1 GB taken,
# flat for 28 samples; a build waited with 8.5 GB available because 3.5 GB were "still to be taken"). Now the
# scheduler records the highest working set it has seen for each lease (peaks.json, token -> bytes, written under the
# admission lock) and, once a lease has run SettleSeconds (180 s, the load phase), counts
# min(declared, peak * 1.15 + 256 MB) as what it needs, never less than what it has taken. The declared number stays the
# ceiling and the first SettleSeconds; a lease that grows past its measured need is simply counted at its new peak.
# IW7_SCHEDULER_MEASURED=0 turns it off (the old rule). The peak of each lease is written into its release line of
# admission-log.jsonl (PeakWorkingSet, Declared), so the real cost of every job class is in the scheduler's own record.
function Get-IW7MeasuredBudgetOn { $v=[Environment]::GetEnvironmentVariable('IW7_SCHEDULER_MEASURED'); !($v -and $v.Trim() -eq '0') }
function Get-IW7SettleSeconds { 180 }
function Get-IW7PeakPath { Join-Path (Get-IW7ResourceRoot) 'peaks.json' }
function Read-IW7LeasePeaks {
    $h=@{}
    try {
        $path=Get-IW7PeakPath
        if ([IO.File]::Exists($path)) { $o=[IO.File]::ReadAllText($path) | ConvertFrom-Json -ErrorAction Stop; foreach ($p in $o.PSObject.Properties) { $h[$p.Name]=[long]$p.Value } }
    } catch { $h=@{} }
    $h
}
function Save-IW7LeasePeaks($Peaks) {
    # Callers run in Windows PowerShell 5.1 as well as pwsh 7: File.Move with an overwrite flag does not exist in 5.1, so every save of a 5.1 caller threw (swallowed)
    # and left its temp file behind (11,888 of them in the registry folder on 27 Nov 2026) and the peaks were never written by them. Replace works in both and a
    # failed save removes its temp file.
    $path=Get-IW7PeakPath; $tmp=$path+'.'+[guid]::NewGuid().ToString('N')+'.tmp'
    try {
        [IO.File]::WriteAllText($tmp,($Peaks | ConvertTo-Json -Compress),[Text.UTF8Encoding]::new($false))
        if ([IO.File]::Exists($path)) { [IO.File]::Replace($tmp,$path,[NullString]::Value) } else { [IO.File]::Move($tmp,$path) }
    } catch { try { [IO.File]::Delete($tmp) } catch { } }
}
# A lease whose working set has stopped growing is settled before SettleSeconds (27 Nov 2026, FE69). A game client declares 6 GB and takes 3.7 to 4.5; it lived 175 s
# at the median, so it nearly always ended inside the 180 s load phase and held about 2.3 GB of "still to be taken" memory from every build next to it. Two more
# keys per lease in peaks.json: '<token>.g' = the time (ms) the working set last grew by more than 2 % (+ 32 MB) over '<token>.r', the level of that mark. A Runtime
# lease that is 30 s old, has taken at least half of what it declared, and has not grown for 20 s counts at its measured need already. A first look at a lease is a mark,
# so a scheduler that was not watching it never calls it quiet before it has watched it for 20 s. The 2 GB floor of the plan still bounds a client that grows after a pause.
function Get-IW7QuietSeconds { 20 }
function Get-IW7QuietMinAgeSeconds { 30 }
function Get-IW7PeakToken([string]$Key) { if ($Key.EndsWith('.g') -or $Key.EndsWith('.r')) { $Key.Substring(0,$Key.Length-2) } else { $Key } }
function Update-IW7LeaseGrowth($Peaks, [string]$Token, [long]$Taken, [long]$NowMs) {
    # Returns $true when the marks changed. A mark is set when the working set is above its last marked level by more than 2 % + 32 MB, or at the first look.
    $ref=if ($Peaks.ContainsKey("$Token.r")) { [long]$Peaks["$Token.r"] } else { -1L }
    if ($ref -lt 0 -or $Taken -gt [long]($ref*1.02)+32MB) { $Peaks["$Token.r"]=$Taken; $Peaks["$Token.g"]=$NowMs; return $true }
    $false
}
function Test-IW7LeaseQuiet($Lease, $Peaks, [long]$Taken, [long]$NowMs) {
    if (!(Get-IW7MeasuredBudgetOn) -or $Lease.Kind -ne 'Runtime' -or !$Peaks.ContainsKey("$($Lease.Token).g")) { return $false }
    if ($Taken -lt [long]$Lease.PhysicalBytes/2) { return $false }
    try { $age=((Get-IW7SchedulerUtcNow)-([datetimeoffset]$Lease.CreatedUtc).UtcDateTime).TotalSeconds } catch { return $false }
    $age -ge (Get-IW7QuietMinAgeSeconds) -and ($NowMs-[long]$Peaks["$($Lease.Token).g"]) -ge (1000L*(Get-IW7QuietSeconds))
}
function Get-IW7MeasuredNeedBytes($Lease, [long]$Taken, [long]$Peak, [bool]$Quiet=$false) {
    # What the lease is counted at: declared until it has settled, then its measured peak plus a margin.
    $declared=[long]$Lease.PhysicalBytes
    if (!(Get-IW7MeasuredBudgetOn) -or $Peak -le 0) { return $declared }
    try { $age=((Get-IW7SchedulerUtcNow)-([datetimeoffset]$Lease.CreatedUtc).UtcDateTime).TotalSeconds } catch { return $declared }
    if ($age -lt (Get-IW7SettleSeconds) -and !$Quiet) { return $declared }
    [math]::Min($declared,[math]::Max($Taken,[long]($Peak*1.15)+256MB))
}
function Get-IW7ShareableMemoryPlan($Snapshot, $Leases, $Processes, [switch]$RecordPeaks) {
    # $Leases: every lease already held that the request would run beside (named resources, 12 Nov 2026: builds,
    # analyses and sessions share the machine by memory). Declared = what they need in total. Unloaded = the part
    # of that their live processes have not taken yet (declared minus working set, never below zero, per lease):
    # free memory that is already promised. A session's processes are the ones it registered; a build's or an
    # analysis's are also its owner and every process below it (compilers, ZoneTool, Java are its children).
    $declared=0L; $unloaded=0L; $index=$null
    $peaks=Read-IW7LeasePeaks; $peaksChanged=$false; $nowMs=Get-IW7NowMs
    foreach ($l in @($Leases | Where-Object { $_ })) {
        $declaredOne=[long]$l.PhysicalBytes
        $taken=0L
        # Identities of ANOTHER lease that cannot be read right now (a server just
        # starting or exiting): count nothing as taken, so all its memory stays reserved.
        try {
            if ($l.Kind -ne 'Runtime' -and @($Processes).Count) {
                if (!$index) { $index=New-IW7ProcessIndex $Processes }
                $roots=New-IW7RootMap @($l)
                foreach ($p in @($Processes)) { if (Test-IW7ProcessUnder $p $index $roots) { $taken += [long]$p.WorkingSet } }
            } else { foreach ($p in @(Get-IW7LeaseLiveProcesses $l $Processes)) { $taken += [long]$p.WorkingSet } }
        }
        catch { if ($_.Exception.Message -like 'Reserved process identity unavailable*') { $taken=0L } else { throw } }
        $peak=if ($peaks.ContainsKey([string]$l.Token)) { [long]$peaks[[string]$l.Token] } else { 0L }
        if ($taken -gt $peak) { $peak=$taken; $peaks[[string]$l.Token]=$peak; $peaksChanged=$true }
        if ($l.Kind -eq 'Runtime' -and (Get-IW7MeasuredBudgetOn) -and (Update-IW7LeaseGrowth $peaks ([string]$l.Token) $taken $nowMs)) { $peaksChanged=$true }
        $need=Get-IW7MeasuredNeedBytes $l $taken $peak (Test-IW7LeaseQuiet $l $peaks $taken $nowMs)
        $declared += $need
        $unloaded += [math]::Max(0L,$need-$taken)
    }
    if ($RecordPeaks -and $peaksChanged) { Save-IW7LeasePeaks $peaks }
    $reserve=Get-IW7ShareableReserveBytes
    [pscustomobject]@{Floor=(Get-IW7ShareableFloorBytes);Reserve=$reserve;Total=[long]$Snapshot.PhysicalTotal;Budget=([long]$Snapshot.PhysicalTotal-$reserve);
        Declared=$declared;Unloaded=$unloaded;Available=[long]$Snapshot.PhysicalAvailable}
}
function Assert-IW7ShareableMemoryAdmission($Plan, [long]$RequestBytes, [long]$NeedBytes) {
    # RequestBytes: the lease's whole declared session memory. NeedBytes: the part
    # not yet taken by its own live processes (the whole request for a new lease).
    if ($Plan.Declared + $RequestBytes -gt $Plan.Budget) {
        throw ("Resource busy: declared memory budget exceeded: running reservations declare $(Format-IW7Gb $Plan.Declared) " +
            "and this request needs $(Format-IW7Gb $RequestBytes), above the budget of $(Format-IW7Gb $Plan.Budget) " +
            "($(Format-IW7Gb $Plan.Total) total minus a $(Format-IW7Gb $Plan.Reserve) reserve). Continue light work; retry when released.")
    }
    $free=$Plan.Available-$Plan.Unloaded
    if ($free -lt $NeedBytes) {
        throw ("Resource busy: not enough measured free memory: $(Format-IW7Gb $Plan.Available) available minus $(Format-IW7Gb $Plan.Unloaded) " +
            "still to be taken by running reservations leaves $(Format-IW7Gb ([math]::Max(0L,$free))), and this request needs $(Format-IW7Gb $NeedBytes). " +
            "Continue light work; retry when memory is free.")
    }
    $floor=[long]$Plan.Floor
    if ($floor -gt 0 -and ($free-$NeedBytes) -lt $floor) {
        throw ("Resource busy: not enough measured free memory above the floor: $(Format-IW7Gb $Plan.Available) available minus $(Format-IW7Gb $Plan.Unloaded) " +
            "still to be taken by running reservations leaves $(Format-IW7Gb ([math]::Max(0L,$free))); this request needs $(Format-IW7Gb $NeedBytes), which would leave " +
            "$(Format-IW7Gb ([math]::Max(0L,$free-$NeedBytes))) free, under the floor of $(Format-IW7Gb $floor). Continue light work; retry when memory is free.")
    }
}
function Get-IW7ShareableReachBytes($Plan) {
    # The most memory a shareable request can get by waiting in the queue: what is free now (available minus
    # what running sessions have still to take) plus what running shareable sessions declare (it comes back
    # when they end), never above the declared budget. Memory held outside the scheduler (kernel pools, the
    # public server, other programs) is not counted: waiting in the queue does not give it back.
    [math]::Min([long]$Plan.Budget,[math]::Max(0L,[math]::Max(0L,[long]$Plan.Available-[long]$Plan.Unloaded)+[long]$Plan.Declared-[long]$Plan.Floor))
}
function Assert-IW7ShareableCanFit($Plan, [long]$RequestBytes) {
    # A new shareable request that cannot fit even when every running shareable session has ended is refused
    # at once and never queued (deadlock of 2026-11-11). The text avoids the words runners retry on.
    $reach=Get-IW7ShareableReachBytes $Plan
    if ($RequestBytes -le $reach) { return }
    $free=[math]::Max(0L,[long]$Plan.Available-[long]$Plan.Unloaded)
    throw ("Refused: this session can never fit on this machine as it stands: it needs $(Format-IW7Gb $RequestBytes), " +
        "measured free memory is $(Format-IW7Gb $free) and running reservations hold $(Format-IW7Gb $Plan.Declared), " +
        "so waiting can give at most $(Format-IW7Gb $reach) (declared budget $(Format-IW7Gb $Plan.Budget): " +
        "$(Format-IW7Gb $Plan.Total) total minus a $(Format-IW7Gb $Plan.Reserve) reserve). Not queued. " +
        'Ask for less (a headless plan needs about 1.5 GB) or free memory outside the scheduler first.')
}
function Test-IW7ShareableRuntimeLease($Lease) {
    # Fail safe: a missing, non-Boolean or inconsistent flag is exclusive.
    $flag=$Lease.PSObject.Properties['Shareable']
    $base=$Lease.PSObject.Properties['BaseClientImage']
    [bool]($flag -and $flag.Value -is [bool] -and $flag.Value -and $Lease.Kind -eq 'Runtime' -and !($base -and $base.Value))
}
function Test-IW7ScopeOverlap([string]$Left, [string]$Right) {
    $sep=[string][IO.Path]::DirectorySeparatorChar
    $Left -eq $Right -or $Left.StartsWith($Right+$sep, [StringComparison]::OrdinalIgnoreCase) -or
        $Right.StartsWith($Left+$sep, [StringComparison]::OrdinalIgnoreCase)
}
# ---------------------------------------------------------------------------------------------------------------
# Named resources (12 Nov 2026). Exclusivity follows what two jobs really share, not "the whole machine": every
# request names what it needs alone (a native build tree, a ZoneTool work folder, a bench root, the GPU, the
# machine) and is admitted beside every lease that names nothing in common with it, when memory (and declared
# processor cores) fit. Three stalls of 11-12 Nov (a headless soak, a native compile, a Ghidra analysis each held
# "the machine" for 40-90 minutes while 12-21 builds and sessions that shared nothing with them waited) came
# from the old rule. A name is 'class' or 'class:value'; two names conflict when their classes are equal and a
# value is missing or '*', or both values are paths that overlap, or the values are equal. 'machine' conflicts
# with every name. Every request also holds its own scope: 'runtime:<scope>' for a Runtime lease (bench roots
# never overlap), 'work:<scope>' for the others (a build tree or work folder is built by one job at a time).
# Defaults when a caller names nothing (docs/RESOURCE-WORKFLOW.md, "Named resources"): a shareable Runtime and a
# Build or Extract hold only their scope; an Analysis also holds 'analysis' (one undeclared analysis at a time);
# an exclusive Runtime (a client or a non-shareable lab) holds 'machine'. A lease or ticket written by a core
# before this change has no Resources field and holds 'machine': that core assumed it was alone.
function Get-IW7ProcessorCount { [Environment]::ProcessorCount }
function ConvertTo-IW7ResourceName([string]$Name) {
    if (!$Name -or !$Name.Trim() -or $Name.Length -gt 300) { throw "Invalid resource name '$Name'." }
    $n=$Name.Trim(); $i=$n.IndexOf(':')
    $class=if ($i -lt 0) { $n } else { $n.Substring(0,$i) }
    $value=if ($i -lt 0) { '' } else { $n.Substring($i+1).Trim() }
    if ($class -notmatch '^[A-Za-z][A-Za-z0-9_.-]{0,39}$') { throw "Invalid resource name '$Name': a class of letters, digits, '.', '_' or '-', then optionally ':' and a value." }
    $class=$class.ToLowerInvariant()
    if ($value -and $value -ne '*' -and $value -match '^(?:[A-Za-z]:[\\/]|\\\\)') { $value=Get-IW7CanonicalScope $value }
    elseif ($value) { $value=$value.ToLowerInvariant() }
    if ($value) { "${class}:$value" } else { $class }
}
function Get-IW7DefaultResources([string]$Kind, [bool]$Shareable) {
    if ($Kind -eq 'Runtime' -and !$Shareable) { return @('machine') }
    if ($Kind -eq 'Analysis') { return @('analysis') }
    @()
}
function Resolve-IW7RequestResources([string]$CanonicalScope, [string]$Kind, [bool]$Shareable, [bool]$Declared, $Resources) {
    $own=if ($Kind -eq 'Runtime') { "runtime:$CanonicalScope" } else { "work:$CanonicalScope" }
    $named=if ($Declared) { @(@($Resources) | Where-Object { $null -ne $_ } | ForEach-Object { ConvertTo-IW7ResourceName ([string]$_) }) }
        else { @(Get-IW7DefaultResources $Kind $Shareable) }
    if ($named.Count -gt 16) { throw 'At most 16 named resources per request.' }
    $all=[Collections.Generic.List[string]]::new(); $all.Add($own)
    foreach ($n in $named) { if (!$all.Contains($n)) { $all.Add($n) } }
    ,$all.ToArray()
}
function Get-IW7HeldResources($Record) {
    # A lease or a ticket. Without the field it was written by a core that assumed the machine alone. Fail safe:
    # a Runtime record without a Boolean Shareable flag, or a shareable flag on another kind, holds the machine.
    $shown=$Record.PSObject.Properties['Holds']   # Status reads it once, before it fills display defaults in
    if ($shown) { return @($shown.Value) }
    $flag=$Record.PSObject.Properties['Shareable']
    if (($Record.Kind -eq 'Runtime' -and !$flag) -or ($flag -and ($flag.Value -isnot [bool] -or ($flag.Value -and $Record.Kind -ne 'Runtime')))) { return @('machine') }
    $p=$Record.PSObject.Properties['Resources']
    if ($p -and $null -ne $p.Value) { return @(@($p.Value) | ForEach-Object { [string]$_ }) }
    @('machine')
}
function Test-IW7LegacyRecord($Record) { !$Record.PSObject.Properties['Resources'] }
function Test-IW7LongRecord($Record) { $p=$Record.PSObject.Properties['Long']; [bool]($p -and $p.Value -eq $true) }
function Get-IW7RecordCores($Record) { $p=$Record.PSObject.Properties['Cores']; if ($p -and $p.Value) { [int]$p.Value } else { 0 } }
function Test-IW7ResourceNamesConflict([string]$A, [string]$B) {
    if ($A -eq 'machine' -or $B -eq 'machine') { return $true }
    $ia=$A.IndexOf(':'); $ib=$B.IndexOf(':')
    $ca=if ($ia -lt 0) { $A } else { $A.Substring(0,$ia) }; $va=if ($ia -lt 0) { '' } else { $A.Substring($ia+1) }
    $cb=if ($ib -lt 0) { $B } else { $B.Substring(0,$ib) }; $vb=if ($ib -lt 0) { '' } else { $B.Substring($ib+1) }
    if ($ca -ne $cb) { return $false }
    if (!$va -or !$vb -or $va -eq '*' -or $vb -eq '*') { return $true }
    if ($va -match '^(?:[a-z]:\\|\\\\)' -and $vb -match '^(?:[a-z]:\\|\\\\)') { return [bool](Test-IW7ScopeOverlap $va $vb) }
    $va -eq $vb
}
function Get-IW7ResourceConflict($Mine, $Theirs) {
    # The first pair of names that conflict ('mine' / 'theirs'), or $null.
    foreach ($a in @($Mine)) { foreach ($b in @($Theirs)) { if (Test-IW7ResourceNamesConflict $a $b) { return [pscustomobject]@{Mine=$a;Theirs=$b} } } }
    $null
}
# Which processes belong to a held lease: its owner, its registered processes and every process below them
# (parent links, each parent no younger than its child, so a reused PID never adopts a stranger).
function New-IW7ProcessIndex($Processes) { $h=@{}; foreach ($p in @($Processes)) { if ($p) { $h[[int]$p.PID]=$p } }; $h }
function New-IW7RootMap($Leases) {
    $map=@{}
    foreach ($l in @($Leases)) {
        foreach ($r in @(@($l.OwnerIdentity)+@($l.Processes))) {
            if (!$r -or $null -eq $r.PID) { continue }
            $k=[int]$r.PID
            if (!$map.ContainsKey($k)) { $map[$k]=[Collections.Generic.List[object]]::new() }
            $map[$k].Add($r)
        }
    }
    $map
}
function Test-IW7ProcessUnder($Process, $Index, $Roots) {
    $p=$Process; $steps=0
    while ($p -and $steps -lt 64) {
        $records=$Roots[[int]$p.PID]
        if ($records) { foreach ($r in $records) { if (Test-IW7ResourceIdentity $r $p) { return $true } } }
        $parent=$Index[[int]$p.ParentPID]
        if (!$parent -or $parent.PID -eq $p.PID -or !$parent.CreatedUtc -or !$p.CreatedUtc) { return $false }
        try { if (([datetimeoffset]$parent.CreatedUtc) -gt ([datetimeoffset]$p.CreatedUtc)) { return $false } } catch { return $false }
        $p=$parent; $steps++
    }
    $false
}
function Test-IW7BuilderProcess($Process) { $Process.Name -match '^(?:zonetool.*|MSBuild|cl|link|java)\.exe$' }
function Get-IW7AdmissionTurnstileName([string]$Root) {
    # One turnstile per registry folder, so a test registry never queues behind the live one.
    $sha=[Security.Cryptography.SHA256]::Create()
    try { $bytes=$sha.ComputeHash([Text.Encoding]::UTF8.GetBytes([IO.Path]::GetFullPath($Root).TrimEnd('\','/').ToLowerInvariant())) }
    finally { $sha.Dispose() }
    'Local\IW7ResourceAdmission-'+([BitConverter]::ToString($bytes,0,8) -replace '-','')
}
function Get-IW7AdmissionLockWaitSeconds { 60 }
function Invoke-IW7ResourceLock([scriptblock]$Body, [ValidateRange(0,3600)][int]$WaitSeconds=0) {
    if ($WaitSeconds -le 0) { $WaitSeconds = Get-IW7AdmissionLockWaitSeconds }
    # admission.lock (exclusive file handle) is the lock every core, old and new, shares. Waiting for it is part
    # of waiting in the queue (11 Nov 2026): callers first take a named mutex, which Windows hands over in
    # arrival order on release instead of letting 100 ms pollers race, and a caller still without the lock at
    # WaitSeconds gets a "Resource busy:" refusal, which every queued caller and runner waits on and asks again.
    # The old text 'Resource admission lock busy; retry later.' after 10 s killed queued runners (1,718 s lost).
    $root = Get-IW7ResourceRoot
    [IO.Directory]::CreateDirectory($root) | Out-Null
    $waited = [Diagnostics.Stopwatch]::StartNew()
    $turn = $null; $haveTurn = $false; $handle = $null
    try { $turn = [Threading.Mutex]::new($false, (Get-IW7AdmissionTurnstileName $root)) } catch { $turn = $null }
    try {
        if ($turn) {
            try { $haveTurn = $turn.WaitOne([TimeSpan]::FromSeconds($WaitSeconds)) }
            catch {
                # An owner that died inside the lock leaves the mutex abandoned: the wait still owns it.
                $e = $_.Exception; while ($e -and $e -isnot [Threading.AbandonedMutexException]) { $e = $e.InnerException }
                if ($e) { $haveTurn = $true } else { throw }
            }
        }
        if (!$turn -or $haveTurn) {
            do {
                try { $handle = [IO.File]::Open((Join-Path $root 'admission.lock'), 'OpenOrCreate', 'ReadWrite', 'None') }
                catch [IO.IOException] {
                    if ($waited.Elapsed.TotalSeconds -ge $WaitSeconds) { break }
                    Start-Sleep -Milliseconds 25
                }
            } until ($handle)
        }
        if (!$handle) {
            throw ("Resource busy: the scheduler admission lock is held by other callers (waited $([math]::Round($waited.Elapsed.TotalSeconds)) s). " +
                'Continue light work; retry when released.')
        }
        try { & $Body } finally { $handle.Dispose() }
    } finally {
        if ($haveTurn) { try { $turn.ReleaseMutex() } catch { } }
        if ($turn) { $turn.Dispose() }
    }
}
function Get-IW7ProcessListing {
    # The process list (about 0.4-0.8 s of WMI on this machine) is taken BEFORE the admission lock, so the lock
    # is held only for registry work (measured 11 Nov 2026: the lock was busy 89 % of a minute, 57 holds, the
    # longest 3.0 s, with 19 queued callers each listing processes inside it). Utc and Ms are the scheduler
    # clock at listing time: a lease created or a ticket asked after it may belong to a process the list cannot
    # show, so neither is ever judged finished or gone from this list (Remove-IW7FinishedRuntimeLeases,
    # Open-IW7ResourceQueue). A list older than 3 s once the lock is held is taken again (Enter-IW7ResourceLease).
    $utc = Get-IW7SchedulerUtcNow
    $age = [Diagnostics.Stopwatch]::StartNew()
    $processes = @(Get-IW7ResourceProcesses)
    [pscustomobject]@{Utc=$utc; Ms=[DateTimeOffset]::new([datetime]::SpecifyKind($utc,'Utc')).ToUnixTimeMilliseconds(); Age=$age; Processes=$processes}
}
function Update-IW7ProcessListing($Listing) {
    if ($Listing.Age.Elapsed.TotalSeconds -le 3) { return $Listing }
    Get-IW7ProcessListing
}
function Find-IW7Process($Processes, $ProcessId) {
    # One process by PID (an indexed .Where, not a pipeline: 19 tickets x 700 processes cost 130-200 ms).
    if ($null -eq $ProcessId) { return }
    $id = [int]$ProcessId
    @($Processes).Where({ $_.PID -eq $id }, 'First')
}
function Read-IW7ResourceState {
    $path = Join-Path (Get-IW7ResourceRoot) 'leases.json'
    if (!(Test-Path -LiteralPath $path)) { return [pscustomobject]@{Version=1; Leases=@()} }
    $state = Get-Content -LiteralPath $path -Raw -ErrorAction Stop | ConvertFrom-Json -ErrorAction Stop
    if ($state.Version -ne 1 -or $null -eq $state.Leases) { throw 'Unknown resource registry; preserve it and investigate.' }
    foreach ($lease in @($state.Leases)) {
        if (!$lease.Token -or !$lease.Scope -or !$lease.OwnerIdentity -or $lease.PhysicalBytes -le 0 -or
            $lease.CommitBytes -le 0 -or $lease.Phase -notin @('Pending','Running') -or
            $lease.Kind -notin @('Runtime','Build','Extract','Analysis')) { throw 'Invalid resource lease; admission refused.' }
        if ($lease.PSObject.Properties.Name -contains 'BaseClientImage' -and $lease.BaseClientImage) {
            if ($lease.Kind -ne 'Runtime' -or $lease.BaseClientImage -isnot [string] -or
                ![IO.Path]::IsPathRooted($lease.BaseClientImage) -or [IO.Path]::GetExtension($lease.BaseClientImage) -ne '.exe' -or
                [IO.Path]::GetFullPath($lease.BaseClientImage) -ne $lease.BaseClientImage) { throw 'Invalid base client declaration; reservation retained.' }
        }
    }
    $state
}
function Save-IW7ResourceState($State) {
    $path = Join-Path (Get-IW7ResourceRoot) 'leases.json'
    $temporary = $path + '.' + [guid]::NewGuid().ToString('N') + '.tmp'
    [IO.File]::WriteAllText($temporary, ($State | ConvertTo-Json -Depth 10), [Text.UTF8Encoding]::new($false))
    if ([IO.File]::Exists($path)) { [IO.File]::Replace($temporary, $path, ($path+'.previous')) }
    else { [IO.File]::Move($temporary, $path) }
}
function Get-IW7LeaseLiveProcesses($Lease, $Processes) {
    # PID reuse is never liveness. Inaccessible matching PID is ambiguous, not dead.
    foreach ($record in @($Lease.Processes)) {
        $current = @(Find-IW7Process $Processes $record.PID)
        if ($current.Count -and (!$current[0].Image -or !$current[0].CreatedUtc)) {
            throw 'Reserved process identity unavailable; reservation retained.'
        }
        if ($current.Count -and (Test-IW7ResourceIdentity $record $current[0])) { $current[0] }
    }
}
function Clear-IW7LeaseChildless($Lease) {
    if ($Lease.PSObject.Properties['ChildlessSinceUtc']) { $Lease.PSObject.Properties.Remove('ChildlessSinceUtc'); $script:IW7LeaseStateChanged = $true }
}
function Add-IW7ReclaimLog($Lease, [string]$Why) {
    $script:IW7LeaseStateChanged = $true
    $held = $null
    try { $held = [math]::Round(((Get-IW7SchedulerUtcNow) - ([datetimeoffset]$Lease.CreatedUtc).UtcDateTime).TotalSeconds, 1) } catch { }
    Add-IW7AdmissionLog ([pscustomobject]@{Event='reclaim';Kind=$Lease.Kind;Shareable=(Test-IW7ShareableRuntimeLease $Lease);Owner=$Lease.Owner;
        Scope=$Lease.Scope;OwnerPid=$Lease.OwnerIdentity.PID;HeldSeconds=$held;Why=$Why})
}
function Remove-IW7FinishedRuntimeLeases($State, $Processes, [switch]$TolerateOtherAmbiguity, [string]$ExceptScope, [string]$ExceptKind, $ListedUtc=$null) {
    $State.Leases = @($State.Leases | Where-Object {
        $lease = $_
        # Shareable admission only: a lease other than the requested one whose process
        # identity is unreadable is retained (not finished) instead of failing the request.
        $lenient = $TolerateOtherAmbiguity -and !($lease.Scope -eq $ExceptScope -and $lease.Kind -eq $ExceptKind)
        # A lease created after the process list was taken is never finished by that list.
        if ($null -ne $ListedUtc) {
            $created = $null
            try { $created = ([datetimeoffset]$lease.CreatedUtc).UtcDateTime } catch { }
            if ($null -eq $created -or $created -gt $ListedUtc) { return $true }
        }
        try {
        $owner = @(Find-IW7Process $Processes $lease.OwnerIdentity.PID)
        $ownerAlive = $owner.Count -and (Test-IW7ResourceIdentity $lease.OwnerIdentity $owner[0])
        $ownerUnknown = $owner.Count -and (!$owner[0].Image -or !$owner[0].CreatedUtc)
        $live = @(Get-IW7LeaseLiveProcesses $lease $Processes)
        # A build, extraction or analysis whose owner is gone is reclaimed only when nothing of it is left: no
        # registered process, nothing in its scope, no detached builder started after it and under no other
        # lease (a crashed builder can leave those outside its root), all of it for OrphanSeconds (a pending
        # build of a dead owner held 4 GB of every admission for a day, 19 Nov 2026). Runtime children must be
        # inside scope. The scope scan (700 processes, about 100 ms) runs only when it decides.
        if ($lease.Kind -ne 'Runtime') {
            $orphan = !$live.Count -and !$ownerAlive -and !$ownerUnknown -and
                !@(@($Processes).Where({ Test-IW7ReservedProcess $_ $lease }, 'First')).Count
            if ($orphan) {
                $left = @(@($Processes).Where({ Test-IW7BuilderProcess $_ }))
                if ($left.Count) {
                    $index = New-IW7ProcessIndex $Processes
                    $roots = New-IW7RootMap @($State.Leases | Where-Object { $_.Token -ne $lease.Token })
                    $createdLease = $null
                    try { $createdLease = ([datetimeoffset]$lease.CreatedUtc).UtcDateTime } catch { }
                    $left = @($left | Where-Object {
                        $born = $null
                        try { if ($_.CreatedUtc) { $born = ([datetimeoffset]$_.CreatedUtc).UtcDateTime } } catch { }
                        ($null -eq $born -or $null -eq $createdLease -or $born -gt $createdLease) -and !(Test-IW7ProcessUnder $_ $index $roots)
                    })
                }
                if ($left.Count) { $orphan = $false }
            }
            if (!$orphan) {
                if ($lease.PSObject.Properties['OwnerGoneSinceUtc']) { $lease.PSObject.Properties.Remove('OwnerGoneSinceUtc'); $script:IW7LeaseStateChanged = $true }
                Clear-IW7LeaseChildless $lease
                return $true
            }
            $now = Get-IW7SchedulerUtcNow
            $since = $null
            $p = $lease.PSObject.Properties['OwnerGoneSinceUtc']
            if ($p -and $p.Value) { try { $since = ([datetimeoffset]$p.Value).UtcDateTime } catch { $since = $null } }
            if ($null -eq $since) {
                Add-Member -InputObject $lease -NotePropertyName OwnerGoneSinceUtc -NotePropertyValue $now.ToString('o') -Force
                $script:IW7LeaseStateChanged = $true
                return $true
            }
            $idle = ($now - $since).TotalSeconds
            $limit = (Get-IW7QueuePolicy).OrphanSeconds; if (!$limit) { $limit = 600 }
            if ($idle -lt $limit) { return $true }
            Add-IW7ReclaimLog $lease ("its owner process is gone, nothing runs in its scope and no detached builder process is left, for $(Format-IW7Age $idle)")
            return $false
        }
        if ($live.Count) { Clear-IW7LeaseChildless $lease; return $true }
        if (@(@($Processes).Where({ Test-IW7ReservedProcess $_ $lease }, 'First')).Count) { Clear-IW7LeaseChildless $lease; return $true }
        if (!$ownerAlive -and !$ownerUnknown) {
            Add-IW7ReclaimLog $lease 'its owner process and every registered child are gone'
            return $false
        }
        # Owner alive, but the session it registered has ended and nothing runs in its scope (12 Nov 2026: a
        # runner whose release failed held 'gamelab headless session' 2 h with its server dead, while it queued
        # for its next session behind a build that waited for that lease: nothing ever moved). Only a lease that
        # had children (Phase Running) counts; after ChildlessSeconds it is reclaimed. A runner that then
        # registers a child gets 'Resource lease not found' and stops; its release finds nothing to do.
        if ($lease.Phase -ne 'Running' -or !@($lease.Processes).Count) { return $true }
        $now = Get-IW7SchedulerUtcNow
        $since = $null
        $p = $lease.PSObject.Properties['ChildlessSinceUtc']
        if ($p -and $p.Value) { try { $since = ([datetimeoffset]$p.Value).UtcDateTime } catch { $since = $null } }
        if ($null -eq $since) {
            Add-Member -InputObject $lease -NotePropertyName ChildlessSinceUtc -NotePropertyValue $now.ToString('o') -Force
            $script:IW7LeaseStateChanged = $true
            return $true
        }
        $idle = ($now - $since).TotalSeconds
        $limit = (Get-IW7QueuePolicy).ChildlessSeconds; if (!$limit) { $limit = 600 }
        if ($idle -lt $limit) { return $true }
        Add-IW7ReclaimLog $lease ("its owner is alive but every registered child is gone and nothing has run in its scope for $(Format-IW7Age $idle)")
        return $false
        } catch {
            if ($lenient -and $_.Exception.Message -like 'Reserved process identity unavailable*') { $true } else { throw }
        }
    })
}
# ---------------------------------------------------------------------------------------------------------------
# Waiting order (2026-11-11). A refused request that will ask again keeps a ticket in queue.json, next to
# leases.json and under the same admission lock. The queue is advisory state: it can only add the refusal
# "Resource busy: waiting in turn ..."; a missing, unreadable or foreign queue file is read as empty, and no
# queue error ever refuses, grants or removes a reservation. Older cores never read or write queue.json.
# Rules (docs/RESOURCE-WORKFLOW.md, "Waiting order"):
#  - a ticket is one intended lease: canonical scope + kind. Asking again refreshes it and keeps its place;
#  - a ticket expires when neither its caller nor the caller's parent process is alive, or when it is not
#    refreshed in time (90 s after a single ask; then twice the last interval between asks plus 30 s,
#    within 90..660 s, so a runner whose pauses grow to 300 s keeps its place);
#  - an older shareable ticket counts as a blocker only while it could be satisfied by waiting: its request is
#    no more than measured free memory plus the memory declared by running shareable leases (fix of the
#    deadlock of 2026-11-11: an 8 GB client on a machine with 5.5 GB free held 8 requests for 28 minutes);
#    otherwise later requests that fit go first and the ticket keeps its place;
#  - an exclusive request (Build, Extract, Analysis, non-shareable Runtime) waits for every older such ticket;
#  - a shareable request waits only for an older exclusive ticket, or for an older shareable ticket that has
#    waited AgingSeconds (600 s) without fitting: then it goes first and newer sessions stop taking memory;
#  - a short exclusive request (-ShortSeconds 1..120) may go ahead of older tickets when it is admissible now,
#    as long as no older ticket has been overtaken for more than MaxOvertakeSeconds (300 s) in total;
#  - re-entry of an existing lease is never queued; a new shareable request that can never fit (above free
#    memory plus what running shareable leases declare, or above the declared budget) is refused at once with
#    "Refused: this session can never fit ..." and its ticket leaves the queue.
# Every grant, refusal, expiry and release is one line in admission-log.jsonl (Get-IW7ResourceWaitReport).
function Get-IW7SchedulerUtcNow { [datetime]::UtcNow }
function Get-IW7CallerPid { $PID }
function Get-IW7QueuePolicy {
    [pscustomobject]@{FirstGraceSeconds=90;MinGraceSeconds=90;MaxGraceSeconds=660;AgingSeconds=600;MaxOvertakeSeconds=300;MaxShortSeconds=120;LogRotateBytes=8MB;ChildlessSeconds=600;OrphanSeconds=600}
}
function Get-IW7NowMs { [DateTimeOffset]::new([datetime]::SpecifyKind((Get-IW7SchedulerUtcNow),'Utc')).ToUnixTimeMilliseconds() }
function Get-IW7QueuePath { Join-Path (Get-IW7ResourceRoot) 'queue.json' }
function Get-IW7AdmissionLogPath { Join-Path (Get-IW7ResourceRoot) 'admission-log.jsonl' }
function Format-IW7Age([double]$Seconds) {
    $s=[long][math]::Max(0,[math]::Round($Seconds))
    if ($s -lt 60) { return "${s}s" }
    if ($s -lt 3600) { return ('{0}m{1:00}s' -f [math]::Floor($s/60),($s%60)) }
    '{0}h{1:00}m' -f [math]::Floor($s/3600),[math]::Floor(($s%3600)/60)
}
function Test-IW7RetryableRefusal([string]$Message) {
    foreach ($p in @('Resource busy:*','Resource admission lock busy*','Heavy job already reserved*','An existing compiler/extractor/Java analysis is running*',
        'An unreserved or foreign laboratory is running*','Existing lab has no reservation*','Reserved process identity unavailable*')) {
        if ($Message -like $p) { return $true }
    }
    $false
}
function Read-IW7ResourceQueue {
    $empty=[pscustomobject]@{Version=1;Seq=0L;Tickets=@()}
    $path=Get-IW7QueuePath
    try {
        if (![IO.File]::Exists($path)) { return $empty }
        $q=[IO.File]::ReadAllText($path) | ConvertFrom-Json -ErrorAction Stop
        if ($q.Version -ne 1 -or !$q.PSObject.Properties['Tickets']) { return $empty }
        $tickets=@($q.Tickets | Where-Object { $_ -and $_.Scope -is [string] -and $_.Kind -in @('Runtime','Build','Extract','Analysis') -and
            $null -ne $_.FirstMs -and $null -ne $_.LastMs -and $null -ne $_.Seq })
        [pscustomobject]@{Version=1;Seq=[long]$(if ($q.PSObject.Properties['Seq']) { $q.Seq } else { 0 });Tickets=$tickets}
    } catch { $empty }
}
function Save-IW7ResourceQueue($Queue) {
    $path=Get-IW7QueuePath
    $temporary=$path+'.'+[guid]::NewGuid().ToString('N')+'.tmp'
    [IO.File]::WriteAllText($temporary,($Queue | ConvertTo-Json -Depth 6),[Text.UTF8Encoding]::new($false))
    if ([IO.File]::Exists($path)) { [IO.File]::Replace($temporary,$path,($path+'.previous')) } else { [IO.File]::Move($temporary,$path) }
}
function Add-IW7AdmissionLog($Record) {
    # Best effort, inside the admission lock: a log failure never changes an admission.
    try {
        $path=Get-IW7AdmissionLogPath
        $policy=Get-IW7QueuePolicy
        if ([IO.File]::Exists($path) -and ([IO.FileInfo]::new($path)).Length -gt $policy.LogRotateBytes) {
            $old=[IO.Path]::ChangeExtension($path,'.1.jsonl')
            if ([IO.File]::Exists($old)) { [IO.File]::Delete($old) }
            [IO.File]::Move($path,$old)
        }
        $Record | Add-Member -NotePropertyName Utc -NotePropertyValue ((Get-IW7SchedulerUtcNow).ToString('o')) -Force
        [IO.File]::AppendAllText($path,(($Record | ConvertTo-Json -Depth 4 -Compress)+"`n"),[Text.UTF8Encoding]::new($false))
    } catch { }
}
function Test-IW7TicketCallerAlive($Ticket, $Processes) {
    foreach ($name in @('OwnerIdentity','ParentIdentity')) {
        $property=$Ticket.PSObject.Properties[$name]
        if (!$property -or !$property.Value) { continue }
        $id=$property.Value
        $p=@(Find-IW7Process $Processes $id.PID)
        if (!$p.Count) { continue }
        if (!$p[0].Image -or !$p[0].CreatedUtc) { return $true }    # unreadable right now: not proven gone
        if (Test-IW7ResourceIdentity $id $p[0]) { return $true }
    }
    $false
}
function Get-IW7TicketGraceSeconds($Ticket) {
    $policy=Get-IW7QueuePolicy
    if ([int]$Ticket.Polls -le 1) { return $policy.FirstGraceSeconds }
    [math]::Min($policy.MaxGraceSeconds,[math]::Max($policy.MinGraceSeconds,2*[double]$Ticket.LastIntervalSeconds+30))
}
function Open-IW7ResourceQueue($Processes, [switch]$ReadOnly, $ListedMs=$null) {
    # Reads the queue and drops expired tickets (logged and saved unless ReadOnly). Never throws.
    # ListedMs: when the process list was taken; a ticket asked after it is never 'caller gone' by that list.
    $context=[pscustomobject]@{Queue=$null;NowMs=0L;Processes=$Processes;Ticket=$null;Overtook=@()}
    try {
        $context.NowMs=Get-IW7NowMs
        $queue=Read-IW7ResourceQueue
        $keep=@(); $expired=@()
        foreach ($t in @($queue.Tickets)) {
            $idle=($context.NowMs-[long]$t.LastMs)/1000
            $why=$null
            $listedBefore=$null -eq $ListedMs -or [long]$t.LastMs -le [long]$ListedMs
            if ($null -ne $Processes -and $listedBefore -and !(Test-IW7TicketCallerAlive $t $Processes)) { $why='caller gone' }
            elseif ($idle -gt (Get-IW7TicketGraceSeconds $t)) { $why='not asked again for '+(Format-IW7Age $idle) }
            if ($why) { $expired+=[pscustomobject]@{Ticket=$t;Why=$why} } else { $keep+=$t }
        }
        $queue.Tickets=@($keep | Sort-Object { [long]$_.FirstMs },{ [long]$_.Seq })
        $context.Queue=$queue
        if ($expired.Count -and !$ReadOnly) {
            foreach ($e in $expired) {
                Add-IW7AdmissionLog ([pscustomobject]@{Event='expire';Kind=$e.Ticket.Kind;Shareable=[bool]$e.Ticket.Shareable;Owner=$e.Ticket.Owner;
                    Scope=$e.Ticket.Scope;WaitSeconds=[math]::Round(($context.NowMs-[long]$e.Ticket.FirstMs)/1000,1);Why=$e.Why})
            }
            Save-IW7ResourceQueue $queue
        }
    } catch { $context.Queue=$null }
    $context
}
function Get-IW7QueueTicket($Context, [string]$Scope, [string]$Kind) {
    if (!$Context -or !$Context.Queue) { return $null }
    @($Context.Queue.Tickets | Where-Object { $_.Scope -eq $Scope -and $_.Kind -eq $Kind })[0]
}
function Get-IW7TicketsAhead($Context, $Mine) {
    if (!$Context -or !$Context.Queue) { return @() }
    @($Context.Queue.Tickets | Where-Object { !$Mine -or ([long]$_.FirstMs -lt [long]$Mine.FirstMs -or
        ([long]$_.FirstMs -eq [long]$Mine.FirstMs -and [long]$_.Seq -lt [long]$Mine.Seq)) } |
        Where-Object { !$Mine -or !($_.Scope -eq $Mine.Scope -and $_.Kind -eq $Mine.Kind) })
}
function Format-IW7Tickets($Context, $Tickets, [int]$Max=3) {
    $shown=@($Tickets | Select-Object -First $Max | ForEach-Object {
        $kind=if ($_.Shareable) { 'Runtime shareable' } else { $_.Kind }
        "'$($_.Owner)' ($kind, waiting $(Format-IW7Age (($Context.NowMs-[long]$_.FirstMs)/1000)))" })
    $text=$shown -join ', '
    if (@($Tickets).Count -gt $Max) { $text+=" and $(@($Tickets).Count-$Max) more" }
    $text
}
function Test-IW7TicketCanFit($Ticket, $Plan) {
    # An older shareable ticket only holds back later requests while it could be satisfied by waiting:
    # its request is no more than measured free memory plus what running shareable sessions declare.
    # Otherwise later requests that fit go first and the ticket keeps its place (deadlock of 2026-11-11).
    if (!$Ticket.Shareable -or !$Plan) { return $true }
    [long]$Ticket.PhysicalBytes -le (Get-IW7ShareableReachBytes $Plan)
}
function Test-IW7FitsBeside($Ticket, $Plan, [long]$NeedBytes) {
    # Would the older ticket still fit in memory if this request were admitted now?
    if (!$Plan) { return $true }
    $free=[math]::Max(0L,[long]$Plan.Available-[long]$Plan.Unloaded)
    ($free-$NeedBytes-[long]$Plan.Floor) -ge [long]$Ticket.PhysicalBytes -and ([long]$Plan.Declared+$NeedBytes+[long]$Ticket.PhysicalBytes) -le [long]$Plan.Budget
}
function Assert-IW7QueueTurn($Context, [string]$Scope, [string]$Kind, [bool]$Shareable, [int]$ShortSeconds, $Plan=$null,
    $Resources=$null, [long]$PhysicalBytes=0) {
    # Called only when everything else admits a NEW lease. Throws the queue refusal, or returns.
    # Plan: the memory plan of this moment (Get-IW7ShareableMemoryPlan over every held lease).
    # Named resources (12 Nov 2026): an older ticket holds this request back only when
    #  - it names a resource this request names too (arrival order between jobs that cannot run together), or
    #  - it has waited AgingSeconds, is not declared long, and would no longer fit in memory beside this request
    #    (later requests stop taking memory so it can drain; before the aging time they may pass), or
    #  - it was written by a core before named resources (it needs the machine alone) and has waited AgingSeconds.
    # An older ticket that cannot fit even when every running lease has ended never holds anything back.
    if (!$Context -or !$Context.Queue) { return }
    if ($null -eq $Resources) { $Resources=Resolve-IW7RequestResources $Scope $Kind $Shareable $false $null }
    $policy=Get-IW7QueuePolicy
    $mine=Get-IW7QueueTicket $Context $Scope $Kind
    $ahead=@(Get-IW7TicketsAhead $Context $mine)
    if (!$ahead.Count) { return }
    $possible=@($ahead | Where-Object { Test-IW7TicketCanFit $_ $Plan })
    $passed=$ahead.Count-$possible.Count
    $named=@(); $memory=@()
    foreach ($t in $possible) {
        $legacy=Test-IW7LegacyRecord $t
        $aged=(($Context.NowMs-[long]$t.FirstMs)/1000) -ge $policy.AgingSeconds
        if (!$legacy -and (Get-IW7ResourceConflict $Resources (Get-IW7HeldResources $t))) { $named+=$t; continue }
        # 18 Nov 2026: an aged older ticket that does not fit even now (it waits for running leases to end, not for this request)
        # is passed by a request that fits now; it blocks again once it fits now, or after AgingSeconds * 3 (starvation guard).
        # 18 Nov 2026: a build or other short exclusive job that fits now is not held back by a waiting SESSION, however old: it holds its
        # memory for minutes, the session waits for other sessions to end anyway (a87: a lab build waited 33 minutes behind four sessions).
        # An older Build or Extract ticket that is aged still holds it back (a bake must be able to drain).
        if (!$Shareable -and $Kind -in @('Build','Extract') -and $t.Shareable -and !$legacy) { continue }
        # 18 Nov 2026: an older ticket that fits now and would not fit beside this request goes first, aged or not. It is granted at its next
        # ask (seconds); passing it let a younger build take the reservation that an older one had asked for first (b1, b4, b3, b2 in the
        # queued-builds test, 3 runs in 4).
        if (!$legacy -and !(Test-IW7LongRecord $t) -and (Test-IW7FitsBeside $t $Plan 0) -and !(Test-IW7FitsBeside $t $Plan $PhysicalBytes)) { $memory+=$t; continue }
        $drainsForMe=$legacy -or (Test-IW7FitsBeside $t $Plan 0) -or ((($Context.NowMs-[long]$t.FirstMs)/1000) -ge ($policy.AgingSeconds*3))
        if ($aged -and $drainsForMe -and ($legacy -or (!(Test-IW7LongRecord $t) -and !(Test-IW7FitsBeside $t $Plan $PhysicalBytes)))) { $memory+=$t }
    }
    if (!$Shareable -and $named.Count -and !$memory.Count -and $ShortSeconds -gt 0 -and
        !@($named | Where-Object { [double]$_.OvertakenSeconds+$ShortSeconds -gt $policy.MaxOvertakeSeconds }).Count) {
        $Context.Overtook=$named
        return
    }
    $blockers=@($possible | Where-Object { $t=$_; @($named+$memory | Where-Object { [object]::ReferenceEquals($_,$t) }).Count })
    if (!$blockers.Count) { return }
    $note=if ($passed) { " ($passed earlier request(s) that cannot fit now are passed)" } else { '' }
    throw ("Resource busy: waiting in turn: $($blockers.Count) earlier request(s) go first: $(Format-IW7Tickets $Context $blockers)$note. " +
        'Continue light work; retry when released.')
}
function Remove-IW7NeverFitTicket($Context, [string]$Message, [string]$Scope, [string]$Kind, [string]$Owner, [long]$PhysicalBytes) {
    # A request refused as never fitting leaves the queue at once and the refusal is logged. Never throws.
    try {
        if ($Context -and $Context.Queue) {
            $mine=Get-IW7QueueTicket $Context $Scope $Kind
            if ($mine) {
                $Context.Queue.Tickets=@($Context.Queue.Tickets | Where-Object { !([object]::ReferenceEquals($_,$mine)) })
                Save-IW7ResourceQueue $Context.Queue
            }
        }
        Add-IW7AdmissionLog ([pscustomobject]@{Event='refuse';Kind=$Kind;Shareable=$true;Short=0;Owner=$Owner;Scope=$Scope;
            Pid=(Get-IW7CallerPid);Place=0;Of=$(if ($Context -and $Context.Queue) { @($Context.Queue.Tickets).Count } else { 0 });
            WaitSeconds=0;NeverFits=$true;PhysicalBytes=$PhysicalBytes;Reason=$Message.Substring(0,[math]::Min(300,$Message.Length))})
    } catch { }
}
function Register-IW7QueueRefusal($Context, [string]$Message, [string]$Scope, [string]$Kind, [bool]$Shareable,
    [long]$PhysicalBytes, [int]$ShortSeconds, [string]$Owner, [bool]$Queueable=$true, $Resources=$null, [int]$Cores=0, [bool]$Long=$false) {
    # Refresh or create this request's ticket; return the refusal text with its place. Never throws.
    try {
        if ($null -eq $Resources) { $Resources=Resolve-IW7RequestResources $Scope $Kind $Shareable $false $null }
        $Resources=[string[]]@($Resources)
        if (!$Context -or !$Context.Queue -or !(Test-IW7RetryableRefusal $Message)) { return $Message }
        $queue=$Context.Queue
        $mine=Get-IW7QueueTicket $Context $Scope $Kind
        $callerPid=Get-IW7CallerPid
        $self=@(Find-IW7Process $Context.Processes $callerPid)[0]
        if ($Queueable -and $self -and $self.Image -and $self.CreatedUtc) {
            $parent=@(Find-IW7Process $Context.Processes $self.ParentPID | Where-Object { $_.Image -and $_.CreatedUtc -and
                ([datetimeoffset]$_.CreatedUtc) -le ([datetimeoffset]$self.CreatedUtc) })[0]
            $own=[pscustomobject]@{PID=$self.PID;CreatedUtc=$self.CreatedUtc;Image=$self.Image}
            $par=if ($parent) { [pscustomobject]@{PID=$parent.PID;CreatedUtc=$parent.CreatedUtc;Image=$parent.Image} } else { $null }
            if ($mine) {
                $mine.LastIntervalSeconds=[math]::Round(($Context.NowMs-[long]$mine.LastMs)/1000,1)
                $mine.LastMs=$Context.NowMs; $mine.Polls=[int]$mine.Polls+1
                $mine.Owner=$Owner; $mine.Shareable=$Shareable; $mine.PhysicalBytes=$PhysicalBytes; $mine.ShortSeconds=$ShortSeconds
                $mine.OwnerIdentity=$own; $mine.ParentIdentity=$par
                foreach ($f in @(@('Resources',$Resources),@('Cores',$Cores),@('Long',$Long))) {
                    Add-Member -InputObject $mine -NotePropertyName $f[0] -NotePropertyValue $f[1] -Force
                }
            } else {
                $queue.Seq=[long]$queue.Seq+1
                $mine=[pscustomobject]@{Seq=$queue.Seq;Scope=$Scope;Kind=$Kind;Shareable=$Shareable;PhysicalBytes=$PhysicalBytes;
                    ShortSeconds=$ShortSeconds;Owner=$Owner;OwnerIdentity=$own;ParentIdentity=$par;FirstMs=$Context.NowMs;LastMs=$Context.NowMs;
                    Polls=1;LastIntervalSeconds=0;OvertakenSeconds=0;Resources=$Resources;Cores=$Cores;Long=$Long}
                $queue.Tickets=@($queue.Tickets)+$mine
            }
            Save-IW7ResourceQueue $queue
        }
        $suffix=''; $place=0; $of=@($queue.Tickets).Count; $waited=0
        if ($mine -and @($queue.Tickets | Where-Object { [object]::ReferenceEquals($_,$mine) }).Count) {
            $ahead=@(Get-IW7TicketsAhead $Context $mine)
            $place=$ahead.Count+1; $waited=($Context.NowMs-[long]$mine.FirstMs)/1000
            $suffix=" Queue: place $place of $of, asked first $(Format-IW7Age $waited) ago"
            if ($ahead.Count -and $Message -notlike 'Resource busy: waiting in turn:*') { $suffix+="; ahead: $(Format-IW7Tickets $Context $ahead)" }
            $suffix+='.'
        }
        Add-IW7AdmissionLog ([pscustomobject]@{Event='refuse';Kind=$Kind;Shareable=$Shareable;Short=$ShortSeconds;Owner=$Owner;Scope=$Scope;
            Pid=(Get-IW7CallerPid);Place=$place;Of=$of;WaitSeconds=[math]::Round($waited,1);PhysicalBytes=$PhysicalBytes;Resources=$Resources;Long=$Long;
            Reason=$Message.Substring(0,[math]::Min(200,$Message.Length))})
        $Message+$suffix
    } catch { $Message }
}
function Complete-IW7QueueGrant($Context, [string]$Scope, [string]$Kind, [bool]$Shareable, [int]$ShortSeconds, [string]$Owner, $Resources=$null, [long]$PhysicalBytes=0, [bool]$Long=$false) {
    # After the lease is saved: drop this request's ticket and log the grant. Never throws.
    try {
        $wait=0.0; $polls=0; $ahead=0
        if ($Context -and $Context.Queue) {
            $mine=Get-IW7QueueTicket $Context $Scope $Kind
            $ahead=@(Get-IW7TicketsAhead $Context $mine).Count
            foreach ($t in @($Context.Overtook)) { $t.OvertakenSeconds=[double]$t.OvertakenSeconds+$ShortSeconds }
            if ($mine) {
                $wait=($Context.NowMs-[long]$mine.FirstMs)/1000; $polls=[int]$mine.Polls
                $Context.Queue.Tickets=@($Context.Queue.Tickets | Where-Object { !([object]::ReferenceEquals($_,$mine)) })
            }
            if ($mine -or @($Context.Overtook).Count) { Save-IW7ResourceQueue $Context.Queue }
        }
        Add-IW7AdmissionLog ([pscustomobject]@{Event='grant';Kind=$Kind;Shareable=$Shareable;Short=$ShortSeconds;Owner=$Owner;Scope=$Scope;
            Pid=(Get-IW7CallerPid);WaitSeconds=[math]::Round($wait,1);Asks=$polls;StillWaiting=$(if ($Context -and $Context.Queue) { @($Context.Queue.Tickets).Count } else { $null });
            Overtook=@($Context.Overtook).Count;PhysicalBytes=$PhysicalBytes;Resources=$(if ($null -ne $Resources) { [string[]]@($Resources) } else { $null });Long=$Long})
    } catch { }
}
function Get-IW7ResourceWaitReport {
    # Reads the admission log: grants in order, waits per owner, the longest wait. Read-only.
    param([string]$Path=(Get-IW7AdmissionLogPath), [datetime]$Since=[datetime]::MinValue, [datetime]$Until=[datetime]::MaxValue)
    $rows=@()
    foreach ($p in @(([IO.Path]::ChangeExtension($Path,'.1.jsonl')),$Path)) {
        if (![IO.File]::Exists($p)) { continue }
        foreach ($line in [IO.File]::ReadAllLines($p)) {
            if (!$line.Trim()) { continue }
            try { $r=$line | ConvertFrom-Json -ErrorAction Stop } catch { continue }
            $t=([datetimeoffset]$r.Utc).UtcDateTime
            if ($t -lt $Since.ToUniversalTime() -or $t -gt $Until.ToUniversalTime()) { continue }
            $r | Add-Member -NotePropertyName Time -NotePropertyValue $t -Force
            $rows+=$r
        }
    }
    $grants=@($rows | Where-Object Event -EQ 'grant')
    $perOwner=@($grants | Group-Object Owner | ForEach-Object {
        $w=@($_.Group | ForEach-Object { [double]$_.WaitSeconds })
        [pscustomobject]@{Owner=$_.Name;Grants=$_.Count;Waited=@($w | Where-Object { $_ -gt 0 }).Count;
            MeanWaitSeconds=[math]::Round(($w | Measure-Object -Average).Average,1);MaxWaitSeconds=($w | Measure-Object -Maximum).Maximum}
    } | Sort-Object MaxWaitSeconds -Descending)
    [pscustomobject]@{Grants=$grants;PerOwner=$perOwner;
        Longest=@($grants | Sort-Object { [double]$_.WaitSeconds } -Descending)[0];
        Refusals=@($rows | Where-Object Event -EQ 'refuse').Count;Expired=@($rows | Where-Object Event -EQ 'expire');
        Releases=@($rows | Where-Object Event -EQ 'release')}
}
function Enter-IW7ResourceLease {
    param([Parameter(Mandatory)][string]$Scope,
        [ValidateSet('Runtime','Build','Extract','Analysis')][string]$Kind,
        [Parameter(Mandatory)][long]$PhysicalBytes, [Parameter(Mandatory)][long]$CommitBytes,
        [Parameter(Mandatory)][ValidateLength(1,100)][string]$Owner,
        [string]$BaseClientImage, [switch]$RequireNewLease, [switch]$Shareable,
        [ValidateRange(0,120)][int]$ShortSeconds=0,
        # Named resources this job needs alone (see "Named resources" above); not given: the defaults of its kind.
        [string[]]$Resources, [ValidateRange(0,1024)][int]$Cores=0,
        # A long holder (soak, analysis, long compile): its waiting ticket never stops later requests for memory.
        [switch]$Long)
    $canonical = Get-IW7CanonicalScope $Scope
    $named = Resolve-IW7RequestResources $canonical $Kind ([bool]$Shareable) $PSBoundParameters.ContainsKey('Resources') $Resources
    if ($Long -and $ShortSeconds) { throw 'A request is either short or long.' }
    if ($PhysicalBytes -le 0 -or $CommitBytes -le 0) { throw 'A positive full-workload reservation is required.' }
    if ($Shareable -and ($Kind -ne 'Runtime' -or $BaseClientImage)) {
        throw 'Shareable is only valid on a Runtime reservation without BaseClientImage.'
    }
    if ($Shareable -and $ShortSeconds) { throw 'ShortSeconds is only valid on an exclusive reservation.' }
    if ($BaseClientImage) {
        if ($Kind -ne 'Runtime' -or ![IO.Path]::IsPathRooted($BaseClientImage) -or
            [IO.Path]::GetExtension($BaseClientImage) -ne '.exe') { throw 'A base client needs one absolute executable declared on a runtime reservation.' }
        $BaseClientImage=[IO.Path]::GetFullPath($BaseClientImage)
    }
    # Compile the native memory reader and list processes outside the lock: only registry work runs under it.
    # (RequireNewLease keeps its order: its refusal reads no process, so it lists inside the lock.) The warm-up
    # is best effort: a reader that cannot load still fails the snapshot under the lock, as before.
    try { Initialize-IW7ResourceMemory } catch { }
    # A list that aged over 3 s while waiting for the lock is taken again outside it (twice at most; then inside),
    # so a burst of waiters does not turn into a burst of WMI calls under the lock.
    $listing = if ($RequireNewLease) { $null } else { Get-IW7ProcessListing }
    $relists = 0
    do {
    $again = [ref]$false
    $granted = Invoke-IW7ResourceLock {
        if ($listing -and $relists -lt 2 -and $listing.Age.Elapsed.TotalSeconds -gt 3) { $again.Value = $true; return }
        $state = Read-IW7ResourceState
        if ($RequireNewLease -and @($state.Leases).Count) {
            throw 'A new resource lease was required; an existing reservation is retained. Do not retry without RequireNewLease.'
        }
        $listing = if ($listing) { Update-IW7ProcessListing $listing } else { Get-IW7ProcessListing }
        $processes = $listing.Processes
        $queue = Open-IW7ResourceQueue $processes -ListedMs $listing.Ms
        $same = @()
        try {
        $reclaim = @{ListedUtc=$listing.Utc}
        # Every request may run beside other leases now (named resources): another lease whose process identity
        # cannot be read right now is kept (held, its memory reserved) instead of failing this request. Only this
        # request's own lease keeps the strict refusal.
        $reclaim += @{TolerateOtherAmbiguity=$true; ExceptScope=$canonical; ExceptKind=$Kind}
        $script:IW7LeaseStateChanged = $false
        Remove-IW7FinishedRuntimeLeases $state $processes @reclaim
        $same = @($state.Leases | Where-Object { $_.Scope -eq $canonical -and $_.Kind -eq $Kind })
        $other = @($state.Leases | Where-Object { $_.Scope -ne $canonical -or $_.Kind -ne $Kind })
        if ($same.Count) {
            $sameFlag = $same[0].PSObject.Properties['Shareable']
            if ($Shareable -or ($sameFlag -and $sameFlag.Value)) {
                if ([bool]$Shareable -ne (Test-IW7ShareableRuntimeLease $same[0])) { throw 'Shareable declaration cannot change after reservation.' }
            }
        }
        # Named resources (12 Nov 2026): a request coexists with every lease that names nothing in common with it.
        if ($other.Count) {
            # Above the declared budget a new session never fits, whatever holds the machine now: refused at once
            # with the numbers, also while an exclusive build holds it (it used to be queued behind the build, 11 Nov).
            if ($Shareable -and !$same.Count) {
                $emptyPlan = Get-IW7ShareableMemoryPlan (Get-IW7ResourceSnapshot) @() $processes
                if ($PhysicalBytes -gt $emptyPlan.Budget) { Assert-IW7ShareableCanFit $emptyPlan $PhysicalBytes }
            }
            foreach ($held in $other) {
                $pair = Get-IW7ResourceConflict $named (Get-IW7HeldResources $held)
                if (!$pair) { continue }
                if ($Shareable -and (Test-IW7ShareableRuntimeLease $held) -and $pair.Mine -like 'runtime:*' -and $pair.Theirs -like 'runtime:*') {
                    throw "Resource busy: shareable Runtime scope overlaps the lease owned by $($held.Owner). Use a separate bench root."
                }
                throw ("Resource busy: $($held.Kind) owned by $($held.Owner). It holds '$($pair.Theirs)', which this request needs too ('$($pair.Mine)'). " +
                    'Continue light work; retry when released.')
            }
            $limit = Get-IW7ShareableRuntimeLeaseLimit
            if ($other.Count -ge $limit) {
                $names=@($other | ForEach-Object Owner)
                $shown=($names | Select-Object -First 5) -join ', '
                if ($names.Count -gt 5) { $shown += " and $($names.Count-5) more" }
                throw "Resource busy: cap of $limit leases side by side reached; owned by $shown. Continue light work; retry when released."
            }
            if ($Cores -gt 0 -and !$same.Count) {
                $usedCores = 0; foreach ($held in $other) { $usedCores += Get-IW7RecordCores $held }
                $haveCores = Get-IW7ProcessorCount
                if ($usedCores + $Cores -gt $haveCores) {
                    throw "Resource busy: not enough processor cores: running reservations declare $usedCores of $haveCores and this request needs $Cores. Continue light work; retry when released."
                }
            }
        }
        # Every other lease is reserved work, not a stranger: its labs and compilers are its own.
        $otherShareable = @($other)
        if ($same.Count -gt 1) { throw 'Duplicate lease; registry requires investigation.' }
        # Runtime re-entry is a lab transaction; builds must never nest/share a lease.
        if ($same.Count -and $Kind -ne 'Runtime') { throw 'Heavy job already reserved, including this worktree.' }
        if ($same.Count -and $BaseClientImage -and $same[0].BaseClientImage -ne $BaseClientImage) { throw 'Base client declaration cannot change after reservation.' }
        # A lab of another lease is reserved, not foreign: inside its runtime scope, registered by it, or started
        # below its owner (a check run that starts a lab under its own build lease).
        $index = $null; $otherRoots = $null
        $sharedLab = { param($p) foreach ($l in $otherShareable) {
            if (($l.Kind -eq 'Runtime' -and (Test-IW7ReservedProcess $p $l)) -or @($l.Processes | Where-Object { Test-IW7ResourceIdentity $_ $p }).Count) { return $true } }
            if (!$otherShareable.Count) { return $false }
            if (!$index) { $index = New-IW7ProcessIndex $processes; $otherRoots = New-IW7RootMap $otherShareable }
            return [bool](Test-IW7ProcessUnder $p $index $otherRoots) }
        $foreignLabs = @($processes | Where-Object { ($_.Lab -or $_.Name -eq 'iw7-paris-lab.exe') -and
            !(Test-IW7ProcessInScope $_ $canonical) -and !($same.Count -and (Test-IW7ReservedProcess $_ $same[0])) -and
            !($otherShareable.Count -and (& $sharedLab $_)) })
        if ($foreignLabs.Count) { throw 'An unreserved or foreign laboratory is running; wait for its owner to close it.' }
        if (!$same.Count -and @($processes | Where-Object { ($_.Lab -or $_.Name -eq 'iw7-paris-lab.exe' -or ($BaseClientImage -and $_.Image -eq $BaseClientImage)) -and
            !($otherShareable.Count -and (& $sharedLab $_)) }).Count) {
            throw 'Existing lab has no reservation. Close it through its owner before first admission.'
        }
        # A compiler, ZoneTool or Java that no held lease started is unreserved work: nothing is admitted beside it.
        # One below a held lease (its owner or a registered process up the parent chain) is that lease's own.
        # An MSBuild node kept for reuse whose build (its parent) has ended is idle, not a build: 22 Nov 2026, 15 such nodes of a
        # build run outside the scheduler refused every admission (two builds and the Forge cells) for about 15 minutes, 11.8 GB free.
        # While its build runs, the parent is alive and the node still counts.
        $livePids = @{}; foreach ($p in $processes) { $livePids[[int]$p.PID] = $true }
        $builders = @($processes | Where-Object { (Test-IW7BuilderProcess $_) -and !($_.IdleNode -and !$livePids.ContainsKey([int]$_.ParentPID)) })
        if ($builders.Count -and @($state.Leases).Count) {
            if (!$index) { $index = New-IW7ProcessIndex $processes }
            $allRoots = New-IW7RootMap @($state.Leases)
            $builders = @($builders | Where-Object { !(Test-IW7ProcessUnder $_ $index $allRoots) })
        }
        if ($builders.Count) { throw 'An existing compiler/extractor/Java analysis is running; wait before heavy admission.' }
        $resident = 0L; $committed = 0L
        if ($same.Count) {
            $lease = $same[0]
            $PhysicalBytes = [math]::Max($PhysicalBytes, [long]$lease.PhysicalBytes)
            $CommitBytes = [math]::Max($CommitBytes, [long]$lease.CommitBytes)
            foreach ($p in @(Get-IW7LeaseLiveProcesses $lease $processes)) {
                $resident += $p.WorkingSet; $committed += $p.PrivateBytes
            }
        }
        $snapshot = Get-IW7ResourceSnapshot
        $budget = Test-IW7ResourceBudget $snapshot ([math]::Max(0L,$PhysicalBytes-$resident)) ([math]::Max(0L,$CommitBytes-$committed))
        # Admission by memory (decision 2026-11-10). A re-entry that does not grow the
        # declaration adds no demand and is never refused here; nothing is saved on refusal.
        $queuePlan = $null
        if ($Shareable -and (!$same.Count -or $PhysicalBytes -gt [long]$same[0].PhysicalBytes)) {
            $plan = Get-IW7ShareableMemoryPlan $snapshot $other $processes -RecordPeaks
            $queuePlan = $plan
            # A new request that cannot fit even after every running lease ends: refused now.
            if (!$same.Count) { Assert-IW7ShareableCanFit $plan $PhysicalBytes }
            Assert-IW7ShareableMemoryAdmission $plan $PhysicalBytes ([math]::Max(0L,$PhysicalBytes-$resident))
        } elseif (!$same.Count -and $other.Count) {
            # A build, an analysis or an exclusive session beside other leases is admitted by memory too (alone, as
            # before, it is admitted whatever the memory: it is the only one asking).
            $plan = Get-IW7ShareableMemoryPlan $snapshot $other $processes -RecordPeaks
            $queuePlan = $plan
            Assert-IW7ShareableMemoryAdmission $plan $PhysicalBytes $PhysicalBytes
        }
        # Waiting order: a new lease that would be admitted still waits for older tickets that conflict with it
        # (a shared name, or memory once they have waited the aging time); the others are passed.
        if (!$same.Count) {
            if (!$queuePlan) { $queuePlan = Get-IW7ShareableMemoryPlan $snapshot @($other) $processes -RecordPeaks }
            Assert-IW7QueueTurn $queue $canonical $Kind ([bool]$Shareable) $ShortSeconds $queuePlan $named $PhysicalBytes
        }
        } catch {
            $message = $_.Exception.Message
            # A reclaim (or a childless mark) is saved also when this request is refused. Until 12 Nov 2026 it was
            # saved only by a grant, so a dead lease stayed in leases.json while every request was refused for
            # another reason: a build at the head of the queue waited 2 h behind two finished sessions.
            if ($script:IW7LeaseStateChanged) { try { Save-IW7ResourceState $state } catch { } ; $script:IW7LeaseStateChanged = $false }
            # A request that can never fit is refused at once: its ticket leaves the queue.
            if ($message -like 'Refused: this session can never fit*') {
                Remove-IW7NeverFitTicket $queue $message $canonical $Kind $Owner $PhysicalBytes
                throw
            }
            # Re-entry of an existing lease (or a duplicate of it) holds already: never queued.
            $queueable = !@($same).Count
            $augmented = Register-IW7QueueRefusal $queue $message $canonical $Kind ([bool]$Shareable) $PhysicalBytes $ShortSeconds $Owner $queueable $named $Cores ([bool]$Long)
            if ($augmented -ceq $message) { throw }
            throw $augmented
        }
        if (!$same.Count) {
            $identity = @($processes | Where-Object PID -EQ (Get-IW7CallerPid))[0]   # $PID in production; a seam for tests
            if (!$identity.Image -or !$identity.CreatedUtc) { throw 'Launcher identity unavailable.' }
            $lease = [pscustomobject]@{Token=[guid]::NewGuid().ToString('N');Scope=$canonical;Kind=$Kind;Owner=$Owner;
                OwnerIdentity=$identity;CreatedUtc=(Get-IW7SchedulerUtcNow).ToString('o');Phase='Pending';
                PhysicalBytes=$PhysicalBytes;CommitBytes=$CommitBytes;BaseClientImage=$BaseClientImage;Shareable=[bool]$Shareable;Processes=@()}
            if ($ShortSeconds) { Add-Member -InputObject $lease -NotePropertyName ShortSeconds -NotePropertyValue $ShortSeconds }
            Add-Member -InputObject $lease -NotePropertyName Resources -NotePropertyValue ([string[]]@($named))
            Add-Member -InputObject $lease -NotePropertyName Cores -NotePropertyValue $Cores
            Add-Member -InputObject $lease -NotePropertyName Long -NotePropertyValue ([bool]$Long)
            $state.Leases = @($state.Leases) + $lease
        }
        $lease.PhysicalBytes=$PhysicalBytes; $lease.CommitBytes=$CommitBytes
        Add-Member -InputObject $lease -NotePropertyName MemoryObservation -NotePropertyValue (
            [pscustomobject]@{Snapshot=$snapshot;Budget=$budget}) -Force
        Save-IW7ResourceState $state
        if (!$same.Count) { Complete-IW7QueueGrant $queue $canonical $Kind ([bool]$Shareable) $ShortSeconds $Owner $named $PhysicalBytes ([bool]$Long) }
        $lease
    }
    if ($again.Value) { $relists++; $listing = Get-IW7ProcessListing }
    } while ($again.Value)
    $granted
}
function Add-IW7ResourceProcess {
    param([Parameter(Mandatory)][string]$Token, [Parameter(Mandatory)][int]$ProcessId)
    # Registration and release keep their process list inside the lock (a child may have just started) and
    # wait longer for it: a lease holder must never fail to register or release because others are queued.
    Invoke-IW7ResourceLock -WaitSeconds 300 {
        $state=Read-IW7ResourceState
        $lease=@($state.Leases | Where-Object Token -EQ $Token)
        if ($lease.Count -ne 1) { throw 'Resource lease not found.' }
        $processes=@(Get-IW7ResourceProcesses)
        $identity=@($processes | Where-Object PID -EQ $ProcessId)
        if ($identity.Count -ne 1 -or !$identity[0].Image -or !$identity[0].CreatedUtc) { throw 'Child identity unavailable; reservation retained.' }
        if ($lease[0].Kind -eq 'Runtime' -and !(Test-IW7ReservedProcess $identity[0] $lease[0])) {
            throw 'Runtime child is outside its reserved lab.'
        }

        $lease[0].Processes=@($lease[0].Processes | Where-Object PID -NE $ProcessId) + $identity[0]
        $lease[0].Phase='Running'
        Save-IW7ResourceState $state
    }
}
function Exit-IW7ResourceLease {
    param([Parameter(Mandatory)][string]$Token)
    Invoke-IW7ResourceLock -WaitSeconds 300 {
        $state=Read-IW7ResourceState
        $lease=@($state.Leases | Where-Object Token -EQ $Token)
        if (!$lease.Count) { return }
        $processes=@(Get-IW7ResourceProcesses)
        if (@(Get-IW7LeaseLiveProcesses $lease[0] $processes).Count) { throw 'Reserved child is still alive; lease retained.' }
        if ($lease[0].Kind -eq 'Runtime') {
            if (@($processes | Where-Object { Test-IW7ReservedProcess $_ $lease[0] }).Count) { throw 'Unattached lab process is alive; lease retained.' }
        } else {
            $owner=@($processes | Where-Object PID -EQ $lease[0].OwnerIdentity.PID)
            if ($owner.Count -and (!$owner[0].Image -or !$owner[0].CreatedUtc)) { throw 'Heavy job owner identity unavailable; lease retained.' }
            if ($owner.Count -and (Get-IW7CallerPid) -ne $owner[0].PID -and (Test-IW7ResourceIdentity $lease[0].OwnerIdentity $owner[0])) { throw 'Heavy job owner is still alive.' }
            # Only this lease's own compilers keep it (below its owner or a registered process); another lease's
            # build running beside it no longer does (named resources, 12 Nov 2026).
            $builders=@($processes | Where-Object { Test-IW7BuilderProcess $_ })
            if ($builders.Count) {
                $index=New-IW7ProcessIndex $processes; $roots=New-IW7RootMap @($lease[0])
                if (@($builders | Where-Object { Test-IW7ProcessUnder $_ $index $roots }).Count) { throw 'Heavy child may still be alive; lease retained.' }
            }
        }
        $releasePeaks=Read-IW7LeasePeaks
        $state.Leases=@($state.Leases | Where-Object Token -NE $Token)
        Save-IW7ResourceState $state
        if (@($releasePeaks.Keys | Where-Object { (Get-IW7PeakToken $_) -eq [string]$Token }).Count) { $kept=@{}; foreach ($k in @($releasePeaks.Keys)) { $tk=Get-IW7PeakToken $k; if ($tk -ne [string]$Token -and @($state.Leases | Where-Object Token -EQ $tk).Count) { $kept[$k]=$releasePeaks[$k] } }; Save-IW7LeasePeaks $kept }
        try {
            $held=((Get-IW7SchedulerUtcNow)-([datetimeoffset]$lease[0].CreatedUtc).UtcDateTime).TotalSeconds
            $short=$lease[0].PSObject.Properties['ShortSeconds']
            $shortValue=if ($short) { [int]$short.Value } else { 0 }
            Add-IW7AdmissionLog ([pscustomobject]@{Event='release';Kind=$lease[0].Kind;Shareable=(Test-IW7ShareableRuntimeLease $lease[0]);
                Short=$shortValue;Owner=$lease[0].Owner;Scope=$lease[0].Scope;HeldSeconds=[math]::Round($held,1);
                Overran=[bool]($shortValue -and $held -gt $shortValue);Declared=[long]$lease[0].PhysicalBytes;PeakWorkingSet=$(if ($releasePeaks.ContainsKey([string]$Token)) { [long]$releasePeaks[[string]$Token] } else { $null })})
        } catch { }
    }
}
function Get-IW7TicketWhy($Ticket, $Plan, $Leases, [long]$NowMs) {
    # One line: why this ticket waits, with the numbers (Status, display only).
    $policy=Get-IW7QueuePolicy
    $wait=($NowMs-[long]$Ticket.FirstMs)/1000
    $kind=if ($Ticket.Shareable) { 'Runtime shareable' } else { $Ticket.Kind }
    $head="'$($Ticket.Owner)' ($kind, waiting $(Format-IW7Age $wait))"
    $res=@(Get-IW7HeldResources $Ticket)
    $long=if (Test-IW7LongRecord $Ticket) { ' (declared long)' } else { '' }
    $head+=$long
    # Named resources: the holders it really waits for, with the name they share.
    $conflicts=@(foreach ($l in @($Leases)) { $pair=Get-IW7ResourceConflict $res (Get-IW7HeldResources $l); if ($pair) { [pscustomobject]@{Lease=$l;Pair=$pair} } })
    if ($conflicts.Count) {
        $shown=(@($conflicts | Select-Object -First 3 | ForEach-Object { "'$($_.Lease.Owner)' ($($_.Lease.Kind), holds '$($_.Pair.Theirs)')" }) -join ', ')
        if ($conflicts.Count -gt 3) { $shown+=" and $($conflicts.Count-3) more" }
        return "$head needs '$($conflicts[0].Pair.Mine)', held by $shown."
    }
    $need=[long]$Ticket.PhysicalBytes
    $free=[math]::Max(0L,[long]$Plan.Available-[long]$Plan.Unloaded)
    $reach=Get-IW7ShareableReachBytes $Plan
    $numbers="needs $(Format-IW7Gb $need), free $(Format-IW7Gb $free) ($(Format-IW7Gb $Plan.Available) available minus $(Format-IW7Gb $Plan.Unloaded) still to be taken), held $(Format-IW7Gb $Plan.Declared) by $(@($Leases).Count) running reservation(s)"
    if (!$Ticket.Shareable) {
        if (!@($Leases).Count) { return "$head shares nothing that is held and nothing is held: its next ask is granted unless an older request that conflicts with it goes first." }
        if ($need -le $free -and $Plan.Declared+$need -le $Plan.Budget) { return "$head $numbers. It shares nothing that is held and fits now: its next ask is granted unless an older request that conflicts with it goes first." }
        return "$head $numbers. It shares nothing that is held and waits for memory; alone it is admitted whatever the memory."
    }
    if ($need -gt $reach) {
        return "$head $numbers. It cannot fit as things stand (at most $(Format-IW7Gb $reach) can come free by waiting): later requests that fit go first; asked again, it is refused."
    }
    if ($need -le $free-[long]$Plan.Floor -and $Plan.Declared+$need -le $Plan.Budget) { return "$head $numbers. It fits now: its next ask is granted unless an older request goes first." }
    $aged=$wait -ge $policy.AgingSeconds
    $rule=if ($aged) { 'it has waited over the aging time: later sessions wait behind it' } else { "later sessions that fit may pass it for another $(Format-IW7Age ($policy.AgingSeconds-$wait))" }
    "$head $numbers. It fits once running sessions end; $rule."
}
function Get-IW7ResourceStatus {
    # Display only: processes are listed outside the lock (Get-IW7ProcessListing); a failed listing is shown
    # without the per-process parts, as before.
    $listing=$null
    $snapshot=Get-IW7ResourceSnapshot
    try { $listing=Get-IW7ProcessListing } catch { $listing=$null }
    Invoke-IW7ResourceLock -WaitSeconds 300 {
        $state=Read-IW7ResourceState
        # Display only (never saved): a lease without the flag is exclusive.
        foreach ($lease in @($state.Leases)) {
            # Display only: what it holds by name (an older core's lease holds the machine), read before the flag below.
            Add-Member -InputObject $lease -NotePropertyName Holds -NotePropertyValue @(Get-IW7HeldResources $lease) -Force
            if (!$lease.PSObject.Properties['Shareable']) { Add-Member -InputObject $lease -NotePropertyName Shareable -NotePropertyValue $false }
        }
        # Why a shareable caller waits: reserve, declared total, remaining declared
        # budget, measured available memory and the promised-but-untaken part.
        $plan=$null; $unloaded=$null; $processes=$null
        try {
            if (!$listing) { throw 'Process listing unavailable.' }
            $processes=$listing.Processes; $plan=Get-IW7ShareableMemoryPlan $snapshot @($state.Leases) $processes; $unloaded=$plan.Unloaded
        }
        catch { $plan=Get-IW7ShareableMemoryPlan $snapshot @($state.Leases) @() }
        # Waiting order, display only: nothing is saved by Status.
        $queue=Open-IW7ResourceQueue $processes -ReadOnly -ListedMs $(if ($listing) { $listing.Ms } else { $null })
        $nowUtc=Get-IW7SchedulerUtcNow
        foreach ($lease in @($state.Leases)) {
            $age=$null; try { $age=[math]::Round(($nowUtc-([datetimeoffset]$lease.CreatedUtc).UtcDateTime).TotalSeconds) } catch { }
            Add-Member -InputObject $lease -NotePropertyName HeldSeconds -NotePropertyValue $age -Force
        }
        $place=0
        $waiting=@(if ($queue.Queue) { foreach ($t in @($queue.Queue.Tickets)) { $place++
            [pscustomobject]@{Place=$place;Owner=$t.Owner;Kind=$t.Kind;Shareable=[bool]$t.Shareable;ShortSeconds=[int]$t.ShortSeconds;
                Scope=$t.Scope;PhysicalBytes=[long]$t.PhysicalBytes;WaitingSeconds=[math]::Round(($queue.NowMs-[long]$t.FirstMs)/1000);
                LastAskedSecondsAgo=[math]::Round(($queue.NowMs-[long]$t.LastMs)/1000);Asks=[int]$t.Polls;CallerPid=$t.OwnerIdentity.PID;
                Resources=@(Get-IW7HeldResources $t);Long=(Test-IW7LongRecord $t);
                CanFit=[bool](Test-IW7TicketCanFit $t $plan);Why=(Get-IW7TicketWhy $t $plan @($state.Leases) $queue.NowMs)} } })
        $why=if ($waiting.Count) { "Head of queue: $($waiting[0].Why)" } else { 'Queue empty.' }
        [pscustomobject]@{Why=$why;Snapshot=$snapshot;Budget=(Test-IW7ResourceBudget $snapshot 0 0);Leases=@($state.Leases);Queue=$waiting;
            ShareableReachBytes=(Get-IW7ShareableReachBytes $plan);
            ShareableRuntimeLimit=(Get-IW7ShareableRuntimeLeaseLimit);
            ShareableReserveBytes=$plan.Reserve;ShareableFloorBytes=$plan.Floor;ShareableDeclaredBytes=$plan.Declared;
            ShareableRemainingDeclaredBytes=[math]::Max(0L,$plan.Budget-$plan.Declared);
            ShareableAvailableBytes=$plan.Available;ShareableUnloadedBytes=$unloaded}
    }
}
function Invoke-IW7ResourceJob {
    param([Parameter(Mandatory)][scriptblock]$Body,[Parameter(Mandatory)][string]$Scope,
        [ValidateSet('Build','Extract','Analysis')][string]$Kind='Build',
        [long]$PhysicalBytes=4GB,[long]$CommitBytes=6GB,[string]$Owner='native build',
        [scriptblock]$BeforeReleaseCheck=$null,[object]$OriginalContext=$null,[object]$RetentionRoot=$null,
        [string[]]$Resources,[ValidateRange(0,1024)][int]$Cores=0,[switch]$Long)
    # Named resources (12 Nov 2026) are passed through; not given, the kind's defaults apply.
    $private:jobNamed=@{}
    foreach ($private:jobKey in @('Resources','Cores','Long')) { if ($PSBoundParameters.ContainsKey($private:jobKey)) { $private:jobNamed[$private:jobKey]=$PSBoundParameters[$private:jobKey] } }
    if ($PSBoundParameters.ContainsKey('BeforeReleaseCheck') -or $PSBoundParameters.ContainsKey('OriginalContext') -or
        $PSBoundParameters.ContainsKey('RetentionRoot')) {
        foreach ($private:jobArgument in @('BeforeReleaseCheck','OriginalContext','RetentionRoot')) {
            if (!$PSBoundParameters.ContainsKey($private:jobArgument) -or $null -eq $PSBoundParameters[$private:jobArgument]) {
                throw 'BeforeReleaseCheck, OriginalContext and RetentionRoot must be supplied together and non-null.'
            }
        }
        $private:jobNames=@('ResourceJobLease','ResourceJobFirstErrorRecord','ResourceJobFirstException',
            'ResourceJobSecondaryErrors','ResourceJobReleaseAttempted','ResourceJobReleaseReturned')
        if ($OriginalContext -isnot [Management.Automation.PSCustomObject] -or
            @($OriginalContext.PSObject.Properties).Count -ne 6) { throw 'OriginalContext requires the fresh six-slot data view.' }
        $private:jobSlots=@{}
        foreach ($private:jobName in $private:jobNames) {
            $private:jobSlot=$OriginalContext.PSObject.Properties[$private:jobName]
            if ($null -eq $private:jobSlot -or $private:jobSlot.Name -cne $private:jobName -or
                $private:jobSlot.GetType() -ne [Management.Automation.PSNoteProperty] -or
                !$private:jobSlot.IsGettable -or !$private:jobSlot.IsSettable) { throw 'Only mutable original note-property view slots are accepted.' }
            $private:jobSlots[$private:jobName]=$private:jobSlot
        }
        foreach ($private:jobName in $private:jobNames[0..3]) {
            if ($null -ne $private:jobSlots[$private:jobName].Value) { throw 'OriginalContext view is already used or malformed.' }
        }
        foreach ($private:jobName in $private:jobNames[4..5]) {
            if ($private:jobSlots[$private:jobName].Value -isnot [bool] -or $private:jobSlots[$private:jobName].Value) {
                throw 'Fresh Boolean release mirrors are required.'
            }
        }
        # Standard CLR property access bypasses any added PowerShell accessor.
        $private:jobTypeMethod=[object].GetMethod('GetType')
        if ($private:jobTypeMethod.Invoke($RetentionRoot,$null) -ne [Management.Automation.PSVariable]) { throw 'The actual caller PSVariable is required.' }
        $private:jobRoot=$RetentionRoot
        $private:jobRootValue=[Management.Automation.PSVariable].GetProperty('Value')
        $private:jobRootOptions=[Management.Automation.PSVariable].GetProperty('Options')
        $private:jobRootName=[Management.Automation.PSVariable].GetProperty('Name').GetValue($private:jobRoot)
        $private:jobInitialOptions=$private:jobRootOptions.GetValue($private:jobRoot)
        if ($private:jobRootName -cnotmatch '\A[A-Za-z_][A-Za-z0-9_]{0,63}\z' -or
            $null -ne $private:jobRootValue.GetValue($private:jobRoot) -or
            [Management.Automation.PSVariable].GetProperty('Attributes').GetValue($private:jobRoot).Count -ne 0 -or
            ($private:jobInitialOptions -band ([Management.Automation.ScopedItemOptions]::ReadOnly -bor
                [Management.Automation.ScopedItemOptions]::Constant)) -ne 0) { throw 'A fresh mutable empty caller root is required.' }
        $private:jobDomainKey='IW7.ResourceJob.RetainedRelease.'+$private:jobRootName
        if (![object]::ReferenceEquals((Get-Variable -Name $private:jobRootName -ErrorAction SilentlyContinue),$private:jobRoot) -or
            ![object]::ReferenceEquals([AppDomain]::CurrentDomain.GetData($private:jobDomainKey),$private:jobRoot)) {
            throw 'The same registered caller variable and AppDomain witness are required before admission.'
        }
        # Only private writers can mutate these containers. The hook gets a view.
        $private:jobContext=$OriginalContext
        $private:jobJournal=[Collections.Generic.List[object]]::new(4)
        $private:jobSecondary=[Collections.Generic.List[Management.Automation.ErrorRecord]]::new(4)
        $private:jobJournalView=$private:jobJournal.AsReadOnly()
        $private:jobSecondaryView=$private:jobSecondary.AsReadOnly()
        $private:jobEvidence=[object[]]::new(4)
        $private:jobJournalCount=0
        $private:jobStore=[Collections.Generic.Dictionary[string,object]]::new(16,[StringComparer]::Ordinal)
        foreach ($private:jobKey in @('Lease','Token','TokenSlot','FirstErrorRecord','FirstException','OverflowErrorRecord','OverflowException')) {
            $private:jobStore[$private:jobKey]=$null
        }
        foreach ($private:jobKey in @('ReleaseAttempted','ReleaseReturned','ViewContradiction','JournalOverflow')) { $private:jobStore[$private:jobKey]=$false }
        $private:jobStore['OriginalContext']=$private:jobContext
        $private:jobSlotArray=[Management.Automation.PSNoteProperty[]]::new(6)
        for ($private:jobIndex=0;$private:jobIndex-lt6;$private:jobIndex++) { $private:jobSlotArray[$private:jobIndex]=$private:jobSlots[$private:jobNames[$private:jobIndex]] }
        $private:jobStore['OriginalSlots']=[array]::AsReadOnly($private:jobSlotArray)
        $private:jobStore['Journal']=$private:jobJournalView
        $private:jobStore['SecondaryErrors']=$private:jobSecondaryView
        $private:jobOwner=[Collections.ObjectModel.ReadOnlyDictionary[string,object]]::new($private:jobStore)
        $private:jobExpected=@{}
        foreach ($private:jobName in $private:jobNames) { $private:jobExpected[$private:jobName]=$private:jobSlots[$private:jobName].Value }
        $private:jobProjection=@{ResourceJobLease='Lease';ResourceJobFirstErrorRecord='FirstErrorRecord';ResourceJobFirstException='FirstException';
            ResourceJobSecondaryErrors='SecondaryErrors';ResourceJobReleaseAttempted='ReleaseAttempted';ResourceJobReleaseReturned='ReleaseReturned'}
        $private:jobRootValue.SetValue($private:jobRoot,$private:jobOwner)
        $private:jobBoundOptions=$private:jobInitialOptions -bor [Management.Automation.ScopedItemOptions]::ReadOnly
        $private:jobRootOptions.SetValue($private:jobRoot,$private:jobBoundOptions)
        if (![object]::ReferenceEquals($private:jobRootValue.GetValue($private:jobRoot),$private:jobOwner) -or
            $private:jobRootOptions.GetValue($private:jobRoot) -ne $private:jobBoundOptions -or
            ![object]::ReferenceEquals([AppDomain]::CurrentDomain.GetData($private:jobDomainKey),$private:jobRoot)) { throw 'Durable caller binding failed before admission.' }

        # Dot-invoked private helpers run here; external Body/hook child scopes
        # cannot resolve the private writers by ordinary variable resolution.
        $private:jobProject={
            foreach ($private:jobName in $private:jobNames) {
                $private:jobSlot=$private:jobSlots[$private:jobName]
                $private:jobOld=$private:jobExpected[$private:jobName]
                $private:jobSame=[object]::ReferenceEquals($private:jobContext.PSObject.Properties[$private:jobName],$private:jobSlot)
                if ($private:jobSame) {
                    if ($private:jobName -cin $private:jobNames[4..5]) {
                        $private:jobSame=$private:jobSlot.Value -is [bool] -and $private:jobSlot.Value -eq $private:jobOld
                    } else { $private:jobSame=[object]::ReferenceEquals($private:jobSlot.Value,$private:jobOld) }
                }
                if (!$private:jobSame) { $private:jobStore['ViewContradiction']=$true;continue }
                $private:jobNew=$private:jobStore[$private:jobProjection[$private:jobName]]
                $private:jobSlot.Value=$private:jobNew
                $private:jobExpected[$private:jobName]=$private:jobNew
            }
        }
        $private:jobRecordError={
            param([Management.Automation.ErrorRecord]$jobCapturedRecord,[string]$jobCapturedFrontier)
            # Capture authority before any fallible projection to caller mirrors.
            if ($null -eq $private:jobStore['FirstErrorRecord']) {
                $private:jobStore['FirstErrorRecord']=$jobCapturedRecord
                $private:jobStore['FirstException']=$jobCapturedRecord.Exception
            }
            if ($private:jobJournalCount -ge 4) {
                $private:jobStore['JournalOverflow']=$true
                if ($null -eq $private:jobStore['OverflowErrorRecord']) {
                    $private:jobStore['OverflowErrorRecord']=$jobCapturedRecord;$private:jobStore['OverflowException']=$jobCapturedRecord.Exception
                }
                return
            }
            $private:jobRow=[Collections.Generic.Dictionary[string,object]]::new(4,[StringComparer]::Ordinal)
            $private:jobRow['Ordinal']=$private:jobJournalCount
            $private:jobRow['Frontier']=$jobCapturedFrontier
            $private:jobRow['ErrorRecord']=$jobCapturedRecord
            $private:jobRow['Exception']=$jobCapturedRecord.Exception
            $private:jobEntry=[Collections.ObjectModel.ReadOnlyDictionary[string,object]]::new($private:jobRow)
            $private:jobJournal.Add($private:jobEntry)
            $private:jobEvidence[$private:jobJournalCount]=[object[]]@($private:jobEntry,$jobCapturedRecord,$jobCapturedRecord.Exception,$jobCapturedFrontier)
            if ($private:jobJournalCount -gt 0) { $private:jobSecondary.Add($jobCapturedRecord) }
            $private:jobJournalCount++
            . $private:jobProject
        }
        $private:jobAssert={
            param([switch]$jobCheckToken)
            if (![object]::ReferenceEquals($RetentionRoot,$private:jobRoot) -or
                ![object]::ReferenceEquals($private:jobRootValue.GetValue($private:jobRoot),$private:jobOwner) -or
                $private:jobRootOptions.GetValue($private:jobRoot) -ne $private:jobBoundOptions -or
                ![object]::ReferenceEquals([AppDomain]::CurrentDomain.GetData($private:jobDomainKey),$private:jobRoot)) { throw 'Original durable owner/root binding changed.' }
            if ($private:jobStore['JournalOverflow'] -or $private:jobStore['ViewContradiction'] -or
                ![object]::ReferenceEquals($OriginalContext,$private:jobContext) -or
                ![object]::ReferenceEquals($private:jobStore['Journal'],$private:jobJournalView) -or
                ![object]::ReferenceEquals($private:jobStore['SecondaryErrors'],$private:jobSecondaryView) -or
                $private:jobJournal.Count -ne $private:jobJournalCount -or
                $private:jobSecondary.Count -ne [Math]::Max(0,$private:jobJournalCount-1)) { throw 'Original error journal/view state changed.' }
            for ($private:jobIndex=0;$private:jobIndex-lt$private:jobJournalCount;$private:jobIndex++) {
                $private:jobSeen=$private:jobJournal[$private:jobIndex];$private:jobSaved=$private:jobEvidence[$private:jobIndex]
                if (![object]::ReferenceEquals($private:jobSeen,$private:jobSaved[0]) -or $private:jobSeen.Count-ne4 -or
                    $private:jobSeen['Ordinal'] -isnot [int] -or $private:jobSeen['Ordinal'] -ne $private:jobIndex -or
                    $private:jobSeen['Frontier'] -isnot [string] -or ![string]::Equals($private:jobSeen['Frontier'],$private:jobSaved[3],[StringComparison]::Ordinal) -or
                    ![object]::ReferenceEquals($private:jobSeen['ErrorRecord'],$private:jobSaved[1]) -or
                    ![object]::ReferenceEquals($private:jobSeen['Exception'],$private:jobSaved[2]) -or
                    ($private:jobIndex-gt0-and![object]::ReferenceEquals($private:jobSecondary[$private:jobIndex-1],$private:jobSaved[1]))) { throw 'Committed original error-journal prefix differs.' }
            }
            if ($private:jobJournalCount-gt0-and
                (![object]::ReferenceEquals($private:jobStore['FirstErrorRecord'],$private:jobEvidence[0][1]) -or
                 ![object]::ReferenceEquals($private:jobStore['FirstException'],$private:jobEvidence[0][2]))) { throw 'First original ErrorRecord/Exception changed.' }
            foreach ($private:jobName in $private:jobNames) {
                if (![object]::ReferenceEquals($private:jobContext.PSObject.Properties[$private:jobName],$private:jobSlots[$private:jobName])) { throw 'Original view property removed or replaced.' }
                $private:jobValue=$private:jobSlots[$private:jobName].Value
                if ($private:jobName -cin $private:jobNames[4..5]) {
                    if ($private:jobValue -isnot [bool] -or $private:jobValue -ne $private:jobExpected[$private:jobName]) { throw 'Original Boolean view mirror changed.' }
                } elseif (![object]::ReferenceEquals($private:jobValue,$private:jobExpected[$private:jobName])) { throw 'Original view reference changed.' }
            }
            if ($jobCheckToken) {
                $private:jobLease=$private:jobStore['Lease']
                if ($null-eq$private:jobLease-or![object]::ReferenceEquals($private:jobLease.PSObject.Properties['Token'],$private:jobStore['TokenSlot'])) { throw 'Original lease/token property changed.' }
                $private:jobLiveToken=$private:jobStore['TokenSlot'].Value
                if ($private:jobLiveToken -isnot [string] -or $private:jobLiveToken -cnotmatch '\A[0-9a-f]{32}\z' -or
                    ![string]::Equals($private:jobLiveToken,$private:jobStore['Token'],[StringComparison]::Ordinal)) { throw 'The live original lease token must remain one exact scalar string.' }
            }
        }
        . $private:jobProject
        . $private:jobAssert
        $private:jobProcess=$null;$private:jobPriority=$null
        $private:jobPriorityCaptured=$false;$private:jobPriorityRestored=$false;$private:jobHookApproved=$false
        try {
            $private:jobStore['Lease']=Enter-IW7ResourceLease -Scope $Scope -Kind $Kind -PhysicalBytes $PhysicalBytes -CommitBytes $CommitBytes -Owner $Owner @private:jobNamed
            # The caller's root already owns this actual lease, before mirrors/getters.
            $private:jobLease=$private:jobStore['Lease']
            if ($null-eq$private:jobLease) { throw 'Actual returned lease required.' }
            $private:jobTokenSlot=$private:jobLease.PSObject.Properties['Token']
            if ($null-eq$private:jobTokenSlot-or$private:jobTokenSlot.GetType()-ne[Management.Automation.PSNoteProperty]) { throw 'Original scalar lease-token data property required.' }
            $private:jobStore['TokenSlot']=$private:jobTokenSlot
            $private:jobLiveToken=$private:jobTokenSlot.Value
            if ($private:jobLiveToken -isnot [string] -or $private:jobLiveToken -cnotmatch '\A[0-9a-f]{32}\z') { throw 'One original32hex scalar token required.' }
            $private:jobStore['Token']=$private:jobLiveToken
            . $private:jobProject
            . $private:jobAssert -jobCheckToken
            $private:jobProcess=Get-Process -Id $PID
            $private:jobPriority=$private:jobProcess.PriorityClass
            if ($private:jobPriority -isnot [Diagnostics.ProcessPriorityClass]) { throw 'Original host priority is unknown.' }
            $private:jobPriorityCaptured=$true
            $private:jobProcess.PriorityClass='BelowNormal'
            . $private:jobAssert -jobCheckToken
            & $Body
            . $private:jobAssert -jobCheckToken
        } catch { . $private:jobRecordError -jobCapturedRecord $_ -jobCapturedFrontier 'SetupBody' }
        finally {
            if ($null-ne$private:jobStore['Lease']) {
                if ($private:jobPriorityCaptured) {
                    try {
                        $private:jobProcess.PriorityClass=$private:jobPriority
                        if ($private:jobProcess.PriorityClass-ne$private:jobPriority) { throw 'Original priority restoration readback differs.' }
                        $private:jobPriorityRestored=$true
                    } catch { . $private:jobRecordError -jobCapturedRecord $_ -jobCapturedFrontier 'Priority' }
                }
                try {
                    . $private:jobAssert -jobCheckToken
                    $private:jobHookResult=& $BeforeReleaseCheck $private:jobContext
                    if ($private:jobHookResult -isnot [bool] -or !$private:jobHookResult) { throw 'BeforeReleaseCheck must return exactly Boolean true.' }
                    . $private:jobAssert -jobCheckToken
                    $private:jobHookApproved=$true
                } catch { . $private:jobRecordError -jobCapturedRecord $_ -jobCapturedFrontier 'Check' }
                if ($private:jobPriorityRestored-and$private:jobHookApproved) {
                    try {
                        . $private:jobAssert -jobCheckToken
                        $private:jobStore['ReleaseAttempted']=$true
                        Exit-IW7ResourceLease -Token $private:jobLiveToken
                        $private:jobStore['ReleaseReturned']=$true
                        . $private:jobProject
                        . $private:jobAssert -jobCheckToken
                    } catch { . $private:jobRecordError -jobCapturedRecord $_ -jobCapturedFrontier 'Release' }
                }
            }
        }
        if ($null-ne$private:jobStore['FirstErrorRecord']) { throw $private:jobStore['FirstErrorRecord'] }
        return
    }
    $lease=Enter-IW7ResourceLease -Scope $Scope -Kind $Kind -PhysicalBytes $PhysicalBytes -CommitBytes $CommitBytes -Owner $Owner @private:jobNamed
    $process=Get-Process -Id $PID
    $priority=$process.PriorityClass
    try {
        $process.PriorityClass='BelowNormal'
        & $Body
    } finally {
        $process.PriorityClass=$priority
        Exit-IW7ResourceLease -Token $lease.Token
    }
}
# The same plain job as Invoke-IW7ResourceJob, queued: while the slot is held by a temporary holder the
# admission is asked again every five seconds, up to WaitForSlotSeconds. Only a refusal that names such a
# holder is waited for; every other refusal (identity, telemetry, an unreserved laboratory, a duplicate
# lease) is thrown at once, and so is the last refusal at the bound. Invoke-IW7ResourceJob is unchanged.
function Invoke-IW7QueuedResourceJob {
    param([Parameter(Mandatory)][scriptblock]$Body,[Parameter(Mandatory)][string]$Scope,
        [ValidateSet('Build','Extract','Analysis')][string]$Kind='Build',
        [long]$PhysicalBytes=4GB,[long]$CommitBytes=6GB,[string]$Owner='native build',
        [Parameter(Mandatory)][ValidateRange(1,86400)][int]$WaitForSlotSeconds,
        [ValidateRange(0,120)][int]$ShortSeconds=0,
        [string[]]$Resources,[ValidateRange(0,1024)][int]$Cores=0,[switch]$Long)
    $waited=[Diagnostics.Stopwatch]::StartNew()
    $said=-60
    $short=@{}; if ($ShortSeconds) { $short.ShortSeconds=$ShortSeconds }
    foreach ($key in @('Resources','Cores','Long')) { if ($PSBoundParameters.ContainsKey($key)) { $short[$key]=$PSBoundParameters[$key] } }
    while ($true) {
        try {
            $lease=Enter-IW7ResourceLease -Scope $Scope -Kind $Kind -PhysicalBytes $PhysicalBytes -CommitBytes $CommitBytes -Owner $Owner @short
            break
        } catch {
            # Every refusal that means "not now" is waited for, the whole list of Test-IW7RetryableRefusal. Until 18 Nov 2026 this list was shorter
            # (no 'An unreserved or foreign laboratory is running', no 'Heavy job already reserved', no 'Existing lab has no reservation'): a queued
            # build then failed early as SLOT_BUSY after minutes of waiting, a second submission built, and the first one was a wasted place.
            $busy=Test-IW7RetryableRefusal $_.Exception.Message
            if (!$busy -or $waited.Elapsed.TotalSeconds -ge $WaitForSlotSeconds) { throw }
            # One line a minute while waiting, with the place in the queue.
            if ($waited.Elapsed.TotalSeconds -ge $said+60) { $said=$waited.Elapsed.TotalSeconds; Write-Host ("waiting {0:N0} s for the {1} reservation: {2}" -f $said,$Kind,$_.Exception.Message) }
            Start-Sleep -Seconds 5
        }
    }
    $process=Get-Process -Id $PID
    $priority=$process.PriorityClass
    try {
        $process.PriorityClass='BelowNormal'
        & $Body
    } finally {
        $process.PriorityClass=$priority
        Exit-IW7ResourceLease -Token $lease.Token
    }
}
