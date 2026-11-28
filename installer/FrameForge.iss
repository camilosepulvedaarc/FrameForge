; FrameForge installer (Inno Setup 6). Build: installer\build-installer.ps1 -> installer\Output\FrameForge-Setup.exe
; Installs for the current user only (no admin prompt) into %LOCALAPPDATA%\Programs\FrameForge, adds Start menu and
; desktop shortcuts, and registers an uninstaller in Settings > Apps > Installed apps (Add or remove programs).

#define AppVersion "1.1.0"
#define Build "..\build\Release"

[Setup]
AppId={{6F1C2A4E-8B57-4C1D-9E0A-F0F6E1B7C3D2}
AppName=FrameForge
AppVersion={#AppVersion}
AppPublisher=Camilo
VersionInfoVersion={#AppVersion}
DefaultDirName={localappdata}\Programs\FrameForge
DefaultGroupName=FrameForge
DisableProgramGroupPage=yes
; Always its own folder: the uninstaller removes that whole folder, so it must never be one the user picked.
DisableDirPage=yes
UsePreviousAppDir=no
; Setup and Uninstall wait for FrameForge to close (gui_main.cpp creates this mutex).
AppMutex=FrameForgeAppMutex
PrivilegesRequired=lowest
OutputDir=Output
OutputBaseFilename=FrameForge-Setup
SetupIconFile=frameforge.ico
UninstallDisplayIcon={app}\FrameForge.exe
UninstallDisplayName=FrameForge
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Close a running FrameForge before replacing it.
CloseApplications=yes
RestartApplications=no

[Tasks]
Name: "desktopicon"; Description: "Create a desktop shortcut"; GroupDescription: "Shortcuts:"

[Files]
Source: "{#Build}\FrameForge.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "{#Build}\ui\*"; DestDir: "{app}\ui"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#Build}\shaders\*"; DestDir: "{app}\shaders"; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "..\LICENSE"; DestDir: "{app}"; DestName: "LICENSE.txt"; Flags: ignoreversion
Source: "..\THIRD-PARTY-NOTICES.txt"; DestDir: "{app}"; Flags: ignoreversion

[Icons]
Name: "{group}\FrameForge"; Filename: "{app}\FrameForge.exe"
Name: "{userdesktop}\FrameForge"; Filename: "{app}\FrameForge.exe"; Tasks: desktopicon

[Run]
Filename: "{app}\FrameForge.exe"; Description: "Start FrameForge"; Flags: nowait postinstall skipifsilent

[UninstallDelete]
; Files FrameForge makes while running (logs, snapshots, settings, WebView2 cache). {app} is always FrameForge's
; own folder (DisableDirPage), so removing it can't touch anything else.
Type: filesandordirs; Name: "{app}"
