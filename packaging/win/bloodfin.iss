; installs for the current user only, so it needs no administrator.
[Setup]
AppId=dev.bloodfin.BloodFin
AppName=BloodFin
AppVersion={#Version}
AppPublisher=BloodFin
AppPublisherURL=https://github.com/hex248/BloodFin
DefaultDirName={autopf}\BloodFin
DefaultGroupName=BloodFin
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
SetupIconFile=..\..\dist\bloodfin.ico
UninstallDisplayIcon={app}\BloodFin.exe
OutputDir=..\..\dist
OutputBaseFilename=BloodFin-{#Version}-windows-x86_64-setup
WizardStyle=modern
CloseApplications=yes

[Files]
Source: "..\..\dist\BloodFin\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Tasks]
Name: desktopicon; Description: "Add a desktop shortcut"; Flags: unchecked

[Icons]
Name: "{autoprograms}\BloodFin"; Filename: "{app}\BloodFin.exe"
Name: "{autodesktop}\BloodFin"; Filename: "{app}\BloodFin.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\BloodFin.exe"; Description: "Open BloodFin"; Flags: nowait postinstall skipifsilent
