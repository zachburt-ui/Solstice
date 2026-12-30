param(
    [Parameter(Mandatory = $true)]
    [string]$FirmwareBinary,
    [string]$HostName = "solstice.local",
    [string]$FallbackAddress = "",
    [ValidateSet("Http", "Espota")]
    [string]$Transport = "Http",
    [switch]$Rollback,
    [switch]$VerifyOnly,
    [ValidateRange(256,4096)]
    [int]$HttpChunkBytes = 4096,
    [ValidateRange(1,65535)]
    [int]$HttpPort = 80,
    [string]$HttpSourceAddress = "",
    [uri]$PostBootVerificationUri
)

$ErrorActionPreference = "Stop"
if ($PostBootVerificationUri -and (-not $PostBootVerificationUri.IsAbsoluteUri -or $PostBootVerificationUri.Scheme -ne 'http' -or $PostBootVerificationUri.UserInfo -or $PostBootVerificationUri.PathAndQuery -ne '/' -or $PostBootVerificationUri.Fragment)) { throw 'Post-boot verification requires a controller HTTP origin.' }

if (-not (Test-Path -LiteralPath $FirmwareBinary -PathType Leaf)) {
    throw "Firmware binary not found: $FirmwareBinary"
}

$projectRoot = Split-Path -Parent $PSScriptRoot
$binsRoot = (Resolve-Path -LiteralPath (Join-Path $projectRoot "Firmware Releases")).Path
$resolvedBinary = (Resolve-Path -LiteralPath $FirmwareBinary).Path
$binsPrefix = $binsRoot.TrimEnd('\') + '\'
if (-not $resolvedBinary.StartsWith($binsPrefix, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "OTA accepts only a retained application binary from $binsRoot."
}
if (-not $resolvedBinary.EndsWith('.application.bin', [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "OTA requires a retained .application.bin artifact."
}
$manifestPath = $resolvedBinary.Substring(0, $resolvedBinary.Length - '.application.bin'.Length) + '.manifest.json'
if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    throw "Matching retained manifest not found: $manifestPath"
}
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$binaryNameMatch = [regex]::Match([System.IO.Path]::GetFileName($resolvedBinary),
    '^Solstice_(?<version>v\d+\.\d+(?:\.\d+)?)_.+\.application\.bin$')
if (-not $binaryNameMatch.Success) {
    throw "Retained application filename does not contain a recognizable historical or current release identity."
}

# Pre-archive manifests are immutable. Accept their original flat location only for this exact relocated name.
$releaseLeaf = [IO.Path]::GetFileName($resolvedBinary)
$archivedPath = Join-Path (Join-Path $binsRoot $binaryNameMatch.Groups['version'].Value) $releaseLeaf
if ($resolvedBinary -ne $archivedPath) { throw 'Release must be in its own version folder.' }
$oldProject = Join-Path (Split-Path -Parent $projectRoot) 'Solstice_Camper_Controller'
$previousFolder = Join-Path (Join-Path $oldProject 'Firmware Releases') $binaryNameMatch.Groups['version'].Value
$previousBinary = Join-Path $previousFolder $releaseLeaf
$originalPath = Join-Path (Join-Path $oldProject 'Bins') $releaseLeaf

function ConvertTo-ReleaseIdentity {
    param([Parameter(Mandatory = $true)][string]$Value)
    if ($Value -notmatch '^v?(?<major>\d+)\.(?<minor>\d+)(?:\.(?<patch>\d+))?$') { return $null }
    try {
        $patch = if ($Matches.patch) { [int]$Matches.patch } else { 0 }
        return [pscustomobject]@{
            Text = $Value
            Version = [version]::new([int]$Matches.major, [int]$Matches.minor, $patch)
            IsThreePart = [bool]$Matches.patch
        }
    } catch {
        return $null
    }
}

$filenameIdentity = ConvertTo-ReleaseIdentity -Value $binaryNameMatch.Groups['version'].Value
$manifestVersionProperty = $manifest.PSObject.Properties['version']
$manifestIdentity = $null
if ($null -ne $manifestVersionProperty -and -not [string]::IsNullOrWhiteSpace([string]$manifestVersionProperty.Value)) {
    $manifestIdentity = ConvertTo-ReleaseIdentity -Value ([string]$manifestVersionProperty.Value)
    if ($null -eq $manifestIdentity) { throw "Manifest release version is not a supported two- or three-part identity." }
}
if ($null -ne $manifestIdentity -and $manifestIdentity.Version -ne $filenameIdentity.Version) {
    throw "Retained filename version conflicts with its manifest version."
}
$releaseIdentity = if ($null -ne $manifestIdentity) { $manifestIdentity } else { $filenameIdentity }
$schemaProperty = $manifest.PSObject.Properties['schema']
$hasSchemaValue = $null -ne $schemaProperty -and -not [string]::IsNullOrWhiteSpace([string]$schemaProperty.Value)
$isCurrentSchema = $hasSchemaValue -and [string]$schemaProperty.Value -eq '1'
if ($hasSchemaValue -and -not $isCurrentSchema) {
    throw "Manifest schema '$($schemaProperty.Value)' is not supported for this OTA helper."
}

$retainedBase = $resolvedBinary.Substring(0, $resolvedBinary.Length - '.application.bin'.Length)
$retainedLog = "$retainedBase.build.log"
$retainedImageInfo = "$retainedBase.image-info.txt"

$expectedHash = $null
$expectedBytes = $null
$manifestBinaryValue = $null
if ($isCurrentSchema) {
    if (-not $releaseIdentity.IsThreePart) {
        throw "Current-schema OTA requires a three-part retained version."
    }
    if (($releaseIdentity.Version.Build -gt 9 -or $releaseIdentity.Version.Minor -gt 9) -and -not $Rollback) {
        throw "Normal OTA requires MINOR and PATCH in 0..9; use -Rollback only for deliberate recovery of older numbering."
    }
    if ($manifest.build_result -ne 'Arduino CLI build exit 0') {
        throw "Current-schema manifest does not record a successful production build."
    }
    $requiredManifestProperties = @(
        'timestamp', 'version', 'binary', 'binary_sha256', 'binary_bytes', 'source_revision',
        'working_tree_state', 'source_files_sha256', 'application_slot_bytes', 'fqbn',
        'partition_table_sha256', 'installed'
    )
    $manifestProperties = @($manifest.PSObject.Properties.Name)
    $missingProperties = @($requiredManifestProperties | Where-Object { $_ -notin $manifestProperties })
    $sourceHashProperties = @($manifest.source_files_sha256.PSObject.Properties)
    $sourceHashesValid = $sourceHashProperties.Count -gt 0 -and
        @($sourceHashProperties | Where-Object { [string]$_.Value -notmatch '^[0-9a-f]{64}$' }).Count -eq 0
    try { $manifestTimestamp = [DateTimeOffset]::Parse([string]$manifest.timestamp) }
    catch { $manifestTimestamp = $null }
    if ($missingProperties.Count -gt 0 -or $null -eq $manifestTimestamp -or
        [string]$manifest.source_revision -notmatch '^[0-9a-fA-F]{40,64}$' -or
        $manifest.working_tree_state -isnot [array] -or -not $sourceHashesValid -or
        [int64]$manifest.application_slot_bytes -le 0 -or
        [string]$manifest.fqbn -ne 'esp32:esp32:esp32s3:USBMode=hwcdc,CDCOnBoot=cdc,PSRAM=opi,FlashSize=16M,PartitionScheme=custom' -or
        [string]$manifest.partition_table_sha256 -notmatch '^[0-9a-f]{64}$' -or
        ($null -ne $manifest.built_partition_binary_sha256 -and
            [string]$manifest.built_partition_binary_sha256 -notmatch '^[0-9a-f]{64}$') -or
        ($null -ne $manifest.program_bytes -and [int64]$manifest.program_bytes -lt 0) -or
        ($null -ne $manifest.global_bytes -and [int64]$manifest.global_bytes -lt 0) -or
        $manifest.installed -isnot [bool] -or
        -not (Test-Path -LiteralPath $retainedLog -PathType Leaf) -or
        -not (Test-Path -LiteralPath $retainedImageInfo -PathType Leaf) -or
        (Get-Item -LiteralPath $retainedLog).Length -le 0 -or
        (Get-Item -LiteralPath $retainedImageInfo).Length -le 0) {
        throw "Current-schema manifest or required build recovery files are incomplete or invalid."
    }
    $expectedHash = [string]$manifest.binary_sha256
    $expectedBytes = [int64]$manifest.binary_bytes
    if ($expectedBytes -gt [int64]$manifest.application_slot_bytes -or (Get-Item -LiteralPath $resolvedBinary).Length -gt [int64]$manifest.application_slot_bytes) { throw "The retained image exceeds the application slot; OTA was not started." } # Reject an oversized image before connecting to the controller.
    $manifestBinaryValue = [string]$manifest.binary
    if (-not [System.IO.Path]::IsPathRooted($manifestBinaryValue) -or
        [System.IO.Path]::GetFullPath($manifestBinaryValue) -notin @($resolvedBinary, $originalPath, $previousBinary)) {
        throw "Current-schema manifest binary path does not identify the selected retained artifact."
    }
} else {
    if (-not $Rollback) {
        throw "Legacy retained manifests are accepted only with explicit -Rollback."
    }

    $manifestBinaryProperty = $manifest.PSObject.Properties['binary']
    if ($null -ne $manifestBinaryProperty -and -not [string]::IsNullOrWhiteSpace([string]$manifestBinaryProperty.Value)) {
        $manifestBinaryValue = [string]$manifestBinaryProperty.Value
        $legacyBinaryPath = if ([System.IO.Path]::IsPathRooted($manifestBinaryValue)) {
            [System.IO.Path]::GetFullPath($manifestBinaryValue)
        } else {
            [System.IO.Path]::GetFullPath((Join-Path (Split-Path -Parent $resolvedBinary) $manifestBinaryValue))
        }
        if ($legacyBinaryPath -notin @($resolvedBinary, $originalPath, $previousBinary)) {
            throw "Legacy manifest binary path does not identify the selected retained artifact."
        }
    }

    $directHashProperty = $manifest.PSObject.Properties['binary_sha256']
    $directBytesProperty = $manifest.PSObject.Properties['binary_bytes']
    if ($null -ne $directHashProperty -and -not [string]::IsNullOrWhiteSpace([string]$directHashProperty.Value)) {
        $expectedHash = [string]$directHashProperty.Value
        if ($expectedHash -notmatch '^[0-9a-fA-F]{64}$') { throw "Legacy manifest contains an invalid binary SHA-256." }
    }
    if ($null -ne $directBytesProperty -and $null -ne $directBytesProperty.Value) {
        try { $expectedBytes = [int64]$directBytesProperty.Value }
        catch { throw "Legacy manifest contains an invalid binary byte length." }
        if ($expectedBytes -le 0) { throw "Legacy manifest contains an invalid binary byte length." }
    }

    $artifactMatches = @()
    if ($null -ne $manifest.PSObject.Properties['artifacts']) {
        $artifactMatches = @($manifest.artifacts | Where-Object {
            [System.IO.Path]::GetFileName([string]$_.file) -ieq [System.IO.Path]::GetFileName($resolvedBinary)
        })
    }
    if ($artifactMatches.Count -gt 1) { throw "Legacy manifest contains duplicate entries for this application binary." }
    if ($artifactMatches.Count -eq 1) {
        $artifact = $artifactMatches[0]
        $artifactHash = [string]$artifact.sha256
        if ($artifactHash -notmatch '^[0-9a-fA-F]{64}$') { throw "Legacy artifact record has no valid application SHA-256." }
        try { $artifactBytes = [int64]$artifact.bytes }
        catch { throw "Legacy artifact record has no valid application byte length." }
        if ($artifactBytes -le 0) { throw "Legacy artifact record has no valid application byte length." }
        if (($null -ne $expectedHash -and $expectedHash -ine $artifactHash) -or
            ($null -ne $expectedBytes -and $expectedBytes -ne $artifactBytes)) {
            throw "Legacy manifest's direct binary identity conflicts with its artifact list."
        }
        $expectedHash = $artifactHash
        $expectedBytes = $artifactBytes
        if ($null -eq $manifestBinaryValue) { $manifestBinaryValue = [System.IO.Path]::GetFileName($resolvedBinary) }
    }
    if ([string]::IsNullOrWhiteSpace($manifestBinaryValue) -or
        $null -eq $expectedHash -or $null -eq $expectedBytes) {
        throw "Legacy rollback requires an exact binary association, SHA-256, and byte length in the manifest."
    }
    $legacyBuildResult = [string]$manifest.build_result
    if (-not [string]::IsNullOrWhiteSpace($legacyBuildResult) -and
        $legacyBuildResult -match '(?i)(failed|cancelled|exit\s*[1-9])') {
        throw "Legacy manifest records a failed or cancelled build."
    }
}

if ($releaseIdentity.IsThreePart -and ($releaseIdentity.Version.Build -gt 9 -or $releaseIdentity.Version.Minor -gt 9) -and -not $Rollback) {
    throw "Normal OTA requires MINOR and PATCH in 0..9; use -Rollback only for deliberate recovery of older numbering."
}
$targetVersion = $releaseIdentity.Version
$targetVersionText = $releaseIdentity.Text
$actualHash = (Get-FileHash -LiteralPath $resolvedBinary -Algorithm SHA256).Hash.ToLowerInvariant()
if ([string]$expectedHash -notmatch '^[0-9a-fA-F]{64}$' -or
    [string]$expectedHash -ine $actualHash) {
    throw "Retained binary SHA-256 does not match its manifest."
}
if ([int64]$expectedBytes -ne (Get-Item -LiteralPath $resolvedBinary).Length) {
    throw "Retained binary byte length does not match its manifest."
}
if ($isCurrentSchema) {
    Write-Host "Current-schema manifest verified for retained $targetVersionText."
} else {
    Write-Warning "Explicit legacy rollback manifest verified for retained $targetVersionText; newer optional manifest fields were not required."
}

if ($VerifyOnly) {
    Write-Output "Local verification only. $targetVersionText matches its manifest ($expectedBytes bytes)."
    return
}

function ConvertTo-Version {
    param([Parameter(Mandatory = $true)][string]$Value)
    if ($Value -match '^v?(?<major>\d+)\.(?<minor>\d+)(?:\.(?<patch>\d+))?$') {
        $patch = if ($Matches.patch) { [int]$Matches.patch } else { 0 }
        return [version]::new([int]$Matches.major, [int]$Matches.minor, $patch)
    }
    throw "Controller reported unsupported firmware version: $Value"
}

function Invoke-BrowserFirmwareUpload {
    param(
        [Parameter(Mandatory = $true)][string]$BaseUri,
        [Parameter(Mandatory = $true)][byte[]]$ImageBytes,
        [ValidateRange(256,4096)][int]$RequestBytes = 4096
    )

    $startBody = @{ size = $ImageBytes.Length } | ConvertTo-Json -Compress
    $start = Invoke-RestMethod -Uri "$BaseUri/api/v1/firmware/start" -Method Post `
        -ContentType "application/json" -Body $startBody -TimeoutSec 30
    $token = [string]$start.token
    $maximumChunkBytes = [int]$start.chunk_bytes
    if ([string]::IsNullOrWhiteSpace($token) -or $maximumChunkBytes -ne 4096) {
        throw "Controller returned an unusable browser-update session or chunk limit."
    }
    $chunkBytes = [Math]::Min($maximumChunkBytes, $RequestBytes)
    $headers = @{ "X-Solstice-Update" = $token }
    $chunkCount = [int][Math]::Ceiling($ImageBytes.Length / $chunkBytes)
    $lastPercent = -1
    $finishAttempted = $false
    $awaitingOffsetProof = $false
    try {
        for ($offset = 0; $offset -lt $ImageBytes.Length; $offset += $chunkBytes) {
            $count = [Math]::Min($chunkBytes, $ImageBytes.Length - $offset)
            $encoded = [Convert]::ToBase64String($ImageBytes, $offset, $count)
            $body = @{ offset = $offset; data = $encoded } | ConvertTo-Json -Compress
            if ([Text.Encoding]::UTF8.GetByteCount($body) -gt 5600) {
                throw "Generated browser-update chunk exceeds the controller request-body limit."
            }
            $expectedReceived = [int64]$offset + $count
            $reply = $null
            $checkNextOffset = $false
            for ($attempt = 1; $attempt -le 3; $attempt++) {
                try {
                    $reply = Invoke-RestMethod -Uri "$BaseUri/api/v1/firmware/chunk" -Method Post `
                        -Headers $headers -ContentType "application/json" -Body $body -TimeoutSec 8
                    break
                } catch [System.Net.WebException] {
                    $failure = $_.Exception
                    if ($null -ne $failure.Response) {
                        # A lost reply may follow a successful write. Only the next
                        # exact acknowledgement can prove the missing byte range.
                        if ($attempt -gt 1 -and -not $awaitingOffsetProof -and
                            $expectedReceived -lt $ImageBytes.Length -and
                            [int]$failure.Response.StatusCode -eq 400 -and
                            $_.ErrorDetails.Message -match 'Upload position or data is invalid') {
                            $awaitingOffsetProof = $true
                            $checkNextOffset = $true
                            Write-Warning "Reply lost at byte $offset. Checking the controller's next accepted offset."
                            break
                        }
                        throw
                    }
                    if ($attempt -eq 3 -or $failure.Status -notin @('ConnectionClosed','ConnectFailure','KeepAliveFailure','ReceiveFailure','SendFailure','Timeout')) { throw }
                    Write-Warning "No reply at byte $offset. Retrying the same offset in this session."
                    Start-Sleep -Milliseconds 200
                }
            }
            if ($checkNextOffset) { continue }
            if ($null -eq $reply -or $null -eq $reply.received -or [int64]$reply.received -ne $expectedReceived) {
                throw "Controller acknowledged an unexpected upload offset: $($reply | ConvertTo-Json -Compress)."
            }
            $awaitingOffsetProof = $false
            $percent = [int][Math]::Floor(($expectedReceived * 100.0) / $ImageBytes.Length)
            if ($percent -ge ($lastPercent + 5) -or $expectedReceived -eq $ImageBytes.Length) {
                $cells = [int][Math]::Floor($percent / 5)
                $bar = ('#' * $cells) + ('-' * (20 - $cells))
                Write-Host ("Flash [{0}] {1}% ({2}/{3} chunks acknowledged)." -f $bar, $percent, [int][Math]::Ceiling($expectedReceived / $chunkBytes), $chunkCount)
                $lastPercent = $percent
            }
        }

        # Once finish is sent, never abort the session on a client-side timeout:
        # Update.end() may have accepted the image while the controller is
        # closing the response and rebooting. The post-reboot version gate below
        # is the authority in that ambiguous case.
        $finishAttempted = $true
        try {
            $finish = Invoke-RestMethod -Uri "$BaseUri/api/v1/firmware/finish" -Method Post `
                -Headers $headers -ContentType "application/json" -Body "{}" -TimeoutSec 30
            if (-not $finish.restarting) {
                throw "Controller finish response did not announce a reboot: $($finish | ConvertTo-Json -Compress)."
            }
            Write-Host "HTTP firmware finish acknowledged; waiting for reboot verification."
        } catch {
            Write-Warning "The finish response was not received cleanly. I will verify the running image before deciding whether the update succeeded: $($_.Exception.Message)"
        }
    } catch {
        if (-not $finishAttempted) {
            try {
                Invoke-RestMethod -Uri "$BaseUri/api/v1/firmware/abort" -Method Post `
                    -Headers $headers -ContentType "application/json" -Body "{}" -TimeoutSec 15 | Out-Null
                Write-Warning "Browser firmware session aborted after transfer failure."
            } catch {
                Write-Warning "The controller did not acknowledge the browser-update abort; wait for its 30-second session timeout before another transaction."
            }
        }
        throw
    }
}

