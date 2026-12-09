; Instalador do Relogio BT (Inno Setup 6). Compilado pelo GitHub Actions: iscc /DVERSAO=x.y.z relogio-bt.iss
#ifndef VERSAO
  #define VERSAO "1.0.0"
#endif

[Setup]
AppId={{7E1A0000-5E2D-4B8A-9C3F-0A1B2C3D4E5F}
AppName=Relógio BT
AppVersion={#VERSAO}
AppPublisher=Gabriel Paulo da Silva
DefaultDirName={localappdata}\Programs\Relogio-BT
DefaultGroupName=Relógio BT
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
OutputDir=..\..\dist
OutputBaseFilename=Relogio-BT-Instalador-{#VERSAO}
SetupIconFile=..\recursos\icone.ico
UninstallDisplayIcon={app}\Relogio-BT.exe
Compression=lzma2
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "pt"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Files]
Source: "..\..\dist\Relogio-BT\*"; DestDir: "{app}"; Flags: recursesubdirs ignoreversion

[Icons]
Name: "{autoprograms}\Relógio BT"; Filename: "{app}\Relogio-BT.exe"
Name: "{autodesktop}\Relógio BT"; Filename: "{app}\Relogio-BT.exe"; Tasks: atalho

[Tasks]
Name: "atalho"; Description: "Criar atalho na área de trabalho"; Flags: unchecked

[Run]
Filename: "{app}\Relogio-BT.exe"; Description: "Abrir o Relógio BT agora"; Flags: nowait postinstall skipifsilent

[UninstallRun]
Filename: "taskkill"; Parameters: "/IM Relogio-BT.exe /F"; Flags: runhidden; RunOnceId: "fechar"

[Registry]
Root: HKCU; Subkey: "Software\Microsoft\Windows\CurrentVersion\Run"; ValueName: "Relogio-BT"; Flags: uninsdeletevalue dontcreatekey
