[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$FirmwareBinary,

    [string]$Port,

    [ValidateSet("usb-reset", "default-reset", "no-reset")]
    [string]$BeforeReset = "usb-reset",

    [switch]$PlanOnly
)

$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $PSScriptRoot
$binsRoot = Join-Path $projectRoot "Firmware Releases"
$partitionFile = Join-Path $projectRoot "ESP32 Flash Layout\partitions.csv"
$slotSize = 0x300000
$slotAddresses = @("0x10000", "0x310000")

function Fail([string]$Message) {
    throw $Message
}

$binaryPath = [System.IO.Path]::GetFullPath($FirmwareBinary)
if (-not (Test-Path -LiteralPath $binaryPath -PathType Leaf)) {
    Fail "Firmware binary not found: $binaryPath"
}

$binary = Get-Item -LiteralPath $binaryPath
if ($binary.Length -le 0 -or $binary.Length -gt $slotSize) {
    Fail "Application image is $($binary.Length) bytes; required range is 1..$slotSize bytes."
}

$manifestPath = $binaryPath -replace '\.application\.bin$', '.manifest.json'
if (-not (Test-Path -LiteralPath $manifestPath -PathType Leaf)) {
    Fail "Matching retained manifest not found: $manifestPath"
}

$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json
$hash = (Get-FileHash -LiteralPath $binaryPath -Algorithm SHA256).Hash.ToLowerInvariant()
$manifestPathValue = [System.IO.Path]::GetFullPath([string]$manifest.binary)
# A retained manifest may name the old flat location, but only for its own version and filename.
if ($binary.Name -notmatch '^Solstice_(v\d+\.\d+(?:\.\d+)?)_.+\.application\.bin$') { Fail "Unrecognized release name." }
$archiveFolder = Join-Path $binsRoot $Matches[1]
if ($binary.DirectoryName -ne $archiveFolder) { Fail "Use the application in its own version folder." }
$oldProject = Join-Path (Split-Path -Parent $projectRoot) 'Solstice_Camper_Controller'
$previousFolder = Join-Path (Join-Path $oldProject 'Firmware Releases') $Matches[1]
$previousBinary = Join-Path $previousFolder $binary.Name
$originalPath = Join-Path (Join-Path $oldProject 'Bins') $binary.Name
if ($manifestPathValue -notin @($binaryPath,$originalPath,$previousBinary)) {
    Fail "Manifest binary path does not match the selected file."
}
if ([string]$manifest.binary_sha256 -ne $hash) {
    Fail "Manifest SHA-256 does not match the selected file."
}
if ([int64]$manifest.binary_bytes -ne $binary.Length) {
    Fail "Manifest byte count does not match the selected file."
}
if ([int64]$manifest.application_slot_bytes -ne $slotSize) {
    Fail "Manifest app-slot size does not match the commissioned partition map."
}
if (-not (Test-Path -LiteralPath $partitionFile -PathType Leaf)) {
    Fail "Commissioned partition map not found: $partitionFile"
}

Write-Host "USB RECOVERY PLAN"
Write-Host "Image: $binaryPath"
Write-Host "Version: $($manifest.version)"
Write-Host "Bytes: $($binary.Length)"
Write-Host "SHA-256: $hash"
Write-Host "Writes: ota_0 at $($slotAddresses[0]); ota_1 at $($slotAddresses[1])"
Write-Host "Erase-all: disabled; NVS, otadata, partition table, and filesystem are untouched"

if ($PlanOnly) {
    exit 0
}

if ([string]::IsNullOrWhiteSpace($Port)) {
    $ports = @(Get-CimInstance Win32_SerialPort -ErrorAction SilentlyContinue |
        Where-Object { $_.DeviceID } |
        Select-Object -ExpandProperty DeviceID)
    if ($ports.Count -ne 1) {
        if ($ports.Count -eq 0) {
            Fail "No serial port is present. Connect the board in native USB recovery/download mode and rerun with -Port COMx."
        }
        Fail "Multiple serial ports are present ($($ports -join ', ')); rerun with the board's -Port COMx explicitly."
    }
    $Port = $ports[0]
}

$python = (Get-Command python -ErrorAction SilentlyContinue).Source
if ([string]::IsNullOrWhiteSpace($python)) {
    Fail "Python is not available; the maintained esptool installation cannot be invoked."
}

$arguments = @(
    "-m", "esptool",
    "--chip", "esp32s3",
    "--port", $Port,
    "--baud", "921600",
    "--before", $BeforeReset,
    "--after", "hard-reset",
    "write-flash",
    "--flash-mode", "dio",
    "--flash-freq", "80m",
    "--flash-size", "16MB",
    $slotAddresses[0], $binaryPath,
    $slotAddresses[1], $binaryPath
)

Write-Host "Port: $Port"
Write-Host "Starting one non-erasing dual-slot write."
& $python @arguments
if ($LASTEXITCODE -ne 0) {
    Fail "esptool failed with exit code $LASTEXITCODE. No erase-all operation was requested."
}

Write-Host "USB APPLICATION FLASH COMPLETE: both OTA application slots were written and esptool returned exit 0."
Write-Host "This does not by itself prove boot, Wi-Fi, HTTP, or live UI recovery; perform those checks after reset."
