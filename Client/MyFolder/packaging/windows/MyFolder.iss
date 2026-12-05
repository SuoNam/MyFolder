#ifndef SourceDir
  #error SourceDir is required
#endif
#ifndef OutputDir
  #error OutputDir is required
#endif
#ifndef AppVersion
  #error AppVersion is required
#endif
#define ShellClsid "{{43E352B9-94A1-4D43-A11F-A57291563570}"
[Setup]
AppId={{B36DF7B3-477B-4A2D-8B6D-F35CF7EF8944}
AppName=MyFolder
AppVersion={#AppVersion}
AppPublisher=MyFolder
DefaultDirName={autopf}\MyFolder
DefaultGroupName=MyFolder
DisableProgramGroupPage=yes
PrivilegesRequired=admin
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
OutputDir={#OutputDir}
OutputBaseFilename=MyFolder-v{#AppVersion}-Windows-x64-Setup
SetupIconFile={#SourcePath}\..\..\Icons\app.ico
UninstallDisplayIcon={app}\appMyFolder.exe
Compression=lzma2
SolidCompression=yes
CloseApplications=yes
RestartApplications=yes
VersionInfoVersion={#AppVersion}.0
VersionInfoProductVersion={#AppVersion}

[Tasks]
Name: "desktopicon"; Description: "创建桌面快捷方式"; Flags: unchecked

[Files]
Source: "{#SourceDir}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{group}\MyFolder"; Filename: "{app}\appMyFolder.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\MyFolder"; Filename: "{app}\appMyFolder.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Classes\myfolder"; ValueType: string; ValueData: "URL:MyFolder OAuth Callback"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\myfolder"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\myfolder\shell\open\command"; ValueType: string; ValueData: """{app}\appMyFolder.exe"" ""%1"""
Root: HKCU; Subkey: "Software\MyFolder"; ValueType: string; ValueName: "InstallPath"; ValueData: "{app}"; Flags: uninsdeletevalue
Root: HKCU; Subkey: "Software\Classes\CLSID\{#ShellClsid}\InprocServer32"; ValueType: string; ValueData: "{app}\MyFolderShellExtension.dll"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\CLSID\{#ShellClsid}\InprocServer32"; ValueType: string; ValueName: "ThreadingModel"; ValueData: "Apartment"
Root: HKCU; Subkey: "Software\Classes\*\shell\MyFolder.Desktop"; ValueType: string; ValueName: "MUIVerb"; ValueData: "MyFolder"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\*\shell\MyFolder.Desktop"; ValueType: string; ValueName: "Icon"; ValueData: "{app}\appMyFolder.exe"
Root: HKCU; Subkey: "Software\Classes\*\shell\MyFolder.Desktop"; ValueType: string; ValueName: "ExplorerCommandHandler"; ValueData: "{#ShellClsid}"
Root: HKCU; Subkey: "Software\Classes\*\shell\MyFolder.Desktop"; ValueType: string; ValueName: "MultiSelectModel"; ValueData: "Player"

[Run]
#if FileExists(SourceDir + "\vc_redist.x64.exe")
Filename: "{app}\vc_redist.x64.exe"; Parameters: "/install /quiet /norestart"; StatusMsg: "正在安装 Microsoft Visual C++ 运行库…"; Flags: waituntilterminated
#endif
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""MyFolder LAN Receiver"""; Flags: runhidden waituntilterminated
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""MyFolder LAN Receiver"" dir=in action=allow program=""{app}\appMyFolder.exe"" enable=yes profile=private,public protocol=TCP localport=45897 remoteip=LocalSubnet"; Flags: runhidden waituntilterminated
Filename: "{app}\appMyFolder.exe"; WorkingDir: "{app}"; Description: "启动 MyFolder"; Flags: nowait postinstall skipifsilent runasoriginaluser
Filename: "{app}\appMyFolder.exe"; WorkingDir: "{app}"; Flags: nowait runasoriginaluser; Check: WizardSilent

[UninstallRun]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""MyFolder LAN Receiver"""; Flags: runhidden waituntilterminated
