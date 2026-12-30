# Build a versioned per-user Solstice installer on Windows x64.
[CmdletBinding()]
param(
    [ValidateRange(0,65535)][int]$Revision = 0,
    [string]$OutputFolder = ''
)
$ErrorActionPreference = 'Stop'
$firmware = (Resolve-Path -LiteralPath "$PSScriptRoot\..\Firmware").Path
$match = Select-String -LiteralPath "$firmware\Firmware.ino" -Pattern '^constexpr char SOLSTICE_VERSION\[\] = "v(\d+\.\d+\.\d+)"'
if (!$match) { throw 'Controller version is unavailable' }
$ReleaseVersion = $match.Matches[0].Groups[1].Value
if (!$OutputFolder) {
    $OutputFolder = Join-Path $PSScriptRoot "Releases\v$ReleaseVersion"
    if ($Revision) { $OutputFolder = Join-Path $OutputFolder "Build $Revision" }
}
$folder = [IO.Path]::GetFullPath($OutputFolder)
$installer = Join-Path $folder "Solstice Setup v$ReleaseVersion.exe"
if (Test-Path -LiteralPath $installer) { throw 'Revision already exists. Choose a new version.' }
$cache = Join-Path $env:LOCALAPPDATA 'Solstice\BuildTools\Windows'
$stage = Join-Path $env:TEMP ('Solstice-Windows-' + [guid]::NewGuid().ToString('N'))
foreach ($path in @($cache,$stage,$folder)) { [IO.Directory]::CreateDirectory($path) | Out-Null }

function Get-SolsticeTool([string]$Name, [string]$Url, [string]$Digest) {
    $target = Join-Path $cache $Name
    if (!(Test-Path -LiteralPath $target)) {
        Invoke-WebRequest -UseBasicParsing -Uri $Url -OutFile $target
    }
    if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $Digest) { throw "Unexpected build tool hash for $Name" }
    return $target
}

