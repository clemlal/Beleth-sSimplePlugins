; SPDX-License-Identifier: MIT
; The Windows installer, for Inno Setup 6. Called by package.sh, which gives it Version and Stage, the folder to pack.

[Setup]
; Never change this: it is how a new version finds the one it replaces.
AppId={{21B47BB6-2E24-4E54-88C6-E77CDE4C3819}
AppName=Beleth's Simple Plugins
AppVersion={#Version}
AppPublisher=Beleth's Simple Plugins
VersionInfoVersion={#Version}
DefaultDirName={autopf}\Beleth Simple Plugins
DisableDirPage=yes
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
; The plug-in folders that every DAW looks in belong to the whole computer.
PrivilegesRequired=admin
Compression=lzma2
SolidCompression=yes
WizardStyle=modern
InfoBeforeFile={#Stage}\LICENCES.txt

[Types]
Name: "full"; Description: "Both formats"
Name: "custom"; Description: "Choose"; Flags: iscustom

[Components]
Name: "clap"; Description: "CLAP, for REAPER, Bitwig, FL Studio and others"; Types: full
Name: "vst3"; Description: "VST3, for Cubase, Ableton Live, Studio One and most others"; Types: full

[Files]
Source: "{#Stage}\CLAP\*"; DestDir: "{commoncf64}\CLAP"; Components: clap; Flags: ignoreversion recursesubdirs
Source: "{#Stage}\VST3\*"; DestDir: "{commoncf64}\VST3"; Components: vst3; Flags: ignoreversion recursesubdirs
Source: "{#Stage}\LICENCES.txt"; DestDir: "{app}"; Flags: ignoreversion
