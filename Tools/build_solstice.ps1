param(
    [string]$ArduinoCli = "",
    [switch]$SkipContractTests,
    [switch]$RetainDebugElf,
    [switch]$CleanBuild,
    [string]$PositionMapBase = "",
    [string]$PositionMapCorrected = "",
    [string]$Bluetooth9Root = (Join-Path $env:LOCALAPPDATA 'Solstice\BuildTools\Bluetooth9')
)

$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $PSScriptRoot
$firmwareRoot = Join-Path $projectRoot "Firmware"
$binsRoot = Join-Path $projectRoot "Firmware Releases"
$firmwareEntry = Join-Path $firmwareRoot "Firmware.ino"
$partitionSource = Join-Path $projectRoot "ESP32 Flash Layout\partitions.csv"
$fqbn = "esp32:esp32:esp32s3:USBMode=hwcdc,CDCOnBoot=cdc,PSRAM=opi,FlashSize=16M,PartitionScheme=custom"
$wifiInitLinkProperty = 'compiler.c.elf.extra_flags=-Wl,--wrap=esp_wifi_init'
$utf8NoBom = [System.Text.UTF8Encoding]::new($false)

New-Item -ItemType Directory -Path $binsRoot -Force | Out-Null
$lockPath = Join-Path $binsRoot ".production-build.lock"
$buildLock = $null
$temporaryRoot = $null
$originalFirmware = $null
$versionCommitted = $false

