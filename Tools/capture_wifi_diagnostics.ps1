<#
Reconnect-safe Solstice Wi-Fi diagnostics capture.
Web traffic defaults to the commissioned mDNS hostname. The owner-authorized
temporary fallback may explicitly supply a measured board address. This performs
read-only status and event capture; -Command uses the firmware's shared safe
serial/network command router.
#>
param(
    [int]$DurationSeconds = 120,
    [int]$PollSeconds = 3,
    [string]$Command = "",
    [string]$BoardHost = "solstice.local"
)

$ErrorActionPreference = 'Continue'
$baseUrl = "http://$BoardHost"
$deadline = (Get-Date).AddSeconds([Math]::Max(1, $DurationSeconds))
$commandSent = $false
$elapsed = [Diagnostics.Stopwatch]::StartNew()
$lastUptime = -1
$bootRange = $null
$lastBootId = $null
$connectionStates = @{}


# Uptime is reported in whole seconds. Include the complete HTTP round trip in
# the bounds so a slow response can overlap a previous estimate of boot time.
function Get-CaptureBootRange($Previous, [long]$RequestMs, [long]$ResponseMs, [long]$UptimeSeconds) {
    $earliest = $RequestMs - 1000L * ($UptimeSeconds + 1)
    $latest = $ResponseMs - 1000L * $UptimeSeconds
    $separate = $null -eq $Previous -or $earliest -gt $Previous.Latest -or $latest -lt $Previous.Earliest
    if (!$separate) {
        $earliest = [Math]::Max($earliest, [long]$Previous.Earliest)
        $latest = [Math]::Min($latest, [long]$Previous.Latest)
    }
    [pscustomobject]@{Earliest=$earliest; Latest=$latest; CheckIdentity=$separate}
}

