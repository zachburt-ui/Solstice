# Read-only Solstice operator commands. Installation stays in the explicit release tools.
[CmdletBinding()]
param(
    [ValidateSet('Help','Status','Dashboard','Releases','Verify','Check','Guide')]
    [string]$Action = 'Help',
    [ValidatePattern('^(?:[a-zA-Z0-9-]+\.local|(?:10|192\.168|172\.(?:1[6-9]|2[0-9]|3[01]))\.[0-9.]+)$')]
    [string]$Controller = 'solstice.local',
    [ValidatePattern('^v\d+\.\d+(\.\d+)?$')]
    [string]$Version,
    [ValidateRange(1,250)]
    [int]$Count = 6
)
$ErrorActionPreference = 'Stop'
$releases = Join-Path $PSScriptRoot 'Firmware Releases'
$tools = Join-Path $PSScriptRoot 'Tools'
if ($Controller -notmatch '\.local$') {
    $ip = [IPAddress]::Parse($Controller)
    if ($ip.IPAddressToString -ne $Controller) { throw 'Enter a full private IPv4 address.' }
}
$address = "http://$Controller"

function Get-SolsticeRelease {
    $folders = @(Get-ChildItem -LiteralPath $releases -Directory | Where-Object { !$Version -or $_.Name -eq $Version } | Select-Object -ExpandProperty FullName)
    if (!$folders.Count) { return }
    foreach ($f in Get-ChildItem -LiteralPath $folders -File -Filter '*.application.bin') {
        if ($f.Name -notmatch '^Solstice_(v\d+\.\d+(?:\.\d+)?)_(.+)\.application\.bin$') { continue }
        $number = $Matches[1]
        if ($Version -and $number -ne $Version) { continue }
        $manifest = $f.FullName -replace '\.application\.bin$','.manifest.json'
        [pscustomobject]@{ Version=$number; Date=$f.LastWriteTime; Bytes=$f.Length; Image=$f.FullName; Manifest=$manifest }
    }
}
function Get-SolsticeStatus {
    # Obtain addresses from the actual connection, including when Windows has several active routes.
    $timer = [Diagnostics.Stopwatch]::StartNew()
    $binding = @()
    $reply = @(& curl.exe --disable --noproxy '*' --silent --show-error --max-time 20 @binding --write-out "\n%{local_ip} %{remote_ip} %{http_code}" "$address/api/v1/snapshot")
    $timer.Stop()
    if ($LASTEXITCODE -ne 0 -or $reply.Count -lt 2) { throw "Status read failed at $address (curl $LASTEXITCODE)." }
    $source, $peer, $status = $reply[-1] -split ' '
    if ($status -ne '200') { throw "HTTP $status from $peer" }
    $data = ($reply[0..($reply.Count - 2)] -join "`n") | ConvertFrom-Json
    $nic = [Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() | Where-Object {
        $_.GetIPProperties().UnicastAddresses.Address.IPAddressToString -contains $source
    } | Select-Object -First 1
    if (!$data.version -or !$data.daily_energy -or !$data.storage) { throw 'Incomplete Solstice snapshot' }
    [pscustomobject]@{
        Controller = $address
        'Connected from' = $source
        'Network adapter' = $nic.Description
        'Connected to' = $peer
        Firmware = $data.version
        'Controller uptime (hours)' = [math]::Round($data.uptime_s/3600,1)
        'SD card online' = $data.storage.sd_online
        'Daily save verified' = $data.daily_energy.checkpoint_ok
        'Daily save number' = $data.daily_energy.checkpoint_generation
        'History archive healthy' = $data.daily_energy.archive_ok
        'Last History query (ms)' = $data.history_queries.last_ms
        'Status read (ms)' = $timer.ElapsedMilliseconds
    }
}
function Get-SolsticeCompletedDeliveryWarning {
    param([string]$Title, [string]$Result)
    # Restrict this warning to deployment-labelled outcomes so source-only milestones remain valid.
    if ($Title -notmatch '(?i)\b(install|publish|deploy|release|delivery)\b') { return }
    # Identify explicit evidence that a completed deployment outcome is still uninstalled or incomplete.
    if ($Result -match '(?i)(not installed|installation pending|no (?:SD )?publication|no live (?:write|update)|installed proof remains pending|physical .* remain(?:s)? outstanding)') {
        return "Completed deployment outcome '$Title' contains pending-delivery evidence."
    }
}
function Get-SolsticeDeliveryWarnings {
    param([AllowNull()][string]$Running, [string]$Retained, [string]$Recorded, [string]$RouteName)
    # Keep the warning path usable when the controller cannot be read; open tasks must remain visible.
    $warnings = @()
    if (!$Running) {
        $warnings += "Running firmware unverified on $RouteName. Retained $Retained, recorded $Recorded."
        return $warnings
    }
    # Compare semantic release identities rather than lexical text.
    if ($Retained -ne 'unknown' -and [version]$Retained.TrimStart('v') -gt [version]$Running.TrimStart('v')) {
        $warnings += "$Retained is built but the controller still runs $Running."
    }
    # Require the ledger's recorded installed identity to agree with live evidence.
    if ($Recorded -ne 'unknown' -and $Recorded -ne $Running) {
        $warnings += "Update the installed version in the task record after verifying $Running."
    }
    return $warnings
}
switch ($Action) {
    'Help' {
        @'
Solstice   |   Read-only tools
  .\Solstice.ps1 Status                   Read solstice.local
  .\Solstice.ps1 Status -Controller 192.168.50.2   Use your controller's local address
  .\Solstice.ps1 Dashboard                Open the live dashboard in your browser
  .\Solstice.ps1 Releases                 List recent firmware images
  .\Solstice.ps1 Verify -Version v3.6.3   Verify a retained image without uploading
  .\Solstice.ps1 Check                    Verify the assembled dashboard
  .\Solstice.ps1 Guide                    Open the project guide

No command here installs firmware or changes the controller.
'@
    }
    'Status' { Get-SolsticeStatus }
    'Dashboard' { Start-Process -FilePath "$address/" }
    'Guide' { Start-Process -FilePath (Join-Path $PSScriptRoot 'Firmware\Documents\USER_GUIDE.md') }
    'Releases' {
        $recent = @(Get-SolsticeRelease | Sort-Object Date -Descending | Select-Object -First $Count)
        if (!$recent.Count) { throw 'No matching application found.' }
        $recent | Select-Object Version,Date,Bytes,@{Name='Folder';Expression={ (Split-Path -Parent $_.Image).Substring($PSScriptRoot.Length+1) }}
    }
    'Verify' {
        if (!$Version) { throw 'Specify a version, for example -Version v3.6.3.' }
        $matchesFound = @(Get-SolsticeRelease)
        if (!$matchesFound.Count) { throw "No retained application found for $Version." }
        foreach ($release in $matchesFound) {
            & (Join-Path $tools 'upload_solstice_ota.ps1') -FirmwareBinary $release.Image -VerifyOnly -Rollback
        }
    }
    'Check' {
        & python -B (Join-Path $tools 'assemble_dashboard.py') --check
        if ($LASTEXITCODE) { throw 'Dashboard verification failed.' }
    }
}
