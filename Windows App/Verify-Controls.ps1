param([string]$Program,[string]$Sample,[string]$Evidence)
# Inspect the product's controls in memory without opening a form, sending commands or reading another process.
$ErrorActionPreference='Stop'
Add-Type -AssemblyName System.Windows.Forms,System.Drawing,System.Net.Http,System.Web.Extensions
$lib=[Reflection.Assembly]::Load([IO.File]::ReadAllBytes([IO.Path]::GetFullPath($Program)))
$v=$lib.GetName().Version
$prefix="windows-$($v.Major)$($v.Minor)$($v.Build)-b$($v.Revision)"
$flags=[Reflection.BindingFlags]'NonPublic,Public,Instance,Static,DeclaredOnly'
$eqType=$lib.GetType('Equipment')
$eq=$eqType.GetConstructors($flags)[0].Invoke(@())
$desk=$lib.GetType('DesktopReadings').GetConstructors($flags)[0].Invoke(@())
$json=[System.Web.Script.Serialization.JavaScriptSerializer]::new()
$data=$json.DeserializeObject((Get-Content -LiteralPath $Sample -Raw -Encoding UTF8))
$quick=$eqType.GetProperty('Quick',$flags).GetValue($eq,$null)
function Update-SolsticeFixture {
    $eqType.GetMethod("Display",$flags).Invoke($eq,@($false,$data,[Uri]'http://127.0.0.1:1/'))
}
function Save-SolsticeControl ($panel,$name) {
    $panel.CreateControl()
    $panel.PerformLayout()
    $image=[Drawing.Bitmap]::new($panel.Width,$panel.Height)
    try{
        $panel.DrawToBitmap($image,[Drawing.Rectangle]::new(0,0,$image.Width,$image.Height))
        $image.Save([IO.Path]::GetFullPath((Join-Path $Evidence $name)),[Drawing.Imaging.ImageFormat]::Png)
    } finally {$image.Dispose()}
}
function Get-SolsticeSwitch($parent,$id){
    $found=$parent.Controls.Find($id,$true)
    if($found.Count -ne 1){throw "Missing or duplicate $id"}
    $button=$found[0]
    if(!$button.AccessibilityObject.Name -or $button.AccessibilityObject.Role -ne 'CheckButton'){throw "No Windows switch name or role on $id"}
    if(!$button.Parent.ClientRectangle.Contains($button.Bounds)){throw "$id exceeds row bounds"}
    if(($button.CheckState -eq "Checked") -ne [bool]($button.AccessibilityObject.State -band [System.Windows.Forms.AccessibleStates]::Checked)){throw "Checked state mismatch for $id"}
    return $button
}
try{
    $eq.Size=[Drawing.Size]::new(1040,880)
    $desk.Controls.Add($quick)
    $desk.Size=[Drawing.Size]::new(1280,742)
    $eq.CreateControl()
    $quick.SetBounds(960,101,272,632)
    # Start from the same simulated confirmed Line Power case regardless of current camper supply.
    $data.ats.requested='auto'
    $data.ats.phase='confirmed'
    $data.ats.contact_a=$false
    $data.ats.contact_b=$true
    $data.ats.fault=$false
    $data.ac_flow.ats_fault=$false
    $data.ac_flow.source_b_available=$true
    $data.ac_flow.supplying_source='source-b'
    $data.ac_flow.ats_output_ac_valid=$true
    $data.solar_automation.mode='active'
    Update-SolsticeFixture
    Save-SolsticeControl $quick "$prefix-quick.png"
    $bank=$eqType.GetField('relayRows',$flags).GetValue($eq)
    if($bank.Count -ne 8){throw 'Expected eight rows'}
    foreach($ch in 1..8){
        $output=Get-SolsticeSwitch $eq "RO$(''+$ch)Output"
        $auto=Get-SolsticeSwitch $eq "RO$(''+$ch)Auto"
        if(!$bank[$ch].Warning.Text -or !$output.AccessibleDescription.Contains($bank[$ch].Warning.Text)){throw "Missing RO$ch advisory"}
        if($output.Parent -ne $auto.Parent -or $output.Bounds.IntersectsWith($auto.Bounds)){throw "RO$ch switch placement"}
    }
    Save-SolsticeControl $eq "$prefix-equipment.png"
    Save-SolsticeControl $output.Parent.Parent "$prefix-relays.png"
    $power=$lib.GetType("DesktopReadings").GetMethod("LiveChargePower",$flags)
    foreach($w in @(0.0,0.0206,0.0999,0.1,0.5244)){
        $meter=$json.DeserializeObject('{"kind":"ProStar40"}')
        $meter['charge_power_w']=$w
        $actual=$power.Invoke($null,@($meter))
        if($actual -ne $(if($w -lt 0.1){0}else{$w})){throw "ProStar boundary $w"}
    }
    $line=Get-SolsticeSwitch $quick 'Quick_ats_source-b'
    $ownership=Get-SolsticeSwitch $quick 'Quick_ats_auto'
    if(!$ownership.Checked -or !$line.Checked -or $line.Enabled -or !$ownership.Enabled){throw 'Expected confirmed Line Power in Auto'}
    $mode=Get-SolsticeSwitch $quick 'Quick_system_manual'
    $start=$data.solar_automation.mode
    foreach($i in 1..12){
        $data.solar_automation.mode=if($i%2){'storage'}else{'active'}
        Update-SolsticeFixture
        if($mode.Checked -ne ($data.solar_automation.mode -eq 'storage')){throw 'Operating mode did not track live state'}
        Save-SolsticeControl $quick "$prefix-refresh.png"
    }
    if((Get-FileHash (Join-Path $Evidence "$prefix-quick.png")).Hash -ne (Get-FileHash (Join-Path $Evidence "$prefix-refresh.png")).Hash){throw 'Repeated painting changed pixels'}
    $quick.SetBounds(800,101,256,416)
    Save-SolsticeControl $quick "$prefix-small.png"
    if($quick.Controls[0].Bottom -gt $quick.ClientSize.Height){throw 'Quick controls clipped at minimum window size'}
    $data.ats.requested='source-b'
    Update-SolsticeFixture
    if(!$line.Enabled -or $ownership.Checked){throw 'Manual source feedback'}
    $data.ats.fault=$true
    $data.ats.phase='fault'
    $data.ats.transfer_reset_id='test-only'
    $data.ats.transfer_reset_ready=$false
    Update-SolsticeFixture
    $reset=$quick.Controls.Find('transferReset',$true)[0]
    if(!$reset.Visible -or $reset.Enabled -or (Get-SolsticeSwitch $quick 'Quick_ats_source-a').Enabled){throw 'Transfer fault handling'}
    $data.ats.transfer_reset_ready=$true
    $pin=$data.local_io.outputs[0]
    $pin.active_high=$false
    $pin.pin_high=$false
    $pin.latch_high=$false
    $pin.temporary='on'
    Update-SolsticeFixture
    if(!$reset.Enabled -or !(Get-SolsticeSwitch $eq 'RO1Output').Checked -or (Get-SolsticeSwitch $eq 'RO1Auto').Checked){throw 'Reset eligibility or active-low indication'}
    $pin.latch_high=$true
    Update-SolsticeFixture
    if((Get-SolsticeSwitch $eq 'RO1Output').CheckState -ne 'Indeterminate'){throw 'Pin/latch mismatch shown as confirmed'}
    'PASS | '+$lib.GetName().Version+' | 12 repaints, 2 window sizes, 8 relay pairs and advisories, ProStar threshold, accessible switch states, source selection, transfer fault and reset, active-low and mismatched feedback. No commands sent.'
} finally {$eq.Dispose();$desk.Dispose()}
