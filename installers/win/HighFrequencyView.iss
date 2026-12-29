; High frequency view - Inno Setup script (Windows x64)
;
; Installs:
;   - HighFrequencyView.exe: the GPU overlay lens (Ctrl+Alt+Shift+H over the
;     viewer of DustBuster+, DIAMANT, Phoenix, Resolve, Nuke, Natron or any
;     video player, display only), plus the exact code-value DPX/EXR file viewer;
;   - a single Start menu entry ("High frequency view") that starts the lens in
;     the notification area;
;   - optional sign-in autostart so Ctrl+Alt+Shift+H is always ready;
;   - optional Explorer "Open in High frequency view" right-click verb on .dpx
;     and .exr files and folders.
;
; No admin rights are required by default (per-user install); pass /ALLUSERS
; for a machine-wide install. Uninstall from Settings > Apps removes all of it.
; Viewer settings are per user (%APPDATA%\Fabiocolor\High frequency view).
;
; Build (after cmake --build build --config Release), from the repo root:
;   ISCC.exe /DMyAppVersion=1.1.1 installers\win\HighFrequencyView.iss
; Signing: pass /DSign and define a sign tool named "hfsign" in Inno Setup
; (ISCC /Shfsign="signtool.exe sign /fd sha256 /tr http://timestamp.digicert.com /td sha256 /a $f"),
; which signs the uninstaller and the setup executable; sign the .exe in
; build/ with the same signtool command before running ISCC.
; Silent installs: /VERYSILENT /SUPPRESSMSGBOXES /NORESTART, plus /ALLUSERS or /CURRENTUSER.

#define MyAppName "High frequency view"
#ifndef MyAppVersion
#define MyAppVersion "1.1.1"
#endif
#ifndef BuildDir
#define BuildDir "..\..\build"
#endif
#define MyAppId "5E0C3C55-6B1D-4C59-9F3E-7A4C1B2E9D10"
#define ExeName "HighFrequencyView.exe"
#define VerbKey "FabiocolorHighFrequencyView"

[Setup]
AppId={{{#MyAppId}}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} {#MyAppVersion}
AppPublisher=Fabiocolor
AppPublisherURL=https://github.com/fabiocolor/high-frequency-viewer
DefaultDirName={autopf}\Fabiocolor\{#MyAppName}
DisableDirPage=yes
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
PrivilegesRequiredOverridesAllowed=dialog commandline
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputBaseFilename=HighFrequencyView-Setup-{#MyAppVersion}
OutputDir={#BuildDir}\installer
Compression=lzma2
SolidCompression=yes
UninstallDisplayName={#MyAppName}
UninstallDisplayIcon={app}\{#ExeName}
ChangesAssociations=yes
CloseApplications=yes
WizardStyle=modern
VersionInfoVersion={#MyAppVersion}
VersionInfoCompany=Fabiocolor
VersionInfoDescription={#MyAppName} setup
#ifdef Sign
SignTool=hfsign
SignedUninstaller=yes
#endif

[Tasks]
Name: autostart; Description: "Start automatically when signing in (Ctrl+Alt+Shift+H over any viewer)"
Name: explorer; Description: "Add ""Open in High frequency view"" to Explorer for DPX and EXR frames and folders"

[Files]
Source: "{#BuildDir}\windows\viewer\Release\{#ExeName}"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\..\third_party\adr-engine\LICENSE"; DestDir: "{app}"; DestName: "ADR-engine-LICENSE.txt"; Flags: ignoreversion

[Icons]
Name: "{autoprograms}\{#MyAppName}"; Filename: "{app}\{#ExeName}"; AppUserModelID: "Fabiocolor.HighFrequencyView"; Comment: "High frequency view over any viewer (Ctrl+Alt+Shift+H)"

[Registry]
; Explorer verbs (HKLM for all users, HKCU for a per-user install, via HKA).
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.dpx\shell\{#VerbKey}"; ValueType: string; ValueName: ""; ValueData: "Open in High frequency view"; Flags: uninsdeletekey; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.dpx\shell\{#VerbKey}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#ExeName}"",0"; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.dpx\shell\{#VerbKey}\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.exr\shell\{#VerbKey}"; ValueType: string; ValueName: ""; ValueData: "Open in High frequency view"; Flags: uninsdeletekey; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.exr\shell\{#VerbKey}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#ExeName}"",0"; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\SystemFileAssociations\.exr\shell\{#VerbKey}\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\Directory\shell\{#VerbKey}"; ValueType: string; ValueName: ""; ValueData: "Open in High frequency view"; Flags: uninsdeletekey; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\Directory\shell\{#VerbKey}"; ValueType: string; ValueName: "Icon"; ValueData: """{app}\{#ExeName}"",0"; Tasks: explorer
Root: HKA; Subkey: "Software\Classes\Directory\shell\{#VerbKey}\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""; Tasks: explorer
; "Open with" and App Paths, so the viewer can also be started by name.
Root: HKA; Subkey: "Software\Classes\Applications\{#ExeName}"; ValueType: string; ValueName: "FriendlyAppName"; ValueData: "{#MyAppName}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".dpx"; ValueData: ""
Root: HKA; Subkey: "Software\Classes\Applications\{#ExeName}\SupportedTypes"; ValueType: string; ValueName: ".exr"; ValueData: ""
Root: HKA; Subkey: "Software\Classes\Applications\{#ExeName}\shell\open\command"; ValueType: string; ValueName: ""; ValueData: """{app}\{#ExeName}"" ""%1"""
Root: HKA; Subkey: "Software\Classes\.dpx\OpenWithList\{#ExeName}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Classes\.exr\OpenWithList\{#ExeName}"; Flags: uninsdeletekey
Root: HKA; Subkey: "Software\Microsoft\Windows\CurrentVersion\App Paths\{#ExeName}"; ValueType: string; ValueName: ""; ValueData: "{app}\{#ExeName}"; Flags: uninsdeletekey
; Optional sign-in autostart for the lens (HKLM for all users, HKCU for per-user); also clean up per-user toggle on uninstall.
Root: HKA; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: string; ValueName: "FabiocolorHighFrequencyLens"; ValueData: """{app}\{#ExeName}"" --lens"; Flags: uninsdeletevalue; Tasks: autostart
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueType: none; ValueName: "FabiocolorHighFrequencyLens"; Flags: dontcreatekey uninsdeletevalue

[Run]
Filename: "{app}\{#ExeName}"; Description: "Start High frequency view in the notification area (Ctrl+Alt+Shift+H)"; Flags: nowait postinstall skipifsilent