function Get-SolsticeBluetoothSdk {
    param([string]$BluetoothRoot,[string]$ArduinoToolsRoot)
    # Use the installed release for linker blobs, toolchain and flags. Recompile the component that sizes the host and controller.
    $manifest = Join-Path $BluetoothRoot 'overlay-3.3.8-9/manifest.json'
    $generator = @'
import collections,hashlib,json,os,re,shutil,subprocess,sys,tarfile
from pathlib import Path
home,tools=map(Path,sys.argv[1:])
stock=tools/'esp32s3-libs'/'3.3.8'
host=home/'overlay-3.3.8-9'
overlay=host/'sdk'
work=host/'objects'
work.mkdir(parents=True,exist_ok=True)
tool=tools/'esp-x32'/'2601'/'bin'
gcc=tool/'xtensa-esp32s3-elf-gcc.exe'
ar=tool/'xtensa-esp32s3-elf-ar.exe'
def digest(f):
    with f.open('rb') as s:
        return hashlib.file_digest(s,'sha256').hexdigest()
def require(condition,reason):
    if not condition:
        raise RuntimeError(reason)
def execute(cmd,**kwargs):
    return subprocess.run(list(map(str,cmd)),check=True,cwd=work,**kwargs)
def inventory(path):
    return sorted(execute([ar,'t',path],capture_output=True,text=True).stdout.splitlines())
def source(name,expected):
    path=home/name
    require(path.is_file() and digest(path)==expected,'Check the pinned source archive '+str(path))
    return path
idf=source('idf-src.tar.gz','b701e034152cc6748d2d04cf9af34fa709c68eb8018204c7f7669e66226d75be')
nim=source('nimble-5c1a43ca3d205c3d5183e57dedce335fb6a81155.tar.gz','f25b9158cac426e3bab432ea9d20074da094d2040d4c30ff89f157075a6c3e9c')
sdkhash=digest(stock/'sdkconfig')
require(sdkhash=='586165cee4ffbbda5c9b5e1436c34e83d02ff9205c0fa7c850a2b90ca449effa','The installed SDK configuration changed')
memberNames=inventory(stock/'lib/libbt.a')
require(len(memberNames)==233,'Unexpected stock Bluetooth library')
defines={'BT_NIMBLE_MAX_CONNECTIONS':9,'BT_CTRL_BLE_MAX_ACT':10,'BT_CTRL_BLE_MAX_ACT_EFF':10}
files=[stock/'lib/libbt.a',stock/'ld/libbtdm_app.a',stock/'flags/includes',stock/'flags/defines',stock/'flags/c_flags',*sorted(stock.glob('*/include/sdkconfig.h'))]
inputs={'stock':{str(k.relative_to(stock)):digest(k) for k in files},'config':sdkhash,'idf':digest(idf),'nimble':digest(nim),'compiler':digest(gcc),'limits':defines,'provisioner':digest(Path(__file__))}
manifest=host/'manifest.json'
target=overlay/'lib/libbt.a'
if manifest.exists() and target.exists():
    prior=json.loads(manifest.read_text(encoding='utf8'))
    if prior.get('inputs')==inputs and prior.get('libbt_sha256')==digest(target) and all((overlay/k).is_file() and digest(overlay/k)==v for k,v in prior.get('headers',{}).items()):
        print('Bluetooth SDK reused after hash verification',flush=True)
        sys.exit(0)
# The stock SDK already contains the matching prebuilt ESP32-S3 radio blob. No separate third-party blobs are linked.
print('Preparing the private ESP32-S3 Bluetooth component',flush=True)
shutil.copytree(stock,overlay,dirs_exist_ok=True)
bt=work/'bt'
def extract(archive,strip,dest):
    with tarfile.open(archive,'r:gz') as src:
        for item in src:
            rel=item.name.split('/',1)[-1]
            if not rel.startswith(strip) or not item.isfile():
                continue
            item.name=rel[len(strip):]
            src.extract(item,dest,filter='data')
extract(idf,'components/bt/',bt)
extract(nim,'',bt/'host/nimble/nimble')
require((bt/'host/nimble/nimble/nimble/host/src/ble_hs.c').is_file(),'Missing pinned NimBLE sources')
def set_limits(path,header):
    text=path.read_text('utf8')
    for key,v in defines.items():
        label=('#define CONFIG_'+key+' ' if header else 'CONFIG_'+key+'=')
        text,n=re.subn('(?m)^'+re.escape(label)+r'\d+$',label+str(v),text)
        require(n==1,'Unexpected SDK setting '+key+' in '+str(path))
    path.write_text(text,encoding='utf8',newline='\n')
set_limits(overlay/'sdkconfig',False)
headers=sorted(overlay.glob('*/include/sdkconfig.h'))
require(len(headers)==5,'Missing ESP32-S3 memory options')
for path in headers:
    set_limits(path,True)
# Evaluate the pinned component's own source selection with the same Kconfig table as Arduino.
declarations=[]
for row in (overlay/'sdkconfig').read_text('utf8').splitlines():
    if row.startswith('CONFIG_') and '=' in row:
        key,value=row.split('=',1)
        if value.startswith('"'):
            value=json.loads(value)
        declarations.append('set('+key+' [==['+value+']==])')
cmake=r'''
set(idf_target esp32s3)
macro(idf_build_get_property name property)
  set(${name} esp32s3)
endmacro()
macro(idf_component_register)
  cmake_parse_arguments(BT "" "" "SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES;LDFRAGMENTS" ${ARGN})
  file(WRITE "../component.jsonl" "${BT_SRCS}\n${BT_INCLUDE_DIRS};${BT_PRIV_INCLUDE_DIRS}\n")
  return()
endmacro()
include(CMakeLists.txt)
'''
(bt/'collect.cmake').write_text('cmake_minimum_required(VERSION 3.16)\n'+'\n'.join(declarations)+'\n'+cmake,encoding='utf8')
subprocess.run(['cmake','-P','collect.cmake'],cwd=bt,check=True)
sources,inc=(work/'component.jsonl').read_text('utf8').splitlines()
sources=[(bt/x).resolve() for x in sources.split(';') if x]
require(all(x.is_file() for x in sources),'Missing Bluetooth source '+str([x.name for x in sources if not x.is_file()][:8]))
names=sorted(x.name+'.obj' for x in sources)
require(names==memberNames,'Source members differ from stock: '+str(collections.Counter(names)-collections.Counter(memberNames))+' missing '+str(collections.Counter(memberNames)-collections.Counter(names)))
# Object directories distinguish duplicate source names while preserving the original archive's symbol layout.
def quote(v):return '"'+Path(v).as_posix()+'"'
flags=[(overlay/'flags/c_flags').read_text('utf8').strip(),(overlay/'flags/defines').read_text('utf8').strip(),'-Os -g0 -Wno-implicit-fallthrough -Wno-unused-const-variable -Wno-format','-I'+quote(overlay/'qio_opi/include')]
flags+=['-I'+quote((bt/x).resolve()) for x in inc.split(';') if x]
flags+=['-iprefix "'+(overlay/'include').as_posix()+'/"',(overlay/'flags/includes').read_text('utf8').strip()]
(work/'bluetooth.rsp').write_text('\n'.join(flags)+'\n',encoding='utf8')
def ninja_path(p):return p.as_posix().replace('$','$$').replace(':','$:').replace(' ','$ ')
ninja=['rule cc','  command = '+quote(gcc)+' @bluetooth.rsp -MMD -MF $out.d -c $in -o $out','  depfile = $out.d','  deps = gcc','  description = Bluetooth $out']
objects=[]
for i,path in enumerate(sources):
    obj=f'o{i}/{path.name}.obj'
    objects.append(obj)
    ninja.append('build '+obj+': cc '+ninja_path(path)+' | bluetooth.rsp')
(work/'build.ninja').write_text('\n'.join(ninja)+'\n',encoding='utf8')
execute(['ninja','-j',str(min(12,os.cpu_count() or 4))])
archive=work/'libbt.a'
if archive.exists():archive.unlink()
(work/'objects.rsp').write_text('\n'.join(objects)+'\n',encoding='utf8')
execute([ar,'qcsD','libbt.a','@objects.rsp'])
require(inventory(archive)==memberNames,'The rebuilt Bluetooth component is incomplete')
require(digest(archive)!=digest(stock/'lib/libbt.a'),'Bluetooth library did not change')
shutil.copy2(archive,target)
record=dict(inputs=inputs,headers={str(p.relative_to(overlay)):digest(p) for p in headers+[overlay/'sdkconfig']},libbt_sha256=digest(target),object_count=len(objects))
manifest.write_text(json.dumps(record,indent=2)+'\n',encoding='utf8')
print('Bluetooth component ready, '+str(len(objects))+' matching objects',flush=True)
'@
    $helper = Join-Path $BluetoothRoot 'build_component.py'
    [IO.File]::WriteAllText($helper, $generator, [Text.UTF8Encoding]::new($false))
    & python -B $helper $BluetoothRoot $ArduinoToolsRoot | Out-Host
    if ($LASTEXITCODE -ne 0) { throw 'Bluetooth component build failed. No application was built.' }
    return (Split-Path -Parent $manifest)
}

