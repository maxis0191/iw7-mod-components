$IW7DownloadCacheCommit = '77e6d4d24e918ee363b3feee3735c3b889dff7d7'
$IW7DownloadCacheBaseSHA256 = '62599BFC6F3C10AB1DC68C432AD4F60CC70ED76D6270B73A465C9D8CB1819360'

function Get-IW7DownloadSourceHash([string]$Source) {
    $algorithm = [Security.Cryptography.SHA256]::Create()
    try { ([BitConverter]::ToString($algorithm.ComputeHash([Text.Encoding]::UTF8.GetBytes($Source)))).Replace('-', '') }
    finally { $algorithm.Dispose() }
}

function Assert-IW7DownloadCachePin([string]$Source, [string]$Commit) {
    if ($Commit -cnotin @($IW7DownloadCacheCommit, '993737428781c4357fe21ecd375300e39a29a654', 'cfca45b11ee14641945b9a264a95638387f48a4a')) { throw 'Unsupported download-cache upstream revision.' }
    $expectedHash = if ($Commit -ceq $IW7DownloadCacheCommit) { $IW7DownloadCacheBaseSHA256 }
        elseif ($Commit -ceq '993737428781c4357fe21ecd375300e39a29a654') { 'C5D3E6353D87FDB023F3AA41EE662AD4DB1DD0A3BBC8C3209B3CC66594811C55' }
        else { '31FB5DCB2D407B51673DEDF0E2C5054D2A0EDC1BB95D25952517D7B69ACF635E' }
    if ((Get-IW7DownloadSourceHash $Source) -cne $expectedHash) {
        throw 'Pinned download-cache source hash changed.'
    }
}

function Convert-IW7DownloadCacheClientSource([string]$Source) {
    # The client's check of a server's mod hashes reads the file it holds now, never a cached hash.
    $marker = 'const auto hash = get_file_hash(file_path);'
    if (($Source.Split([string[]]@($marker), [StringSplitOptions]::None)).Count -ne 2) {
        throw 'Client download-cache marker missing or ambiguous.'
    }
    $Source.Replace($marker, 'const auto hash = utils::hash::get_file_hash(file_path);')
}

# The server's cache (party.cpp get_file_hash, what infoResponse reports) is keyed by the file's path, size and last write time (29 Nov 2026): a mod
# file replaced while the server runs is hashed again at the next request, so a client that holds the new file is never told it is stale. Before,
# only a full map start (sv_start_map_for_party_stub) refreshed it; a `map` of the map in progress did not, and Forge had to restart the server.
$IW7ServerHashFind = 'const auto iter = hash_cache.find(file);'
$IW7ServerHashInsert = 'hash_cache.insert(std::make_pair(file, hash));'
$IW7ServerHashStamp = 'std::error_code size_error{}, time_error{};' +
    ' const auto stamp_size = std::filesystem::file_size(file, size_error);' +
    ' const auto stamp_time = std::filesystem::last_write_time(file, time_error);' +
    ' const auto key = file + "|" + std::to_string(size_error ? 0 : stamp_size) + "|" + std::to_string(time_error ? 0 : stamp_time.time_since_epoch().count());' +
    ' const auto iter = hash_cache.find(key);'

function Convert-IW7DownloadCacheSource([string]$Source) {
    $client = Convert-IW7DownloadCacheClientSource $Source
    foreach ($marker in @($IW7ServerHashFind, $IW7ServerHashInsert)) {
        if (($client.Split([string[]]@($marker), [StringSplitOptions]::None)).Count -ne 2) {
            throw 'Server hash-cache marker missing or ambiguous.'
        }
    }
    $client.Replace($IW7ServerHashFind, $IW7ServerHashStamp).Replace($IW7ServerHashInsert, 'hash_cache.insert(std::make_pair(key, hash));')
}

function Assert-IW7DownloadCacheOwned([string]$Current, [string]$Base, [string]$Overlay) {
    # A native tree that holds the earlier overlay (the client change only) is ours too: it is brought to the current one.
    $earlier = try { Convert-IW7DownloadCacheClientSource $Base } catch { $null }
    if ($Current -cne $Base -and $Current -cne $Overlay -and $Current -cne $earlier) {
        throw 'Unowned party.cpp edits; preserve them and use an isolated native checkout.'
    }
}
