; Inno Setup script for the Windows VST3 installer.
; iscc /DAppVersion=1.4.1 /DSourceDir=<folder containing "ChimiChop.vst3"> FlayrChop.iss

#ifndef AppVersion
  #define AppVersion "0.0.0"
#endif
#ifndef SourceDir
  #define SourceDir "..\..\build\FlayrChop_artefacts\Release\VST3"
#endif

[Setup]
AppId={{1F97BE8F-2E2A-4DE8-8609-796383EF1612}
AppName=Chimi Chop
AppVersion={#AppVersion}
AppPublisher=Chimthuwu
AppPublisherURL=https://chimi-chop.pages.dev
AppSupportURL=https://github.com/Chimthuwu/ChimChops/issues
DefaultDirName={commoncf64}\VST3
DisableDirPage=yes
DisableProgramGroupPage=yes
LicenseFile=..\..\LICENSE
OutputDir=..\..\dist
OutputBaseFilename=ChimiChop-{#AppVersion}-Windows-Setup
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Chimi Chop (VST3)

[Files]
Source: "{#SourceDir}\ChimiChop.vst3\*"; DestDir: "{commoncf64}\VST3\ChimiChop.vst3"; Flags: recursesubdirs createallsubdirs ignoreversion

[UninstallDelete]
Type: filesandordirs; Name: "{commoncf64}\VST3\ChimiChop.vst3"

[Messages]
FinishedLabel=Chimi Chop is installed in Common Files\VST3. Restart your DAW or rescan plug-ins to use it.
