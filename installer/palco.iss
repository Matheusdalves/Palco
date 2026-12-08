; Instalador do Palco para Windows (Inno Setup 6).
; Compilar (exemplo):
;   ISCC.exe /DAppVersion=38.0.0 /DSourceDir=..\build-dist\Release /DModelDir=C:\caminho\modelos /DOutDir=..\dist installer\palco.iss
; SourceDir: pasta com palco_tester.exe. ModelDir (opcional): pasta com ggml-base-q5_1.bin (modelo de voz do whisper).
; Só o programa: nenhuma música, VS, setlist ou config do usuário entra aqui.

#ifndef AppVersion
  #define AppVersion "38.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\build-dist\Release"
#endif
#ifndef OutDir
  #define OutDir "..\dist"
#endif

[Setup]
AppId={{6B0F3C1E-7A52-4C1D-9E7B-5A1D0C2B9F38}
AppName=Palco
AppVersion={#AppVersion}
AppVerName=Palco {#AppVersion}
AppPublisher=Palco
VersionInfoVersion={#AppVersion}
DefaultDirName={autopf}\Palco
DefaultGroupName=Palco
DisableProgramGroupPage=yes
UninstallDisplayIcon={app}\palco_tester.exe
UninstallDisplayName=Palco
SetupIconFile=..\tools\tester\res\palco.ico
OutputDir={#OutDir}
OutputBaseFilename=Palco-Setup-{#AppVersion}
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
; Program Files (com UAC); dá para instalar só para o usuário pela linha de comando (/CURRENTUSER) ou no diálogo.
PrivilegesRequired=admin
PrivilegesRequiredOverridesAllowed=commandline dialog
CloseApplications=yes

[Languages]
Name: "pt"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"

[Tasks]
Name: "desktopicon"; Description: "Criar atalho na Área de Trabalho"; GroupDescription: "Atalhos:"; Flags: unchecked

[Files]
Source: "{#SourceDir}\palco_tester.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "palco-instalado.txt"; DestDir: "{app}"; Flags: ignoreversion
#ifdef ModelDir
Source: "{#ModelDir}\ggml-base-q5_1.bin"; DestDir: "{app}\modelos"; Flags: ignoreversion
#endif

[Icons]
Name: "{group}\Palco"; Filename: "{app}\palco_tester.exe"; WorkingDir: "{app}"
Name: "{autodesktop}\Palco"; Filename: "{app}\palco_tester.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Run]
Filename: "{app}\palco_tester.exe"; Description: "Abrir o Palco"; Flags: nowait postinstall skipifsilent
