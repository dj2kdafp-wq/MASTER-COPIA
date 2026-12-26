[Setup]
AppName=Master Copia
AppVersion=4.0
AppPublisher=DJ 2K
DefaultDirName={commoncf64}\VST3
DisableDirPage=yes
DisableProgramGroupPage=yes
OutputBaseFilename=Instalar-Master-Copia
Compression=lzma
SolidCompression=yes
PrivilegesRequired=admin
WizardStyle=modern

[Files]
Source: "build\MasterCopia_artefacts\Release\VST3\Master Copia.vst3\*"; DestDir: "{app}\Master Copia.vst3"; Flags: recursesubdirs createallsubdirs ignoreversion

[Messages]
WelcomeLabel2=Este assistente instala o plugin Master Copia na pasta VST3 do Windows.%n%nDepois de instalar, abra o Ableton e faca Rescan em Settings, Plug-Ins.
FinishedLabel=O Master Copia foi instalado.%n%nAbra o Ableton, Settings, Plug-Ins, Rescan, e procure em Plug-Ins, VST3, DJ 2K.
