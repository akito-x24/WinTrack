#define MyAppName "WinTrack"
#define MyAppVersion "3.0.0"
#define MyAppPublisher "WinTrack"
#define MyAppExeName "WinTrack.exe"

[Setup]
AppId={{A2D5B8C1-7E34-4F91-A6D2-93C8B5E71042}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppPublisher={#MyAppPublisher}
DefaultDirName={autopf}\WinTrack
DefaultGroupName=WinTrack
UninstallDisplayIcon={app}\WinTrack.exe
OutputDir=..\release
OutputBaseFilename=WinTrack-Setup
SetupIconFile=..\native\assets\icon.ico
ArchitecturesAllowed=x64
ArchitecturesInstallIn64BitMode=x64
PrivilegesRequired=admin
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
DisableProgramGroupPage=yes
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "Create a Desktop shortcut"; GroupDescription: "Additional shortcuts:"; Flags: unchecked

[Files]
Source: "..\native\build\Release\WinTrack.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\native\build\Release\sqlite3.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\native\build\Release\WebView2Loader.dll"; DestDir: "{app}"; Flags: ignoreversion

Source: "..\native\build\Release\dist\*"; DestDir: "{app}\dist"; Flags: ignoreversion recursesubdirs createallsubdirs

Source: "prerequisites\vc_redist.x64.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall
Source: "prerequisites\MicrosoftEdgeWebView2Setup.exe"; DestDir: "{tmp}"; Flags: deleteafterinstall

[Icons]
Name: "{group}\WinTrack"; Filename: "{app}\WinTrack.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\WinTrack"; Filename: "{app}\WinTrack.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{tmp}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "Installing Microsoft Visual C++ Runtime..."; Flags: runhidden waituntilterminated; Check: not IsVCRedistInstalled
Filename: "{tmp}\MicrosoftEdgeWebView2Setup.exe"; Parameters: "/silent /install"; StatusMsg: "Checking Microsoft Edge WebView2 Runtime..."; Flags: runhidden waituntilterminated
Filename: "{app}\WinTrack.exe"; Description: "Launch WinTrack"; WorkingDir: "{app}"; Flags: postinstall nowait skipifsilent

[Code]
function IsVCRedistInstalled: Boolean;
var
  Installed: Cardinal;
begin
  Result :=
    RegQueryDWordValue(
      HKLM,
      'SOFTWARE\Microsoft\VisualStudio\14.0\VC\Runtimes\x64',
      'Installed',
      Installed
    ) and (Installed = 1);
end;