function Get-NextFirmwareVersion {
    param([Parameter(Mandatory = $true)][string]$SourceText)

    $versionMatches = [regex]::Matches($SourceText, 'SOLSTICE_VERSION\[\]\s*=\s*"v(?<major>\d+)\.(?<minor>\d+)\.(?<patch>\d+)"')
    if ($versionMatches.Count -ne 1) {
        throw "Firmware.ino must contain one three-part SOLSTICE_VERSION value."
    }

    try {
        $highest = [version]::new(
            [int]$versionMatches[0].Groups['major'].Value,
            [int]$versionMatches[0].Groups['minor'].Value,
            [int]$versionMatches[0].Groups['patch'].Value
        )
    } catch {
        throw "Firmware version contains a component outside the supported numeric range."
    }
    # Reserve all historical identities, including releases moved out of the active folder.
    $releaseFolders = @($binsRoot)
    $archiveRoot = $binsRoot
    if (Test-Path -LiteralPath $archiveRoot -PathType Container) {
        $releaseFolders += @(Get-ChildItem -LiteralPath $archiveRoot -Directory | Where-Object Name -match '^v\d+\.\d+(\.\d+)?$' | Select-Object -ExpandProperty FullName)
    }
    Get-ChildItem -LiteralPath $releaseFolders -File -ErrorAction Stop | ForEach-Object {
        $filenameMatch = [regex]::Match($_.Name, '^Solstice_v(?<major>\d+)\.(?<minor>\d+)(?:\.(?<patch>\d+))?_')
        if ($filenameMatch.Success) {
            $artifactPatch = if ($filenameMatch.Groups['patch'].Success) { [int]$filenameMatch.Groups['patch'].Value } else { 0 }
            try { $artifactVersion = [version]::new([int]$filenameMatch.Groups['major'].Value, [int]$filenameMatch.Groups['minor'].Value, $artifactPatch) }
            catch { throw "Cannot calculate a release from artifact filename $($_.Name)." }
            if ($artifactVersion -gt $highest) { $highest = $artifactVersion }
        }
        if ($_.Name -match '^Solstice_v.*\.manifest\.json$') {
            try {
                $manifest = Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json
                if ([string]$manifest.version -match '^v?(?<major>\d+)\.(?<minor>\d+)(?:\.(?<patch>\d+))?$') {
                    $manifestPatch = if ($Matches.patch) { [int]$Matches.patch } else { 0 }
                    $manifestVersion = [version]::new([int]$Matches.major, [int]$Matches.minor, $manifestPatch)
                    if ($manifestVersion -gt $highest) { $highest = $manifestVersion }
                }
            } catch {
                # A malformed historical manifest cannot be rewritten or used
                # as version evidence; its parseable filename still reserves
                # the release identity above.
            }
        }
    }

    # Owner's decimal carry: 1.6.9 -> 1.7.0, 1.9.9 -> 2.0.0.
    # Carry historical out-of-range components forward without rewriting artifacts.
    [long]$patch = [long]$highest.Build + 1
    [long]$minor = [long]$highest.Minor + [long][math]::Floor($patch / 10)
    [long]$major = [long]$highest.Major + [long][math]::Floor($minor / 10)
    if ($major -gt [int]::MaxValue) { throw "Firmware MAJOR is at its maximum and cannot roll over safely." }
    return "v$major.$($minor % 10).$($patch % 10)"
}