function Wait-ForInstalledImage {
    param(
        [Parameter(Mandatory = $true)][string]$BaseUri,
        [Parameter(Mandatory = $true)][string]$TargetVersionText,
        [Parameter(Mandatory = $true)][version]$TargetVersion,
        [Parameter(Mandatory = $true)][string]$HostName,
        [Parameter(Mandatory = $true)][bool]$HostnameWasResolved,
        [string]$ExpectedImageId,
        [string]$PreviousBootId,
        [bool]$RequireImageId = $false
    )

    $healthUri = "$BaseUri/api/v1/health"
    $deadline = (Get-Date).AddSeconds(120)
    $installedHealth = $null
    do {
        try {
            $installedHealth = Invoke-RestMethod -Uri $healthUri -TimeoutSec 15
            $sameBoot = $PreviousBootId -and [string]$installedHealth.boot_id -eq $PreviousBootId
            if ([string]$installedHealth.version -eq $TargetVersionText -and -not $sameBoot) { break }
            $installedHealth = $null
        } catch { }
        Start-Sleep -Seconds 3
    } while ((Get-Date) -lt $deadline)
    if ($null -eq $installedHealth) {
        throw "Controller did not return the target firmware version $TargetVersionText within 120 seconds."
    }
    $installedVersion = ConvertTo-Version -Value ([string]$installedHealth.version)
    if ($installedVersion -ne $TargetVersion) {
        throw "Controller reported version $($installedHealth.version) instead of $TargetVersionText."
    }
    if ($RequireImageId -and ([string]$installedHealth.image_id -notmatch '^[a-fA-F0-9]{64}$' -or
        ($PreviousBootId -and -not $installedHealth.boot_id))) {
        throw "The running controller did not report the expected image and boot identities."
    }
    if ($ExpectedImageId -and $installedHealth.image_id) {
        if ($ExpectedImageId -ine [string]$installedHealth.image_id) {
            throw "The running ELF identity differs from the retained image information."
        }
        Write-Host "Verified retained ELF identity $ExpectedImageId on boot $($installedHealth.boot_id)."
    }
    Assert-SolsticeOtaIdle -BaseUri $BaseUri -Health $installedHealth # Check the new boot before reporting success.

    $rootPath = Join-Path $env:TEMP ("solstice-dashboard-" + [guid]::NewGuid().ToString("N") + ".html")
    try {
        $rootResponse = Invoke-WebRequest -Uri "$BaseUri/" -UseBasicParsing -Headers @{'Accept-Encoding'='identity'} -OutFile $rootPath -PassThru -TimeoutSec 90
        $bodyBytes = (Get-Item -LiteralPath $rootPath).Length
        $declaredLength = $null
        if ($rootResponse.Headers["Content-Length"]) {
            $declaredLength = [int64]$rootResponse.Headers["Content-Length"]
            if ($declaredLength -ne $bodyBytes) {
                throw "Dashboard response was truncated: header=$declaredLength body=$bodyBytes."
            }
        }
        $html = [IO.File]::ReadAllText($rootPath)
        if (-not $html.Contains("<!doctype") -or -not $html.Contains("</html>")) {
            throw "Dashboard response did not contain both the document start and closing HTML marker."
        }
        Write-Host ("OTA VERIFIED: controller reports {0}; dashboard body is complete ({1} bytes{2})." -f `
            $installedHealth.version, $bodyBytes, $(if ($null -ne $declaredLength) { ", Content-Length $declaredLength" } else { "" }))
    } finally {
        Remove-Item -LiteralPath $rootPath -Force -ErrorAction SilentlyContinue
    }

    if ($HostnameWasResolved) {
        try {
            $hostnameHealth = Invoke-RestMethod -Uri "http://${HostName}:$HttpPort/api/v1/health" -TimeoutSec 20
            if ([string]$hostnameHealth.version -ne $TargetVersionText -or
                ($installedHealth.boot_id -and $hostnameHealth.boot_id -ne $installedHealth.boot_id) -or
                ($installedHealth.image_id -and $hostnameHealth.image_id -ine $installedHealth.image_id)) {
                throw "Hostname did not return the same running image and boot as the verified address."
            }
            Write-Host "Hostname verification passed: $HostName."
        } catch {
            throw "Numeric recovery verification passed, but hostname verification failed for ${HostName}: $($_.Exception.Message)"
        }
    } else {
        Write-Host "Verified the numeric recovery address. Hostname access was not tested."
    }
}

function Assert-SolsticeOtaIdle {
    param(
        [Parameter(Mandatory = $true)][string]$BaseUri,
        [Parameter(Mandatory = $true)]$Health
    )
    # Health owns image identity. Only Snapshot consistently includes the live update flag.
    $snapshot = Invoke-RestMethod -Uri "$BaseUri/api/v1/snapshot" -TimeoutSec 15 -ErrorAction Stop
    if ($snapshot.version -isnot [string] -or -not $snapshot.version -or $snapshot.version -cne $Health.version) {
        throw 'Cannot verify update status. Snapshot and Health must report the same firmware version.'
    }
    if ($Health.board -and $snapshot.board -cne $Health.board) {
        throw 'Cannot verify update status. Snapshot and Health report different boards.'
    }
    if ($snapshot.ota.update_active -isnot [bool]) {
        throw 'Cannot verify update status. Snapshot must report a Boolean ota.update_active.'
    }
    if ($snapshot.ota.update_active -or $Health.ota.update_active) {
        throw 'Controller reports an active firmware update.'
    }
}

$espota = $null
if ($Transport -eq "Espota") {
    $esp32Root = Join-Path $env:LOCALAPPDATA "Arduino15\packages\esp32\hardware\esp32"
    $espota = Get-ChildItem -LiteralPath $esp32Root -Directory |
        Sort-Object Name -Descending |
        ForEach-Object { Join-Path $_.FullName "tools\espota.exe" } |
        Where-Object { Test-Path -LiteralPath $_ } |
        Select-Object -First 1
    if (-not $espota) {
        throw "ESP32 OTA uploader was not found in the installed Arduino ESP32 core."
    }
}

$uploadTarget = $HostName
try {
    $targetAddress = [System.Net.Dns]::GetHostAddresses($HostName) |
        Where-Object { $_.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork } |
        Select-Object -First 1 -ExpandProperty IPAddressToString
    if (-not $targetAddress) { throw "No IPv4 address returned for $HostName." }
} catch {
    $lookupFailure = $_.Exception.Message
    $targetAddress = $null
    # Owner-directed workstation recovery happens before OTA, never during a transfer.
    if (Get-Process espota -ErrorAction SilentlyContinue) {
        throw "Another OTA uploader is active. Refusing to reconnect Wi-Fi or start a concurrent upload."
    }
    if ($FallbackAddress) {
        $parsedAddress = $null
        if (-not [System.Net.IPAddress]::TryParse($FallbackAddress, [ref]$parsedAddress) -or
            $parsedAddress.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) {
            throw "The supplied recovery address must be a measured IPv4 address."
        }
        $uploadTarget = $parsedAddress.ToString()
        $targetAddress = $uploadTarget
        Write-Host "Using the supplied recovery address $uploadTarget over the existing workstation connection."
    } else {
        try {
            $interfaces = (& netsh wlan show interfaces) -join "`n"
            $interfaceMatch = [regex]::Match($interfaces, '(?m)^\s*Name\s*:\s*(.+)$')
            $profileMatch = [regex]::Match($interfaces, '(?m)^\s*Profile\s*:\s*(.+)$')
            if (-not $interfaceMatch.Success -or -not $profileMatch.Success) {
                throw "No connected Wi-Fi profile was identified for automatic reconnection."
            }
            $wifiInterface = $interfaceMatch.Groups[1].Value.Trim()
            $wifiProfile = $profileMatch.Groups[1].Value.Trim()
            Write-Warning "Hostname lookup failed: $lookupFailure Reconnecting laptop Wi-Fi using its existing profile."
            & netsh wlan disconnect "interface=$wifiInterface"
            if ($LASTEXITCODE -ne 0) { throw "Wi-Fi disconnect request failed." }
            & netsh wlan connect "name=$wifiProfile" "interface=$wifiInterface"
            if ($LASTEXITCODE -ne 0) { throw "Wi-Fi reconnect request failed." }
            Start-Sleep -Seconds 5
            Clear-DnsClientCache
            $targetAddress = [System.Net.Dns]::GetHostAddresses($HostName) |
                Where-Object { $_.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork } |
                Select-Object -First 1 -ExpandProperty IPAddressToString
            if ($targetAddress) { Write-Host "Hostname recovered after laptop Wi-Fi reconnect: $HostName ($targetAddress)." }
        } catch {
            Write-Warning "Laptop Wi-Fi recovery did not restore hostname access: $($_.Exception.Message)"
        }
    }
    if (-not $targetAddress) {
        throw "Hostname lookup failed: $lookupFailure Supply -FallbackAddress only after measuring the current board address."
    }
}
$route = Find-NetRoute -RemoteIPAddress $targetAddress | Select-Object -First 1
$localAddress = Get-NetIPAddress -InterfaceIndex $route.InterfaceIndex -AddressFamily IPv4 |
    Where-Object { $_.AddressState -eq "Preferred" } |
    Select-Object -First 1 -ExpandProperty IPAddress