while ((Get-Date) -lt $deadline) {
    $timestamp = Get-Date -Format o
    try {
        $requestMs = $elapsed.ElapsedMilliseconds
        $status = Invoke-RestMethod -Uri "$baseUrl/api/v1/diagnostics" -TimeoutSec 8
        $responseMs = $elapsed.ElapsedMilliseconds
        [pscustomobject]@{time=$timestamp; kind='status'; data=$status} | ConvertTo-Json -Compress -Depth 12
        $reception = $status.diagnostics.ble.victron_reception
        $scan = $reception.scan
        $queue = $reception.queue
        $boardMilliseconds = [int64]$status.uptime_s * 1000
        [pscustomobject]@{
            time=$timestamp
            kind='bluetooth_scanner_observation'
            board_uptime_s=$status.uptime_s
            active=[bool]$status.diagnostics.ble.scanning
            start_attempts=$scan.start_attempts
            started=$scan.started
            failed=$scan.failed
            completed=$scan.completed
            last_started_age_ms=if($null -ne $scan.last_started_ms){[Math]::Max(0,$boardMilliseconds-[int64]$scan.last_started_ms)}else{$null}
            last_completed_age_ms=if($null -ne $scan.last_completed_ms){[Math]::Max(0,$boardMilliseconds-[int64]$scan.last_completed_ms)}else{$null}
            queue_depth=$queue.depth
            queue_high_water=$queue.high_water
            queue_overflow_drops=$queue.overflow_drops
            queue_expired_drops=$queue.expired_drops
            queue_oversized_drops=$queue.oversized_drops
            queue_maximum_age_ms=$queue.maximum_age_ms
        } | ConvertTo-Json -Compress
        foreach ($deviceProperty in $reception.devices.PSObject.Properties) {
            $deviceId = $deviceProperty.Name
            $device = $deviceProperty.Value
            $controller = $status.controllers | Where-Object { $_.id -eq $deviceId } | Select-Object -First 1
            $private = if($status.smartsolar_control.device_id -eq $deviceId){$status.smartsolar_control}else{$null}
            [pscustomobject]@{
                time=$timestamp
                kind='victron_device_observation'
                board_uptime_s=$status.uptime_s
                device_id=$deviceId
                manufacturer_packets=$device.manufacturer_packets
                encrypted_packets=$device.encrypted_packets
                decoded=$device.decoded
                rejected=$device.rejected
                invalid_key=$device.invalid_key
                key_mismatch=$device.key_mismatch
                decoded_age_s=$device.decoded_age_s
                telemetry_fresh=if($null -ne $controller){[bool]$controller.fresh}else{$null}
                telemetry_age_s=if($null -ne $controller){$controller.age_s}else{$null}
                sample_recoveries=if($null -ne $controller){$controller.sample_recoveries}else{$null}
                private_ready=if($null -ne $private){[bool]$private.ready}else{$null}
                private_attempts=if($null -ne $private){$private.attempts}else{$null}
                private_error=if($null -ne $private){$private.error}else{$null}
                private_disconnect_status=if($null -ne $private){$private.last_disconnect_status}else{$null}
                private_channel_0003_age_ms=if($null -ne $private){$private.channel_0003_age_ms}else{$null}
                mode_requests=if($null -ne $private){$private.mode_requests}else{$null}
                mode_responses=if($null -ne $private){$private.mode_responses}else{$null}
                private_telemetry_records=if($null -ne $private){$private.private_telemetry_records}else{$null}
                private_telemetry_age_ms=if($null -ne $private){$private.private_telemetry_age_ms}else{$null}
                private_pv_voltage_age_ms=if($null -ne $private){$private.private_pv_voltage_age_ms}else{$null}
                private_pv_current_age_ms=if($null -ne $private){$private.private_pv_current_age_ms}else{$null}
                private_pv_power_age_ms=if($null -ne $private){$private.private_pv_power_age_ms}else{$null}
                private_battery_voltage_age_ms=if($null -ne $private){$private.private_battery_voltage_age_ms}else{$null}
                private_charge_current_age_ms=if($null -ne $private){$private.private_charge_current_age_ms}else{$null}
                private_temperature_age_ms=if($null -ne $private){$private.private_temperature_age_ms}else{$null}
                private_daily_yield_age_ms=if($null -ne $private){$private.private_daily_yield_age_ms}else{$null}
                private_maximum_power_today_age_ms=if($null -ne $private){$private.private_maximum_power_today_age_ms}else{$null}
                private_charger_state_age_ms=if($null -ne $private){$private.private_charger_state_age_ms}else{$null}
                private_charger_error_age_ms=if($null -ne $private){$private.private_charger_error_age_ms}else{$null}
            } | ConvertTo-Json -Compress
        }
        $range = Get-CaptureBootRange $bootRange $requestMs $responseMs $status.uptime_s
        if ($range.CheckIdentity -or $status.uptime_s -lt $lastUptime) {
            $health = Invoke-RestMethod -Uri "$baseUrl/api/v1/health" -TimeoutSec 8
            if (!$health.boot_id -or $health.boot_id -cne $lastBootId) {
                $connectionStates.Clear()
                [pscustomobject]@{time=(Get-Date -Format o); kind='boot'; elapsed_ms=$elapsed.ElapsedMilliseconds; data=$health} | ConvertTo-Json -Compress -Depth 12
            }
            $lastBootId = $health.boot_id
        }
        $bootRange = $range
        $lastUptime = $status.uptime_s
        $observed = @{
            wifi=[bool]$status.wifi.online
            jbd=[bool]$status.battery.jbd.fresh
            jbd_cells=[bool]$status.battery.jbd.cells_fresh
            dc_load_meter=[bool]$status.dc_load_meter.fresh
            inverter_load_meter=[bool]$status.inverter_load_meter.fresh
            SmartSolar30_control=[bool]$status.smartsolar_control.ready
        }
        foreach ($controller in $status.controllers) {
            $observed["$($controller.id)_telemetry"]=[bool]$controller.fresh
            $observed["$($controller.id)_control"]=[bool]$controller.control_online
        }
        foreach ($meter in $status.device_meters) { $observed["$($meter.id)_telemetry"]=[bool]$meter.fresh }
        foreach ($key in $observed.Keys) {
            if (!$connectionStates.ContainsKey($key) -or $connectionStates[$key] -ne $observed[$key]) {
                [pscustomobject]@{time=(Get-Date -Format o); kind='connection_observation'; device=$key; available=$observed[$key]; elapsed_ms=$elapsed.ElapsedMilliseconds; board_uptime_s=$status.uptime_s; scope='client observation; protocol first-response timing is in status'} | ConvertTo-Json -Compress
                $connectionStates[$key]=$observed[$key]
            }
        }
        $events = Invoke-RestMethod -Uri "$baseUrl/api/v1/events" -TimeoutSec 8
        [pscustomobject]@{time=$timestamp; kind='events'; data=$events} | ConvertTo-Json -Compress -Depth 12
        if ($Command -and -not $commandSent) {
            $body = @{command=$Command} | ConvertTo-Json -Compress
            $result = Invoke-RestMethod -Uri "$baseUrl/api/v1/diagnostics/command" -Method Post -ContentType 'application/json' -Body $body -TimeoutSec 8
            [pscustomobject]@{time=(Get-Date -Format o); kind='command'; data=$result} | ConvertTo-Json -Compress -Depth 12
            $commandSent = $true
        }
    } catch {
        [pscustomobject]@{time=$timestamp; kind='connection'; state='retrying'; error=$_.Exception.Message} | ConvertTo-Json -Compress
    }
    Start-Sleep -Seconds ([Math]::Max(1, $PollSeconds))
}
