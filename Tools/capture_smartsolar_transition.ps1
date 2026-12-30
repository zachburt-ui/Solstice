param(
    [string]$HostName = 'solstice.local',
    [int]$StorageWaitSeconds = 8,
    [int]$ActivePolls = 8,
    [int]$PollSeconds = 2
)

$base = "http://$HostName"

function Get-EventArray {
    $raw = Invoke-RestMethod -Uri "$base/api/v1/events" -TimeoutSec 20
    $events = @()
    foreach ($candidate in @($raw)) {
        if ($candidate -is [System.Array]) {
            foreach ($inner in $candidate) {
                $events += $inner
            }
        } else {
            $events += $candidate
        }
    }
    return $events
}

function Get-DiagnosticRecord {
    param([string]$Label)

    $d = Invoke-RestMethod -Uri "$base/api/v1/diagnostics" -TimeoutSec 20
    $tr = @($d.solar_automation.direct_commands | Where-Object controller_id -eq 'TriStar60')[0]
    $ss = @($d.solar_automation.direct_commands | Where-Object controller_id -eq 'SmartSolar30')[0]
    $controllerTelemetry = @()
    foreach ($controller in @($d.controllers)) {
        if ($controller.id -in @('TriStar60', 'SmartSolar30')) {
            $controllerTelemetry += [ordered]@{
                id = $controller.id
                health = $controller.health
                fresh = $controller.fresh
                age_s = $controller.age_s
                stage = $controller.stage
                charging_enabled = $controller.charging_enabled
                pv_voltage_v = $controller.pv_voltage_v
                pv_current_a = $controller.pv_current_a
                pv_power_w = $controller.pv_power_w
                charge_current_a = $controller.charge_current_a
                charge_power_w = $controller.charge_power_w
            }
        }
    }
    [ordered]@{
        timestamp = (Get-Date).ToString('o')
        kind = $Label
        version = $d.version
        uptime_s = $d.uptime_s
        policy_mode = $d.solar_automation.mode
        battery_fresh = $d.battery.jbd.fresh
        battery_soc_pct = $d.battery.jbd.soc_pct
        controllers = $controllerTelemetry
        tristar = [ordered]@{
            command_on = $tr.command_on
            acknowledged = $tr.acknowledged
            readback_matched = $tr.readback_matched
            age_ms = $tr.age_ms
            message = $tr.message
        }
        smartsolar = [ordered]@{
            command_on = $ss.command_on
            acknowledged = $ss.acknowledged
            readback_matched = $ss.readback_matched
            age_ms = $ss.age_ms
            message = $ss.message
        }
        smartsolar_control = [ordered]@{
            phase = $d.smartsolar_control.phase
            ready = $d.smartsolar_control.ready
            connected = $d.smartsolar_control.connected
            pending = $d.smartsolar_control.pending
            error = $d.smartsolar_control.error
            condition = $d.smartsolar_control.condition
            mode = $d.smartsolar_control.mode
            mode_age_ms = $d.smartsolar_control.mode_age_ms
            session_refreshing = $d.smartsolar_control.session_refreshing
            session_refresh_age_ms = $d.smartsolar_control.session_refresh_age_ms
            command_set_submitted_ms = $d.smartsolar_control.command_set_submitted_ms
            command_get_submitted_ms = $d.smartsolar_control.command_get_submitted_ms
            command_mode_notification_ms = $d.smartsolar_control.command_mode_notification_ms
            command_get_to_mode_notification_ms = $d.smartsolar_control.command_get_to_mode_notification_ms
            command_deadline_ms = $d.smartsolar_control.command_deadline_ms
            command_timed_out_ms = $d.smartsolar_control.command_timed_out_ms
            write_submitted = $d.smartsolar_control.write_submitted
            gatt_peer_acknowledged = $d.smartsolar_control.gatt_peer_acknowledged
            readback_matched = $d.smartsolar_control.readback_matched
            last_mode_write = $d.smartsolar_control.last_mode_write
            last_mode_readback = $d.smartsolar_control.last_mode_readback
        }
    } | ConvertTo-Json -Compress -Depth 12
}

function Get-EventRecords {
    param(
        [string]$Label,
        [int]$AfterSequence
    )

    $events = @(Get-EventArray)
    for ($eventIndex = 0; $eventIndex -lt $events.Count; $eventIndex++) {
        $eventItem = $events[$eventIndex]
        $sequenceProperty = $eventItem.PSObject.Properties['sequence']
        if ($null -eq $sequenceProperty) {
            continue
        }
        $sequence = [int]$sequenceProperty.Value
        if ($sequence -gt $AfterSequence) {
            [ordered]@{
                timestamp = (Get-Date).ToString('o')
                kind = $Label
                sequence = $sequence
                monotonic_ms = $eventItem.monotonic_ms
                severity = $eventItem.severity
                source = $eventItem.source
                message = $eventItem.message
            } | ConvertTo-Json -Compress
        }
    }
}

Write-Output (Get-DiagnosticRecord 'baseline')
$baselineEvents = @(Get-EventArray)
$baselineLast = 0
for ($eventIndex = 0; $eventIndex -lt $baselineEvents.Count; $eventIndex++) {
    $sequenceProperty = $baselineEvents[$eventIndex].PSObject.Properties['sequence']
    if ($null -ne $sequenceProperty) {
        $baselineLast = [int]$sequenceProperty.Value
    }
}

$timer = [Diagnostics.Stopwatch]::StartNew()
$storageResponse = Invoke-RestMethod -Uri "$base/api/v1/settings" -Method Put -ContentType 'application/json' -Body '{"mode":"storage"}' -TimeoutSec 20
[ordered]@{
    timestamp = (Get-Date).ToString('o')
    kind = 'put_storage'
    elapsed_ms = $timer.ElapsedMilliseconds
    response_mode = $storageResponse.mode
} | ConvertTo-Json -Compress

Start-Sleep -Seconds $StorageWaitSeconds
Write-Output (Get-DiagnosticRecord 'after_storage_wait')
Get-EventRecords 'events_after_storage' $baselineLast

$timer = [Diagnostics.Stopwatch]::StartNew()
$activeResponse = Invoke-RestMethod -Uri "$base/api/v1/settings" -Method Put -ContentType 'application/json' -Body '{"mode":"active"}' -TimeoutSec 20
[ordered]@{
    timestamp = (Get-Date).ToString('o')
    kind = 'put_active'
    elapsed_ms = $timer.ElapsedMilliseconds
    response_mode = $activeResponse.mode
} | ConvertTo-Json -Compress

for ($i = 1; $i -le $ActivePolls; $i++) {
    Start-Sleep -Seconds $PollSeconds
    Write-Output (Get-DiagnosticRecord ("active_poll_{0}" -f $i))
}

Get-EventRecords 'events_after_active' $baselineLast