if (-not $localAddress) {
    throw "No local IPv4 address can reach $HostName ($targetAddress)."
}

$controllerUri = "http://${targetAddress}:$HttpPort"
if ($HttpSourceAddress) {
    if ($Transport -ne 'Http') { throw 'A source-bound HTTP upload requires -Transport Http.' }
    $sourceIp = [Net.IPAddress]::Parse($HttpSourceAddress)
    $installedAddress = Get-NetIPAddress -IPAddress $sourceIp.IPAddressToString -AddressFamily IPv4 -ErrorAction Stop
    if ($installedAddress.AddressState -notcontains 'Preferred') { throw 'The selected source address is unavailable.' }
    if (-not ('SolsticeUploadSource' -as [type])) {
        Add-Type -TypeDefinition 'using System.Net;
        public static class SolsticeUploadSource {
            public static BindIPEndPoint Make(IPAddress address) {
                return delegate(ServicePoint point, IPEndPoint remote, int attempt) { return new IPEndPoint(address, 0); };
            }
        }'
    }
    $point = [Net.ServicePointManager]::FindServicePoint([Uri]$controllerUri)
    $point.BindIPEndPointDelegate = [SolsticeUploadSource]::Make($sourceIp)
    $localAddress = $sourceIp.IPAddressToString
}
$healthUri = "$controllerUri/api/v1/health"
$preflightDeadline = (Get-Date).AddSeconds(100)
do {
    try {
        $currentHealth = Invoke-RestMethod -Uri $healthUri -TimeoutSec 10
        break
    } catch {
        # Retry only a busy or timed-out read of the installed identity. No write has started.
        $response = $_.Exception.Response
        $readBusy = $response -and [int]$response.StatusCode -eq 503
        $readTimedOut = $_.Exception.Status -eq [Net.WebExceptionStatus]::Timeout
        if ((-not $readBusy -and -not $readTimedOut) -or (Get-Date) -ge $preflightDeadline) { throw }
        Start-Sleep -Milliseconds 700
    }
} while ($true)
$currentVersion = ConvertTo-Version -Value ([string]$currentHealth.version)
$expectedImageId = ''
if (Test-Path -LiteralPath $retainedImageInfo -PathType Leaf) {
    $imageInfoText = Get-Content -LiteralPath $retainedImageInfo -Raw
    $imageMatch = [regex]::Match($imageInfoText, '(?im)^\s*ELF file SHA256:\s*([a-f0-9]{64})\s*$')
    if ($imageMatch.Success) { $expectedImageId = $imageMatch.Groups[1].Value.ToLowerInvariant() }
}
$requireImageId = $isCurrentSchema -and -not $Rollback -and [string]$currentHealth.image_id -match '^[a-fA-F0-9]{64}$'
if ($requireImageId -and -not $expectedImageId) {
    throw "The retained image information is missing the ELF identity needed for installation verification."
}
if (-not $Rollback -and $targetVersion -le $currentVersion) {
    throw "Normal OTA requires a higher retained firmware version. Controller=$($currentHealth.version), target=$targetVersionText. Use -Rollback only for deliberate recovery."
}
Assert-SolsticeOtaIdle -BaseUri $controllerUri -Health $currentHealth # Reject a concurrent transfer before either transport starts.
if ($Rollback) {
    Write-Warning "Deliberate rollback/recovery: controller=$($currentHealth.version), target=$targetVersionText. The retained binary keeps its original identity."
}