function Write-SolsticeIcon([string]$Destination) {
    # Draw the Solstice sunrise at each shell resolution to keep small icons sharp.
    Add-Type -AssemblyName System.Drawing
    $sizes = @(16,24,32,48,64,128,256)
    $file = [IO.BinaryWriter]::new([IO.File]::Create($Destination))
    try {
        $file.Write([uint16]0)
        $file.Write([uint16]1)
        $file.Write([uint16]$sizes.Count)
        $position = 6 + 16 * $sizes.Count
        foreach ($size in $sizes) {
            $bmp = [Drawing.Bitmap]::new($size,$size)
            $graphics = [Drawing.Graphics]::FromImage($bmp)
            $stream = [IO.MemoryStream]::new()
            $path = [Drawing.Drawing2D.GraphicsPath]::new()
            $brush = [Drawing.Drawing2D.LinearGradientBrush]::new([Drawing.Point]::new(0,0),[Drawing.Point]::new(0,256),[Drawing.Color]::FromArgb(35,66,70),[Drawing.Color]::FromArgb(8,15,21))
            $mint = [Drawing.SolidBrush]::new([Drawing.Color]::FromArgb(103,247,199))
            $pen = [Drawing.Pen]::new($mint,12)
            try {
                $graphics.SmoothingMode = 'AntiAlias'
                $graphics.ScaleTransform($size/256,$size/256)
                $path.AddArc(4,4,112,112,180,90)
                $path.AddArc(140,4,112,112,270,90)
                $path.AddArc(140,140,112,112,0,90)
                $path.AddArc(4,140,112,112,90,90)
                $path.CloseFigure()
                $graphics.FillPath($brush,$path)
                $pen.StartCap = $pen.EndCap = 'Round'
                foreach ($angle in @(0,30,60,90,120,150,180)) {
                    $rad = $angle * [Math]::PI / 180
                    $x = [Math]::Cos($rad)
                    $y = [Math]::Sin($rad)
                    $graphics.DrawLine($pen,[single](128+67*$x),[single](140-67*$y),[single](128+88*$x),[single](140-88*$y))
                }
                $graphics.FillPie($mint,79,91,98,98,180,180)
                $graphics.DrawLine($pen,53,165,203,165)
                $graphics.DrawLine($pen,91,191,165,191)
                $bmp.Save($stream,[Drawing.Imaging.ImageFormat]::Png)
                $file.Write([byte]($size%256))
                $file.Write([byte]($size%256))
                $file.Write([uint16]0)
                $file.Write([uint16]1)
                $file.Write([uint16]32)
                $file.Write([int]$stream.Length)
                $file.Write([int]$position)
                $index = $file.BaseStream.Position
                $file.BaseStream.Position = $position
                $file.Write($stream.ToArray())
                $position += $stream.Length
                $file.BaseStream.Position = $index
            } finally {
                foreach ($item in @($pen,$mint,$brush,$path,$stream,$graphics,$bmp)) { $item.Dispose() }
            }
        }
    } finally { $file.Dispose() }
}
try {
    $setup = Get-SolsticeTool 'innosetup-6.7.4.exe' 'https://github.com/jrsoftware/issrc/releases/download/is-6_7_4/innosetup-6.7.4.exe' 'A549929319F9120716677C685535CA4671E4B937B5FDC87E2585F32D8EB30E8C'
    $iscc = Join-Path $cache 'Inno\ISCC.exe'
    if (!(Test-Path -LiteralPath $iscc)) {
        $process = Start-Process -FilePath $setup -WindowStyle Hidden -ArgumentList @('/PORTABLE=1','/CURRENTUSER','/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART',('/DIR="' + $cache + '\Inno"')) -Wait -PassThru
        if ($process.ExitCode) { throw 'Installer compiler setup failed' }
    }
    # Keep the Windows interface in the executable and verify the source against the paired release.
    & python -B "$PSScriptRoot\build_guide.py" "$stage\GuideResource.html"
    if ($LASTEXITCODE -ne 0) { throw 'The offline Windows guide could not be prepared' }
    $bundle = Join-Path $firmware 'Dashboard\Dashboard.html'
    $expected = (Get-Content -Raw -LiteralPath "$firmware\Dashboard\Dashboard.sha256").Trim()
    if ((Get-FileHash -LiteralPath $bundle).Hash -ne $expected) { throw 'The local interface does not match its release digest' }
    $sdk = Get-SolsticeTool 'webview-1.0.2903.40.zip' 'https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.2903.40/microsoft.web.webview2.1.0.2903.40.nupkg' 'EF128016DD1E51C59178C827ED5B8AA3322C57AFA8675D930F8109505542AD74'
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $archive = [IO.Compression.ZipFile]::OpenRead($sdk)
    try {
        foreach ($entry in @('lib/net462/Microsoft.Web.WebView2.Core.dll','lib/net462/Microsoft.Web.WebView2.WinForms.dll','runtimes/win-x64/native/WebView2Loader.dll','LICENSE.txt')) {
            [IO.Compression.ZipFileExtensions]::ExtractToFile($archive.GetEntry($entry),(Join-Path $stage ([IO.Path]::GetFileName($entry))))
        }
    } finally { $archive.Dispose() }
    # Render the fallback view artwork offline.
$assets = @'
import re, sys
from pathlib import Path
from playwright.sync_api import sync_playwright
source,output=map(Path,sys.argv[1:])
css=(source/'Dashboard Source'/'obsidian.css').read_text('utf-8-sig')
# Embed the dashboard's current photograph and translucent lighting as one native layer.
sky=re.search(r'--hero-art:(url\("[^"]+"\))',css)[1]
rays=re.search(r'\.view::after\{([^}]+)\}',css)[1]
scene=re.search(r'\.view \.page-heading:before\{([^}]+)\}',css)[1]
with sync_playwright() as driver:
    browser=driver.chromium.launch(channel='msedge',headless=True)
    page=browser.new_page(viewport={'width':1440,'height':820})
    page.route("http**",lambda route:route.abort())
    page.goto((source/'Dashboard.html').as_uri())
    page.wait_for_selector('#busboard .icon-glyph')
    icons=page.evaluate("""()=>{ // Select the actual product glyphs, independent of the preview device names.
      const take=s=>Array.from(document.querySelectorAll(s),icon=>{ // Inline the SVG presentation before removing its stylesheet.
        const clone=icon.cloneNode(true); // Keep the source unchanged.
        [icon,...icon.querySelectorAll('*')].forEach((part,i)=>{ // Preserve custom line ends and filled elements.
          const dest=i?clone.querySelectorAll('*')[i-1]:clone,style=getComputedStyle(part); // Match each child by document order.
          for(const key of ['stroke','fill','stroke-width','stroke-linejoin','stroke-linecap'])dest.style.setProperty(key,style.getPropertyValue(key)); // Retain original dimensions.
        }); // Finish one standalone symbol.
        clone.style.width=clone.style.height='64px';return clone.outerHTML; // Supply high DPI raster inputs.
      }); // Build ordered strips for the desktop renderer.
      const bus=take('#busboard .icon-glyph'); // Preview provides one example for every current symbol.
      if(bus.length!==13)throw Error('Check the updated power flow icon list'); // Reject mismatched symbol assignments.
      return [...take('.logo svg'),...take('#nav svg'),bus[0],...bus.slice(3)]; // Collapse the three identical solar icons.
    }""")
    if len(icons)!=18:raise ValueError('Solstice icon inventory changed')
    # Reuse the frozen web symbols without relying on a particular installation's hardware.
    overview=(source/'Dashboard Source'/'overview.js').read_text('utf-8-sig')
    glyph=overview[overview.index('function glyph(kind){'):].split('\n}',1)[0]+'\n}'
    icons.extend(page.evaluate("()=>{"+glyph+";return ['temperature','loads','inverter','transfer','generator','battery'].map(k=>glyph(k));}"))

    # Draw at the shared desktop heading size, using the sun in the 295-pixel source image.
    page.set_viewport_size({'width':1600,'height':1000})
    page.set_content('<style>body{margin:0;background:transparent}svg{display:block;width:64px;height:64px;fill:none;stroke:#78ffdc;stroke-width:1.5;stroke-linecap:round;stroke-linejoin:round}.strip{display:flex;height:64px}'
        '.view{position:relative;isolation:isolate;height:1450px;--scene-width:208px;--sun-x:calc(100% - 117.75px);--sun-y:33.9px;--hero-art:'+sky+'}'
        '.page-heading{position:relative;isolation:isolate;height:96px}.page-heading:before{'+scene+'}.view::after{'+rays+'}</style>'
        '<div class="strip">'+''.join(icons)+'</div><div class="view"><div class="page-heading"></div></div>')
    page.screenshot(path=output.as_posix(),full_page=True,omit_background=True)
    browser.close()
'@
$assets | python -B - "$firmware\Dashboard" "$stage\Artwork.png"
if($LASTEXITCODE){throw 'Solstice artwork could not be prepared'}
    Write-SolsticeIcon "$stage\Solstice.ico"
    @"
using System.Reflection;
[assembly:AssemblyTitle("Solstice")]
[assembly:AssemblyProduct("Solstice for Windows")]
[assembly:AssemblyCompany("Solstice")]
[assembly:AssemblyVersion("$ReleaseVersion.$Revision")]
[assembly:AssemblyFileVersion("$ReleaseVersion.$Revision")]
[assembly:AssemblyInformationalVersion("$ReleaseVersion")]
"@ | Set-Content -LiteralPath "$stage\Version.cs" -Encoding UTF8
    @'
<assembly manifestVersion="1.0" xmlns="urn:schemas-microsoft-com:asm.v1">
  <trustInfo xmlns="urn:schemas-microsoft-com:asm.v3"><security><requestedPrivileges>
  <requestedExecutionLevel level="asInvoker" uiAccess="false"/>
  </requestedPrivileges></security></trustInfo>
  <application xmlns="urn:schemas-microsoft-com:asm.v3"><windowsSettings>
    <dpiAware xmlns="http://schemas.microsoft.com/SMI/2005/WindowsSettings">true/pm</dpiAware>
    <dpiAwareness xmlns="http://schemas.microsoft.com/SMI/2016/WindowsSettings">PerMonitorV2</dpiAwareness>
  </windowsSettings></application>
</assembly>
'@ | Set-Content -LiteralPath "$stage\app.manifest" -Encoding UTF8
    Write-Output "Compiling Solstice for Windows v$ReleaseVersion"
    & "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /codepage:65001 /target:winexe /platform:x64 /optimize+ "/resource:$stage\GuideResource.html,Solstice.Guide" "/resource:$bundle,Solstice.Interface" "/r:$stage\Microsoft.Web.WebView2.Core.dll" "/r:$stage\Microsoft.Web.WebView2.WinForms.dll" "/resource:$stage\Artwork.png,Artwork.png" "/win32icon:$stage\Solstice.ico" "/win32manifest:$stage\app.manifest" "/out:$stage\Solstice.exe" /r:System.Drawing.dll /r:System.Windows.Forms.dll /r:System.Web.Extensions.dll /r:System.Net.Http.dll "$PSScriptRoot\WindowsWorkspace.cs" "$PSScriptRoot\Solstice.cs" "$PSScriptRoot\Equipment.cs" "$stage\Version.cs"
    if ($LASTEXITCODE) { throw 'C# compilation failed' }
    & $iscc /Qp "/DReleaseVersion=$ReleaseVersion" "/DRevision=$Revision" "/DPackageRoot=$stage" "/DOutputFolder=$stage" "$PSScriptRoot\Setup.iss"
    if ($LASTEXITCODE) { throw 'Installer compilation failed' }
    [IO.File]::Copy("$stage\Solstice Setup v$ReleaseVersion.exe",$installer,$false)
    # Package only the installer payload, without a user profile or build intermediates.
    $portable = Join-Path $folder "Solstice-Windows-x64-$ReleaseVersion.$Revision.zip"
    $zip = [IO.Compression.ZipFile]::Open($portable, [IO.Compression.ZipArchiveMode]::Create)
    try {
        foreach ($leaf in 'Solstice.exe','Solstice.ico','Microsoft.Web.WebView2.Core.dll','Microsoft.Web.WebView2.WinForms.dll','WebView2Loader.dll','LICENSE.txt') {
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip,(Join-Path $stage $leaf),$leaf)
        }
    } finally { $zip.Dispose() }
    $hashes = [ordered]@{}
    foreach ($file in @($installer,$portable,$bundle,"$PSScriptRoot\guide.html","$PSScriptRoot\guide.css","$PSScriptRoot\guide.js","$PSScriptRoot\build_guide.py","$firmware\Documents\USER_GUIDE.md","$stage\GuideResource.html","$PSScriptRoot\WindowsWorkspace.cs","$PSScriptRoot\Verify-Controls.ps1","$stage\Microsoft.Web.WebView2.Core.dll","$stage\Microsoft.Web.WebView2.WinForms.dll","$stage\WebView2Loader.dll","$stage\Solstice.exe","$stage\Artwork.png","$PSScriptRoot\Equipment.cs","$PSScriptRoot\Solstice.cs","$PSScriptRoot\Setup.iss",$PSCommandPath)) {
        $hashes[[IO.Path]::GetFileName($file)] = (Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash.ToLowerInvariant()
    }
    [ordered]@{revision=$ReleaseVersion; build=$Revision; platform='windows-x64'; created=[DateTime]::UtcNow.ToString('o');innoSetup='6.7.4';sha256=$hashes} | ConvertTo-Json | Set-Content -LiteralPath "$folder\Release.json" -Encoding UTF8
    Write-Output "Retained $installer"
} finally {
    $root = [IO.Path]::GetFullPath($env:TEMP).TrimEnd('\')
    if ((Split-Path -Parent $stage) -eq $root -and (Split-Path -Leaf $stage) -match '^Solstice-Windows-[0-9a-f]{32}$') {
        Get-ChildItem -LiteralPath $stage -File | ForEach-Object { Remove-Item -LiteralPath $_.FullName -Force }
        [IO.Directory]::Delete($stage,$false)
    }
}