try {
    try {
        $buildLock = [System.IO.FileStream]::new($lockPath, [System.IO.FileMode]::OpenOrCreate,
            [System.IO.FileAccess]::ReadWrite, [System.IO.FileShare]::None, 4096, [System.IO.FileOptions]::DeleteOnClose)
    } catch {
        throw "Another Solstice production build is active. Builds must remain serialized."
    }

    if (-not (Test-Path -LiteralPath $firmwareEntry -PathType Leaf)) { throw "Missing firmware entry: $firmwareEntry" }
    if (-not (Test-Path -LiteralPath $partitionSource -PathType Leaf)) { throw "Missing partition table: $partitionSource" }

    if ([string]::IsNullOrWhiteSpace($ArduinoCli)) {
        $installedCli = "C:\Program Files\Arduino CLI\arduino-cli.exe"
        if (Test-Path -LiteralPath $installedCli -PathType Leaf) {
            $ArduinoCli = $installedCli
        } else {
            $command = Get-Command arduino-cli -ErrorAction SilentlyContinue
            if (-not $command) { throw "Arduino CLI is not installed or discoverable." }
            $ArduinoCli = $command.Source
        }
    }
    if (-not (Test-Path -LiteralPath $ArduinoCli -PathType Leaf)) { throw "Arduino CLI not found: $ArduinoCli" }

    $originalFirmware = [System.IO.File]::ReadAllText($firmwareEntry)
    $nextVersion = Get-NextFirmwareVersion -SourceText $originalFirmware
    $updatedFirmware = [regex]::Replace(
        $originalFirmware,
        'SOLSTICE_VERSION\[\]\s*=\s*"v\d+\.\d+\.\d+"',
        "SOLSTICE_VERSION[] = `"$nextVersion`"",
        1
    )
    if ($updatedFirmware -eq $originalFirmware) { throw "The source version was not advanced." }
    [System.IO.File]::WriteAllText($firmwareEntry, $updatedFirmware, $utf8NoBom)

    if (-not $SkipContractTests) {
        & python -B (Join-Path $projectRoot "Tests/test_firmware_contract.py")
        if ($LASTEXITCODE -ne 0) { throw "Firmware contract tests failed before compile." }
    }

    $timestamp = Get-Date -Format "yyyyMMdd_HHmmss"
    $sketchName = "SolsticeBuild"
    $temporaryRoot = Join-Path ([System.IO.Path]::GetTempPath()) ("SolsticeRelease_" + [Guid]::NewGuid().ToString("N"))
    $stageRoot = Join-Path $temporaryRoot $sketchName
    $buildRoot = Join-Path $temporaryRoot "build"
    New-Item -ItemType Directory -Path $stageRoot, $buildRoot -Force | Out-Null

        # Use an isolated SDK for both Arduino compilation and final link.
    $arduinoTools = Join-Path $env:LOCALAPPDATA 'Arduino15\packages\esp32\tools'
    $bluetoothHome = Get-SolsticeBluetoothSdk -BluetoothRoot $Bluetooth9Root -ArduinoToolsRoot $arduinoTools
    $bluetoothManifest = Get-Content -LiteralPath (Join-Path $bluetoothHome 'manifest.json') -Raw | ConvertFrom-Json
    $bluetooth9SdkPath = [IO.Path]::GetFullPath((Join-Path $bluetoothHome 'sdk')) # Arduino's Windows COPY hook needs a native path including the drive and separators.
    $bluetooth9SdkProperty = "compiler.sdk.path=$bluetooth9SdkPath"

    # Stage only live sketch files. The same relative paths identify the retained source hashes.
    $sourceFiles = [ordered]@{}
    foreach ($sourceFile in (Get-ChildItem -LiteralPath $firmwareRoot -File | Sort-Object Name)) {
        if ($sourceFile.Extension -notin @('.ino', '.cpp', '.h')) { continue }
        $relative = $sourceFile.Name
        $sourceFiles[$relative] = $sourceFile.FullName
        $stagedFile = Join-Path $stageRoot $relative
        Copy-Item -LiteralPath $sourceFile.FullName -Destination $stagedFile
        if ((Get-FileHash -LiteralPath $stagedFile).Hash -ne (Get-FileHash -LiteralPath $sourceFile.FullName).Hash) {
            throw "Staged source mismatch for $relative"
        }
    }
    $stagedEntry = Join-Path $stageRoot "Firmware.ino"
    $namedEntry = Join-Path $stageRoot "$sketchName.ino"
    if (-not (Test-Path -LiteralPath $stagedEntry -PathType Leaf)) { throw "Staged firmware entry is missing." }
    Move-Item -LiteralPath $stagedEntry -Destination $namedEntry
    Copy-Item -LiteralPath $partitionSource -Destination (Join-Path $stageRoot "partitions.csv")

    # Apply only a reviewed installation correction to the disposable sketch copy.
    if ($PositionMapBase -or $PositionMapCorrected) {
        if (-not ($PositionMapBase -and $PositionMapCorrected)) { throw 'Supply both position map review files.' }
        $positionSource = Join-Path $stageRoot 'Flash_Logging.ino'
        @'
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from solstice_management import stage_transfer_position_swap
source = Path(sys.argv[2])
staged = stage_transfer_position_swap(source.read_text(encoding='utf-8'), sys.argv[3], sys.argv[4])
source.write_bytes(staged.encode('utf-8'))
'@ | python -B - $PSScriptRoot $positionSource $PositionMapBase $PositionMapCorrected
        if ($LASTEXITCODE -ne 0) { throw 'Transfer position review failed.' }
        $positionDeclaration = (Select-String -LiteralPath $positionSource -SimpleMatch 'constexpr uint32_t positionSwap[] =').Line.Trim().Split(';')[0] + ';'
        $positionHash = (Get-FileHash -LiteralPath $positionSource -Algorithm SHA256).Hash.ToLowerInvariant()
        Write-Host 'Staged reviewed one-time transfer position exchange for the matching SD settings.'
    }

    # Embed only the public keys for publication and management. The dashboard is published to SD separately.
    @'
import pathlib, sys
from cryptography.hazmat.primitives import serialization
from cryptography import x509
sys.path.insert(0,sys.argv[2])
from publish_dashboard import identity
_,certificate=identity(True)
key=x509.load_pem_x509_certificate(certificate).public_key().public_bytes(serialization.Encoding.PEM,serialization.PublicFormat.SubjectPublicKeyInfo).decode('ascii')
source=pathlib.Path(sys.argv[1]); text=source.read_text(encoding='utf-8')
marker='SOLSTICE_DASHBOARD_PUBLIC_KEY_STAGING_MARKER'
if text.count(marker)!=1: raise ValueError('Dashboard verification key marker missing')
from solstice_management import stage
source.write_bytes(stage(text.replace(marker,key)).encode('utf-8'))
'@ | python -B - (Join-Path $stageRoot 'Web_Server.ino') $PSScriptRoot
    if ($LASTEXITCODE -ne 0) { throw 'Could not stage dashboard or management public key.' }

    $linkProperty = $wifiInitLinkProperty + ' -flto -frtti' # The bare switch overrides the SDK's preceding -fno-lto.
    $sizeOptimizationProperty = 'compiler.optimization_flags=-Os -flto'
    $makeForLink = Get-Command mingw32-make.exe -ErrorAction SilentlyContinue
    $linkWorkers = [Math]::Min(8, [Environment]::ProcessorCount)
    if ($makeForLink -and $linkWorkers -gt 1) { $linkProperty += " -flto=$linkWorkers" } # Optimize partitions in parallel.
    $directoryOutput = @(& $ArduinoCli config get directories.user) # Let the CLI exit normally before consuming its single path.
    $arduinoUserDirectory = ($directoryOutput -join [Environment]::NewLine).Trim()
    if ($LASTEXITCODE -ne 0 -or -not $arduinoUserDirectory) { throw 'Could not locate the installed Arduino user libraries.' } # Refuse an ambiguous or missing library source.
    $pixelLibrarySource = Join-Path $arduinoUserDirectory 'libraries\Adafruit_NeoPixel' # Use the same installed library selected by the previous build.
    $pixelLibraryStage = Join-Path $temporaryRoot 'Adafruit_NeoPixel' # Keep the compatibility correction inside this build's temporary staging area.
    if (-not (Test-Path -LiteralPath (Join-Path $pixelLibrarySource 'esp.c') -PathType Leaf)) { throw 'The installed NeoPixel ESP32 source is unavailable.' } # Never substitute an unknown driver.
    Copy-Item -LiteralPath $pixelLibrarySource -Destination $pixelLibraryStage -Recurse # Preserve the installed user library without modifying it.
    $pixelEspSource = Join-Path $pixelLibraryStage 'esp.c' # Correct only the staged ESP32 C definition used by the compiler.
    $pixelText = [System.IO.File]::ReadAllText($pixelEspSource) # Inspect the exact installed source before applying the scoped compatibility correction.
    $oldPixelSignature = 'void espShow(uint8_t pin, uint8_t *pixels, uint32_t numBytes, boolean is800KHz)' # Match the known mismatched C signature exactly.
    $newPixelSignature = 'void espShow(uint16_t pin, uint8_t *pixels, uint32_t numBytes, uint8_t is800KHz)' # Match the existing C++ caller's parameter types.
    if (([regex]::Matches($pixelText, [regex]::Escape($oldPixelSignature))).Count -ne 2) { throw 'The NeoPixel ESP32 signatures differ from the reviewed source; inspect before building.' } # Refuse an unreviewed dependency version instead of editing it blindly.
    [System.IO.File]::WriteAllText($pixelEspSource, $pixelText.Replace($oldPixelSignature, $newPixelSignature), $utf8NoBom) # Apply the same ABI correction to the two ESP-IDF branches.
    # Cache only compiler inputs and object files. Release output is always a new directory.
    $pathHasher = [System.Security.Cryptography.SHA256]::Create()
    try {
        $checkoutPath = [IO.Path]::GetFullPath($projectRoot).ToUpperInvariant()
        $checkoutKey = [BitConverter]::ToString($pathHasher.ComputeHash($utf8NoBom.GetBytes($checkoutPath))).Replace('-', '').Substring(0, 16)
    } finally { $pathHasher.Dispose() }
    $cacheHome = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) "Solstice\BuildCache\$checkoutKey"
    $compileCache = Join-Path $cacheHome 'compiler'
    $compileSketch = Join-Path $cacheHome $sketchName
    $compilePixel = Join-Path $cacheHome 'Adafruit_NeoPixel'
    $cacheStamp = Join-Path $cacheHome 'last-success.txt'
    $cliIdentity = & $ArduinoCli version
    if ($LASTEXITCODE -ne 0) { throw 'Could not identify the Arduino CLI.' }
    $coreCatalog = & $ArduinoCli core list --format json
    if ($LASTEXITCODE -ne 0) { throw 'Could not identify the installed ESP32 core.' }
    $platform = ($coreCatalog | Out-String | ConvertFrom-Json).platforms | Where-Object id -eq 'esp32:esp32'
    if (-not $platform.installed_version) { throw 'The ESP32 core version is unavailable.' }
    $cacheIdentity = @($ArduinoCli, ($cliIdentity -join ' '), $platform.installed_version, $fqbn, $linkProperty, $sizeOptimizationProperty, $bluetooth9SdkProperty, $bluetoothManifest.libbt_sha256, (Get-FileHash -LiteralPath $partitionSource).Hash) -join '|'
    $priorIdentity = if (Test-Path -LiteralPath $cacheStamp) { [IO.File]::ReadAllText($cacheStamp) }
    # A failed or interrupted compile must leave the next build eligible for a full recovery.
    New-Item -ItemType Directory -Path $cacheHome -Force | Out-Null
    [IO.File]::WriteAllText($cacheStamp, '', $utf8NoBom)
    $inputSync = @'
import filecmp, os, pathlib, shutil, sys
cache = pathlib.Path(sys.argv[1]).resolve()
counts = [0, 0]
for supplied, dirname in [(sys.argv[2], 'SolsticeBuild'), (sys.argv[3], 'Adafruit_NeoPixel')]:
    source = pathlib.Path(supplied).resolve()
    dest = cache / dirname
    if dest.resolve().parent != cache:
        raise ValueError('Unexpected compiler staging path')
    dest.mkdir(exist_ok=True)
    expected = set()
    for entry in source.rglob('*'):
        if not entry.is_file():
            continue
        relative = entry.relative_to(source)
        expected.add(relative)
        target = dest / relative
        if not target.resolve().is_relative_to(dest):
            raise ValueError('Compiler input escaped its staging directory')
        if target.is_file() and filecmp.cmp(entry, target, shallow=False):
            continue
        target.parent.mkdir(parents=True, exist_ok=True)
        partial = target.with_name(target.name + '.sync-tmp')
        shutil.copyfile(entry, partial)
        os.replace(partial, target)
        counts[0] += 1
    for target in dest.rglob('*'):
        relative = target.relative_to(dest)
        if dirname == 'SolsticeBuild' and relative.parts[0] == 'build':
            continue  # Arduino's exported binaries are outputs, not deleted sketch inputs.
        if target.is_file() and relative not in expected:
            if not target.resolve().is_relative_to(dest):
                raise ValueError('Unexpected stale compiler input path')
            target.unlink()
            counts[1] += 1
print(*counts)
'@ | python -B - $cacheHome $stageRoot $pixelLibraryStage
    if ($LASTEXITCODE -ne 0 -or $inputSync -notmatch '^(\d+) (\d+)$') { throw 'Compiler input synchronization failed.' }
    $removedInputs = [int]$Matches[2]
    $cleanArgs = @()
    if ($CleanBuild -or $priorIdentity -cne $cacheIdentity -or $removedInputs -gt 0) { $cleanArgs = @('--clean') }
    $buildKind = if ($cleanArgs.Count) { 'Full' } else { 'Incremental' }
    Write-Host "$buildKind compile; staged files changed/removed: $inputSync"
    $temporaryLog = Join-Path $temporaryRoot "build.log"
    $savedPreference = $ErrorActionPreference
    $compileClock = [Diagnostics.Stopwatch]::StartNew()
    $stageNames = @('Detecting libraries', 'Generating function prototypes', 'Compiling sketch', 'Compiling libraries', 'Compiling core', 'Linking everything together')
    $previousMake = $env:MAKE
    $lastStage = 0
    $sketchSourceError = $false # A normal sketch compilation error can preserve the library and core cache.
    Write-Host "Build [------] Starting Arduino for $nextVersion"
    try {
        $ErrorActionPreference = 'Continue'
        if ($makeForLink -and $linkWorkers -gt 1) { $env:MAKE = $makeForLink.Name } # GNU make distributes GCC link partitions.
        $buildProperties = @('--build-property', $linkProperty, '--build-property', $sizeOptimizationProperty)
        if ($bluetooth9SdkProperty) { $buildProperties += @('--build-property', $bluetooth9SdkProperty) }
        & $ArduinoCli compile --jobs 0 @cleanArgs --export-binaries=false --verbose --fqbn $fqbn --library $compilePixel --build-path $compileCache @buildProperties --output-dir $buildRoot $compileSketch 2>&1 |
            Tee-Object -FilePath $temporaryLog | ForEach-Object {
                $line = [string]$_
                if ($line -match '^(Detecting libraries|Generating function prototypes|Compiling sketch|Compiling libraries|Compiling core|Linking everything together)') {
                    $stage = [Array]::IndexOf($stageNames, $Matches[1]) + 1
                    if ($stage -gt $lastStage) {
                        $lastStage = $stage
                        $bar = ('#' * ($stage - 1)) + '>' + ('-' * ($stageNames.Count - $stage))
                        Write-Host ("Build [{0}] {1}  {2:mm\:ss}" -f $bar, $stageNames[$stage - 1], $compileClock.Elapsed)
                    }
                } elseif ($line -match '(?i)\b(warning|error|fatal error):|^Sketch uses |^Global variables use |Error during build') {
                    if ($lastStage -eq 3 -and $line -match '(?i)\.(ino|cpp|c|h|hpp):\d+(:\d+)?:\s+(fatal )?error:') { $sketchSourceError = $true } # Recognize a compiler diagnostic, not an interrupted process.
                    Write-Host $line
                }
            }
        $compileExitCode = $LASTEXITCODE
    } finally {
        $env:MAKE = $previousMake
        $ErrorActionPreference = $savedPreference
    }
    if ($compileExitCode -ne 0) {
        if (-not $lastStage -and (Test-Path -LiteralPath $temporaryLog)) { # Retain actionable hook diagnostics before temporary staging is removed.
            Get-Content -LiteralPath $temporaryLog -Tail 10 | ForEach-Object { Write-Host $_.Substring(0,[Math]::Min($_.Length,600)) } # Bound verbose pre-build commands.
        } # The normal compiler path already reports sketch diagnostics.
        if ($compileExitCode -eq 1 -and $lastStage -eq 3 -and $sketchSourceError) {
            $sketchObjects = Join-Path $compileCache 'sketch'
            if (Test-Path -LiteralPath $sketchObjects -PathType Container) {
                Get-ChildItem -LiteralPath $sketchObjects -File -Recurse | Where-Object { $_.Extension -in '.o', '.d' } | ForEach-Object { Remove-Item -LiteralPath $_.FullName -ErrorAction Stop }
                [IO.File]::WriteAllText($cacheStamp, $cacheIdentity, $utf8NoBom)
                Write-Host 'Sketch compile failed. Its objects were cleared; the next compatible build can reuse library and core work.'
            }
        }
        throw "Arduino CLI compile failed with exit code $compileExitCode. Version was not consumed."
    }
    Write-Host ("Build [######] Compiled in {0:mm\:ss}. Retaining the image." -f $compileClock.Elapsed)

    $builtBinary = Get-Item -LiteralPath (Join-Path $buildRoot "$sketchName.ino.bin") -ErrorAction SilentlyContinue
    if (-not $builtBinary) { throw "Arduino CLI succeeded but the application binary was not found." }

    $releaseFolder = Join-Path $binsRoot $nextVersion
    New-Item -ItemType Directory -Path $releaseFolder -Force | Out-Null
    $artifactBase = "Solstice_${nextVersion}_$timestamp"
    $retainedBinary = Join-Path $releaseFolder "$artifactBase.application.bin"
    $retainedLog = Join-Path $releaseFolder "$artifactBase.build.log"
    $retainedImageInfo = Join-Path $releaseFolder "$artifactBase.image-info.txt"
    $retainedManifest = Join-Path $releaseFolder "$artifactBase.manifest.json"
    $retainedElf = Join-Path $releaseFolder "$artifactBase.application.elf"
    $destinations = @($retainedBinary, $retainedLog, $retainedImageInfo, $retainedManifest)
    if ($RetainDebugElf) { $destinations += $retainedElf }
    foreach ($destination in $destinations) {
        if (Test-Path -LiteralPath $destination) {
            throw "Refusing to overwrite retained release data: $destination"
        }
    }
    $builtHash = (Get-FileHash -LiteralPath $builtBinary.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
    Copy-Item -LiteralPath $builtBinary.FullName -Destination $retainedBinary
    Copy-Item -LiteralPath $temporaryLog -Destination $retainedLog

    $pythonCommand = Get-Command python -ErrorAction SilentlyContinue
    if (-not $pythonCommand) { throw "Python is required to inspect the retained ESP32 image." }
    & $pythonCommand.Source -B -m esptool image-info $retainedBinary 2>&1 | Set-Content -LiteralPath $retainedImageInfo -Encoding utf8
    if ($LASTEXITCODE -ne 0) { throw "esptool could not inspect the retained application image." }

    $binaryHash = (Get-FileHash -LiteralPath $retainedBinary -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($RetainDebugElf) {
        $elfOutput = @(Get-ChildItem -LiteralPath $buildRoot -Filter '*.ino.elf' -File)
        if ($elfOutput.Count -ne 1) { throw 'The build did not produce one application ELF for panic decoding.' }
        $elfHash = (Get-FileHash -LiteralPath $elfOutput[0].FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        $imageText = Get-Content -LiteralPath $retainedImageInfo -Raw
        if ($imageText -notmatch "(?im)^\s*ELF file SHA256:\s*$elfHash\s*$") { throw 'The debug ELF does not match the application image.' }
        Copy-Item -LiteralPath $elfOutput[0].FullName -Destination $retainedElf
        if ((Get-FileHash -LiteralPath $retainedElf -Algorithm SHA256).Hash -ne $elfHash) { throw 'Retained debug ELF checksum mismatch.' }
    }
    $partitionHash = (Get-FileHash -LiteralPath $partitionSource -Algorithm SHA256).Hash.ToLowerInvariant()
    $builtPartition = Get-ChildItem -LiteralPath $buildRoot -Filter '*.partitions.bin' -File | Select-Object -First 1
    $buildText = Get-Content -LiteralPath $temporaryLog -Raw
    $programMatch = [regex]::Match($buildText, 'Sketch uses (?<bytes>[\d,]+) bytes')
    $globalMatch = [regex]::Match($buildText, 'Global variables use (?<bytes>[\d,]+) bytes')
    $sourceHashes = [ordered]@{}
    foreach ($relative in $sourceFiles.Keys) {
        $sourceHashes[$relative] = (Get-FileHash -LiteralPath $sourceFiles[$relative] -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    $sourceRevision = (& git -C $projectRoot rev-parse HEAD).Trim()
    if ($LASTEXITCODE -ne 0 -or $sourceRevision -notmatch '^[0-9a-fA-F]{40,64}$') {
        throw "Could not record a valid source revision in the release manifest."
    }
    $workingTree = @(& git -C $projectRoot status --short)
    if ($LASTEXITCODE -ne 0) { throw "Could not record the release working-tree state." }

    $manifest = [ordered]@{
        schema = 1
        timestamp = (Get-Date).ToString('o')
        version = $nextVersion
        binary = [System.IO.Path]::GetFullPath($retainedBinary)
        binary_sha256 = $binaryHash
        binary_bytes = (Get-Item -LiteralPath $retainedBinary).Length
        source_revision = $sourceRevision
        working_tree_state = $workingTree
        source_files_sha256 = $sourceHashes
        build_result = 'Arduino CLI build exit 0'
        compile_seconds = [Math]::Round($compileClock.Elapsed.TotalSeconds, 2)
        compile_mode = $buildKind
        program_bytes = if ($programMatch.Success) { [int64]($programMatch.Groups['bytes'].Value -replace ',', '') } else { $null }
        global_bytes = if ($globalMatch.Success) { [int64]($globalMatch.Groups['bytes'].Value -replace ',', '') } else { $null }
        application_slot_bytes = 3145728
        fqbn = $fqbn
        build_properties = @($linkProperty, $sizeOptimizationProperty, $bluetooth9SdkProperty)
        bluetooth = $bluetoothManifest
        neopixel_original_esp_sha256 = (Get-FileHash -LiteralPath (Join-Path $pixelLibrarySource 'esp.c') -Algorithm SHA256).Hash.ToLowerInvariant() # Record the installed driver source used for this build.
        neopixel_staged_esp_sha256 = (Get-FileHash -LiteralPath $pixelEspSource -Algorithm SHA256).Hash.ToLowerInvariant() # Record the exact staged compatibility correction.
        partition_table_sha256 = $partitionHash
        built_partition_binary_sha256 = if ($builtPartition) { (Get-FileHash -LiteralPath $builtPartition.FullName -Algorithm SHA256).Hash.ToLowerInvariant() } else { $null }
        installed = $false
    }
    if ($PositionMapBase) {
        $manifest['transfer_position_correction_sha256'] = $positionHash
        $manifest['transfer_position_staging'] = [ordered]@{ source = 'Flash_Logging.ino'; original = 'constexpr uint32_t positionSwap[] = {0, 0, 0, 0};'; replacement = $positionDeclaration; encoding = 'UTF-8 LF' }
    }
    if ($RetainDebugElf) { $manifest['debug_elf'] = $retainedElf; $manifest['debug_elf_sha256'] = $elfHash }
    [System.IO.File]::WriteAllText($retainedManifest, ($manifest | ConvertTo-Json -Depth 8), $utf8NoBom)

    $recorded = Get-Content -LiteralPath $retainedManifest -Raw | ConvertFrom-Json
    $verifiedHash = (Get-FileHash -LiteralPath $retainedBinary -Algorithm SHA256).Hash.ToLowerInvariant()
    $manifestProperties = @($recorded.PSObject.Properties.Name)
    $requiredManifestProperties = @(
        'schema', 'timestamp', 'version', 'binary', 'binary_sha256', 'binary_bytes',
        'source_revision', 'working_tree_state', 'source_files_sha256', 'build_result',
        'program_bytes', 'global_bytes', 'application_slot_bytes', 'fqbn',
        'build_properties', 'partition_table_sha256', 'built_partition_binary_sha256', 'installed'
    )
    $missingProperties = @($requiredManifestProperties | Where-Object { $_ -notin $manifestProperties })
    $recordedSourceHashCount = @($recorded.source_files_sha256.PSObject.Properties).Count
    $sourceHashesValid = $recordedSourceHashCount -gt 0 -and
        @($recorded.source_files_sha256.PSObject.Properties | Where-Object { [string]$_.Value -notmatch '^[0-9a-f]{64}$' }).Count -eq 0
    try { $recordedTimestamp = [DateTimeOffset]::Parse([string]$recorded.timestamp) }
    catch { $recordedTimestamp = $null }
    $retainedFilesExist = (Test-Path -LiteralPath $retainedLog -PathType Leaf) -and
        (Test-Path -LiteralPath $retainedImageInfo -PathType Leaf) -and
        (Get-Item -LiteralPath $retainedLog).Length -gt 0 -and
        (Get-Item -LiteralPath $retainedImageInfo).Length -gt 0
    if ($missingProperties.Count -gt 0 -or $recorded.schema -ne 1 -or
        $recorded.version -ne $nextVersion -or
        -not [System.IO.Path]::IsPathRooted([string]$recorded.binary) -or
        -not ([System.IO.Path]::GetFullPath([string]$recorded.binary)).Equals(
            [System.IO.Path]::GetFullPath($retainedBinary), [System.StringComparison]::OrdinalIgnoreCase) -or
        $recorded.binary_sha256 -ne $verifiedHash -or $verifiedHash -ne $builtHash -or
        [int64]$recorded.binary_bytes -ne (Get-Item -LiteralPath $retainedBinary).Length -or
        [string]$recorded.source_revision -notmatch '^[0-9a-fA-F]{40,64}$' -or
        $recorded.working_tree_state -isnot [array] -or -not $sourceHashesValid -or
        $recorded.build_result -ne 'Arduino CLI build exit 0' -or
        [int64]$recorded.application_slot_bytes -le 0 -or
        $recorded.fqbn -ne $fqbn -or
        $linkProperty -notin $recorded.build_properties -or
        [string]$recorded.partition_table_sha256 -notmatch '^[0-9a-f]{64}$' -or
        ($null -ne $recorded.built_partition_binary_sha256 -and
            [string]$recorded.built_partition_binary_sha256 -notmatch '^[0-9a-f]{64}$') -or
        $recorded.installed -isnot [bool] -or $recorded.installed -or
        $null -eq $recordedTimestamp -or
        -not $retainedFilesExist) {
        throw "Retained binary, build outputs, or complete manifest failed identity verification."
    }

    [IO.File]::WriteAllText($cacheStamp, $cacheIdentity, $utf8NoBom)
    $versionCommitted = $true
    Write-Host "BUILD RETAINED: $nextVersion"
    Write-Host "Binary: $retainedBinary"
    Write-Host "SHA-256: $verifiedHash"
    Write-Host "Manifest: $retainedManifest"
} finally {
    if (-not $versionCommitted -and $null -ne $originalFirmware) {
        [System.IO.File]::WriteAllText($firmwareEntry, $originalFirmware, $utf8NoBom)
    }
    if ($temporaryRoot -and (Test-Path -LiteralPath $temporaryRoot)) {
        Remove-Item -LiteralPath $temporaryRoot -Recurse -Force
    }
    if ($buildLock) { $buildLock.Dispose() }
}