$numericHost = $null
$hostnameWasResolved = ($uploadTarget -eq $HostName) -and -not [System.Net.IPAddress]::TryParse($HostName, [ref]$numericHost)
Write-Host "Uploading retained $targetVersionText from $localAddress to $targetAddress using $Transport."
if ($Transport -eq "Http") {
    $imageBytes = [IO.File]::ReadAllBytes($resolvedBinary)
    Invoke-BrowserFirmwareUpload -BaseUri $controllerUri -ImageBytes $imageBytes -RequestBytes $HttpChunkBytes
} else {
    $savedErrorPreference = $ErrorActionPreference
    try {
        # espota writes normal progress to stderr; Windows PowerShell must judge
        # this native process by its exit code even when all streams are captured.
        # Pass the exact address used to choose the callback interface. Resolving a
        # dual-homed mDNS name again inside espota can select the other board link,
        # leaving the board unable to reach the advertised callback address.
        $ErrorActionPreference = 'Continue'
        # The measured health response can take several seconds on the live
        # board; espota's timeout covers only the invitation phase, so leave a
        # bounded 90-second window without changing the transfer semantics.
        & $espota -i $targetAddress -I $localAddress -p 3232 -P 3233 -f $resolvedBinary -r -t 90
        $uploadExitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $savedErrorPreference
    }
    if ($uploadExitCode -ne 0) {
        throw "OTA upload failed with exit code $uploadExitCode. No alternate transport will be started automatically."
    }
}

$verifyOrigin = if ($PostBootVerificationUri) { $PostBootVerificationUri.GetLeftPart([UriPartial]::Authority) } else { $controllerUri }
Wait-ForInstalledImage -BaseUri $verifyOrigin -TargetVersionText $targetVersionText `
    -TargetVersion $targetVersion -HostName $HostName -HostnameWasResolved ($hostnameWasResolved -and -not $PostBootVerificationUri) `
    -ExpectedImageId $expectedImageId -PreviousBootId ([string]$currentHealth.boot_id) -RequireImageId $requireImageId
