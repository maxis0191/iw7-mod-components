param([string]$NativeRoot, [string]$NativeCommit = '77e6d4d24e918ee363b3feee3735c3b889dff7d7')
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot/../../ops/Download-CacheOverlay.Core.ps1"
function Assert([bool]$Condition, [string]$Message) { if (!$Condition) { throw $Message } }
function Refuses([scriptblock]$Action) {
    $rejected = $false
    try { & $Action } catch { $rejected = $true }
    Assert $rejected 'Expected refusal.'
}
# Distinct server and client uses make accidental global cache removal observable.
$source = @'
std::string get_file_hash(const std::string& file) {
    const auto iter = hash_cache.find(file);
    if (iter != hash_cache.end()) return iter->second;
    const auto hash = utils::hash::get_file_hash(file);
    if (!hash.empty()) hash_cache.insert(std::make_pair(file, hash));
    return hash;
}
bool check_download_mod() {
    const auto hash = get_file_hash(file_path);
}
void server_info() { const auto hash = get_file_hash(server_path); }
'@ + "`n"
$clientOnly = $source.Replace('const auto hash = get_file_hash(file_path);', 'const auto hash = utils::hash::get_file_hash(file_path);')
$expected = $clientOnly.Replace($IW7ServerHashFind, $IW7ServerHashStamp).Replace($IW7ServerHashInsert, 'hash_cache.insert(std::make_pair(key, hash));')
$actual = Convert-IW7DownloadCacheSource $source
Assert ($actual -ceq $expected) 'Transformation touched content outside the client hash call and the server cache key.'
Assert ($actual.Contains('get_file_hash(server_path)')) 'The server still answers from its cache.'
Assert ($actual.Contains('hash_cache.find(key)') -and $actual.Contains('std::make_pair(key, hash)') -and $actual.Contains('last_write_time(file')) 'The server cache is not keyed by size and time.'
Assert (!$actual.Contains('hash_cache.find(file)')) 'A path-only lookup is left.'
Assert ((Convert-IW7DownloadCacheClientSource $source) -ceq $clientOnly) 'The client-only step changed.'
Refuses { Convert-IW7DownloadCacheSource $actual }
Refuses { Convert-IW7DownloadCacheSource ($source + 'const auto hash = get_file_hash(file_path);') }
Refuses { Convert-IW7DownloadCacheSource ($source.Replace('file_path', 'other_path')) }
Refuses { Convert-IW7DownloadCacheSource ($source.Replace('hash_cache.find(file)', 'hash_cache.find(path)')) }
Refuses { Convert-IW7DownloadCacheSource ($source + 'hash_cache.insert(std::make_pair(file, hash));') }
Assert-IW7DownloadCacheOwned $source $source $actual
Assert-IW7DownloadCacheOwned $actual $source $actual
Assert-IW7DownloadCacheOwned $clientOnly $source $actual        # a native tree with the earlier overlay is brought to the current one
Refuses { Assert-IW7DownloadCacheOwned ($actual + '// foreign edit') $source $actual }
Refuses { Assert-IW7DownloadCachePin $source $IW7DownloadCacheCommit }
Refuses { Assert-IW7DownloadCachePin $source '36f7afedb9e4c8c665b6e29227e3f5c660ed63d6' }
if ($NativeRoot) {
    $lines = @(git -C $NativeRoot show ($NativeCommit + ':src/client/component/party.cpp'))
    if ($LASTEXITCODE) { throw 'Real pinned source unavailable.' }
    $base = ($lines -join "`n") + "`n"
    Assert-IW7DownloadCachePin $base $NativeCommit
    $transformed = Convert-IW7DownloadCacheSource $base
    Assert ((Get-IW7DownloadSourceHash $transformed) -ne $IW7DownloadCacheBaseSHA256) 'Real source was unchanged.'
    Refuses { Assert-IW7DownloadCachePin ($base + '// modified') $NativeCommit }
    Assert-IW7DownloadCacheOwned $transformed $base $transformed
    # Execute the actual file writer in a disposable root, supplying immutable git
    # source through a mock. Never edit the retained native build checkout.
    $testRoot = Join-Path ([IO.Path]::GetTempPath()) ('iw7-download-overlay-' + [guid]::NewGuid().ToString('N'))
    $targetDirectory = Join-Path $testRoot 'src/client/component'
    New-Item -ItemType Directory -Path $targetDirectory -Force | Out-Null
    $target = Join-Path $targetDirectory 'party.cpp'
    $mockGitLines = $lines
    Set-Item Function:git -Value { $global:LASTEXITCODE = 0; $mockGitLines }.GetNewClosure()
    try {
        [IO.File]::WriteAllText($target, $base.Replace("`n", "`r`n"), [Text.UTF8Encoding]::new($false))
        $record = & "$PSScriptRoot/../../ops/Apply-DownloadCacheOverlay.ps1" -NativeRoot $testRoot -Commit $NativeCommit
        Assert ([IO.File]::ReadAllText($target) -ceq $transformed) 'Actual writer failed to apply exact overlay.'
        # a native tree that holds the earlier (client-only) overlay is brought to the current one
        [IO.File]::WriteAllText($target, (Convert-IW7DownloadCacheClientSource $base), [Text.UTF8Encoding]::new($false))
        $record = & "$PSScriptRoot/../../ops/Apply-DownloadCacheOverlay.ps1" -NativeRoot $testRoot -Commit $NativeCommit
        Assert ([IO.File]::ReadAllText($target) -ceq $transformed) 'The earlier overlay was not brought to the current one.'
        Assert ($record.PinnedNormalizedSourceSHA256 -ceq (Get-IW7DownloadSourceHash $base)) 'Receipt source hash does not describe the selected native revision.'
        Assert ($record.AppliedFileSHA256 -eq (Get-FileHash -LiteralPath $target).Hash) 'Manifest differs from actual written bytes.'
        $second = & "$PSScriptRoot/../../ops/Apply-DownloadCacheOverlay.ps1" -NativeRoot $testRoot -Commit $NativeCommit
        Assert ($second.AppliedFileSHA256 -eq $record.AppliedFileSHA256) 'Repeat application changed overlay.'
        [IO.File]::AppendAllText($target, '// owned by another task')
        $foreignHash = (Get-FileHash -LiteralPath $target).Hash
        Refuses { & "$PSScriptRoot/../../ops/Apply-DownloadCacheOverlay.ps1" -NativeRoot $testRoot -Commit $NativeCommit }
        Assert ((Get-FileHash -LiteralPath $target).Hash -eq $foreignHash) 'Refusal overwrote foreign edits.'
    } finally {
        Remove-Item Function:git
        # This exact GUID directory was created above; no shared/runtime root is touched.
        $absolute = [IO.Path]::GetFullPath($testRoot)
        $temporary = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\','/')
        if (!$absolute.StartsWith($temporary+[IO.Path]::DirectorySeparatorChar,[StringComparison]::OrdinalIgnoreCase) -or
            (Split-Path $absolute -Leaf) -notmatch '^iw7-download-overlay-[a-f0-9]{32}$') { throw 'Test cleanup containment refused.' }
        Remove-Item -LiteralPath $absolute -Recurse -Force
    }
}
Write-Output 'PASS download-cache overlay ownership, markers, server cache keyed by size and time, earlier overlay upgrade, and pins.'
