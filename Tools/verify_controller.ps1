<#
Read-only, live mDNS and HTTP smoke check for the connected Solstice board.
Run only when board access is available. No numeric-IP web fallback is allowed.
#>
param([int]$TimeoutSeconds = 10)

$ErrorActionPreference = 'Stop'
$hostName = 'solstice.local'
$baseUrl = 'http://solstice.local'
$started = Get-Date -Format o

try {
    $addresses = [System.Net.Dns]::GetHostAddresses($hostName) |
        ForEach-Object { $_.IPAddressToString }
    if (-not $addresses) { throw 'No hostname address returned.' }
    Write-Output "time=$started hostname=$hostName resolved=$($addresses -join ',')"

    foreach ($path in @('/', '/api/v1/health', '/api/v1/snapshot')) {
        $response = Invoke-WebRequest -Uri "$baseUrl$path" -TimeoutSec $TimeoutSeconds -UseBasicParsing
        $body = [string]$response.Content
        if ($response.StatusCode -ne 200 -or [string]::IsNullOrWhiteSpace($body)) {
            throw "Incomplete HTTP response for $path (status $($response.StatusCode))."
        }
        if ($path -eq '/') {
            if ($body -notmatch '<html') { throw 'Dashboard response is not HTML.' }
        } else {
            $data = $body | ConvertFrom-Json
            if ($data.mdns.hostname -ne $hostName -or -not $data.mdns.online -or
                -not $data.mdns.http_service) {
                throw "Board mDNS status is not online for $path."
            }
        }
        Write-Output "path=$path status=$($response.StatusCode) bytes=$([Text.Encoding]::UTF8.GetByteCount($body))"
    }
    Write-Output 'PASS: hostname resolution and complete dashboard, health, and snapshot responses'
} catch {
    Write-Error "FAIL: $($_.Exception.Message)"
    exit 1
}
