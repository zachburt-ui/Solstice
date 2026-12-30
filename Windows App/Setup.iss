; Solstice for Windows per-user installer.
; Build with: ISCC /DReleaseVersion=1.0.0 /DPackageRoot="staged" /DOutputFolder="Output" Setup.iss

#ifndef Revision
  #define Revision "0"
#endif
#ifndef PackageRoot
  #error PackageRoot is required
#endif
#ifndef OutputFolder
  #define OutputFolder "Output"
#endif

[Setup]
; Stable identity lets later revisions upgrade this installation in place.
AppId={{D4B4D0B8-7A3A-4C0E-A6E0-5D78D4F4B0C2}
AppName=Solstice
AppVersion={#ReleaseVersion}.{#Revision}
AppVerName=Solstice {#ReleaseVersion}
AppPublisher=Solstice
UsePreviousAppDir=no
DefaultDirName={code:SolsticeFolder}
DefaultGroupName=Solstice
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
Uninstallable=yes
CreateUninstallRegKey=yes
OutputDir={#OutputFolder}
OutputBaseFilename=Solstice Setup v{#ReleaseVersion}
SetupIconFile={#PackageRoot}\Solstice.ico
UninstallDisplayIcon={app}\Solstice.ico
Compression=lzma2/ultra64
SolidCompression=yes
WizardStyle=modern
DisableWelcomePage=no
DisableDirPage=no
DisableReadyPage=no
VersionInfoVersion={#ReleaseVersion}.{#Revision}
VersionInfoTextVersion={#ReleaseVersion}
VersionInfoProductName=Solstice
VersionInfoProductVersion={#ReleaseVersion}
VersionInfoDescription=Solstice for Windows
VersionInfoCopyright=Solstice
ChangesAssociations=no
; The profile under LocalAppData\Solstice Windows is deliberately not part of this install.

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"; Flags: unchecked

[Files]
Source: "{#PackageRoot}\Solstice.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#PackageRoot}\Solstice.ico"; DestDir: "{app}"; Flags: ignoreversion

Source: "{#PackageRoot}\Microsoft.Web.WebView2.Core.dll"; DestDir: "{app}"; Flags: replacesameversion
Source: "{#PackageRoot}\Microsoft.Web.WebView2.WinForms.dll"; DestDir: "{app}"; Flags: replacesameversion
Source: "{#PackageRoot}\WebView2Loader.dll"; DestDir: "{app}"; Flags: replacesameversion
Source: "{#PackageRoot}\LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\Solstice"; Filename: "{app}\Solstice.exe"; WorkingDir: "{app}"; IconFilename: "{app}\Solstice.ico"; Comment: "Open Solstice"
Name: "{autodesktop}\Solstice"; Filename: "{app}\Solstice.exe"; WorkingDir: "{app}"; IconFilename: "{app}\Solstice.ico"; Tasks: desktopicon; Comment: "Open Solstice"

[Run]
; Launch only after an interactive install; silent checks never open the app or a browser.
Filename: "{app}\Solstice.exe"; Description: "Launch Solstice"; Flags: nowait postinstall skipifsilent

[Code]
function SolsticeFolder(Param: String): String;
var
  Prior: String;
begin
  Result := ExpandConstant('{localappdata}\Programs\Solstice');
  // Respect custom locations without carrying an installer test directory into a real upgrade.
  if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{D4B4D0B8-7A3A-4C0E-A6E0-5D78D4F4B0C2}_is1', 'InstallLocation', Prior) then
    if (Prior <> '') and (Pos('solstice-install-check-', Lowercase(Prior)) = 0) then
      Result := RemoveBackslashUnlessRoot(Prior);
end;

function PrepareToInstall(var NeedsRestart: Boolean): String;
var
  Installed, Candidate: Int64;
  Previous: String;
begin
  Result := '';
  // Use the registered product, even if a different target folder was chosen.
  if RegQueryStringValue(HKCU, 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{D4B4D0B8-7A3A-4C0E-A6E0-5D78D4F4B0C2}_is1', 'DisplayVersion', Previous) then
    if StrToVersion(Previous, Installed) and StrToVersion('{#ReleaseVersion}.{#Revision}', Candidate) then
      if ComparePackedVersion(Installed, Candidate) > 0 then
        Result := 'A newer Solstice version is already installed.';
end;
