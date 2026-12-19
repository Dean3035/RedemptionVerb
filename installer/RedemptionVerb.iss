; ==============================================================================
; RedemptionVerb (救赎混响) — Windows x64 VST3 Installer Script (Inno Setup 6)
; ==============================================================================
; Build via: powershell -ExecutionPolicy Bypass -File tools\build_installer.ps1
; (Requires UTF-8 with BOM encoding so Inno Setup 6 renders Simplified Chinese cleanly)

#ifndef MyAppVersion
  #define MyAppVersion "1.0.0"
#endif

#ifndef MyVst3SourceDir
  #define MyVst3SourceDir "..\build\RedemptionVerb_artefacts\Release\VST3\RedemptionVerb.vst3"
#endif

#ifndef MyOutputDir
  #define MyOutputDir "..\dist"
#endif

#define MyAppName      "RedemptionVerb（救赎混响）"
#define MyAppShortName "RedemptionVerb"
#define MyAppPublisher "RedemptionAudio"
#define MyAppId        "{{8F7B2E41-3C9D-4A6A-9E12-7D4C5B8A1F01}"

[Setup]
AppId={#MyAppId}
AppName={#MyAppName}
AppVersion={#MyAppVersion}
AppVerName={#MyAppName} v{#MyAppVersion}
AppPublisher={#MyAppPublisher}
VersionInfoVersion={#MyAppVersion}.0
VersionInfoProductName=RedemptionVerb VST3
VersionInfoCompany={#MyAppPublisher}
VersionInfoDescription=RedemptionVerb（救赎混响）Windows x64 VST3 混响插件安装程序

; Native Windows 64-bit VST3 installation
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin

; Standard VST3 directory (no redundant subfolder append, no warning on existing VST3 root)
DefaultDirName={commoncf64}\VST3
AppendDefaultDirName=no
DirExistsWarning=no
DisableProgramGroupPage=yes
DefaultGroupName=RedemptionAudio\{#MyAppShortName}

; Clean modern high-DPI wizard UI
WizardStyle=modern
DisableWelcomePage=no
InfoBeforeFile=InfoBefore.txt

; Output & compression
OutputDir={#MyOutputDir}
OutputBaseFilename=RedemptionVerb_v{#MyAppVersion}_Win64_Setup
Compression=lzma2/ultra64
SolidCompression=yes
UninstallDisplayName={#MyAppName} v{#MyAppVersion} (VST3)
UninstallFilesDir={commonpf64}\RedemptionAudio\RedemptionVerb\Uninstall
CloseApplications=no

[Languages]
Name: "chinesesimplified"; MessagesFile: "compiler:Default.isl,ChineseSimplified.isl"

[Messages]
chinesesimplified.WelcomeLabel1=欢迎安装 [name]
chinesesimplified.WelcomeLabel2=本向导将在您的电脑上安装 [name/ver] 64 位 VST3 混响插件。%n%n安装完成后，重新打开或重新扫描 Ableton Live / Cubase / FL Studio / Reaper 即可在 VST3 插件列表中找到 RedemptionVerb。
chinesesimplified.SelectDirLabel3=安装程序将把 RedemptionVerb.vst3 安装到以下 VST3 插件目录：
chinesesimplified.SelectDirBrowseLabel=大多数 DAW 默认扫描标准 VST3 目录（C:\Program Files\Common Files\VST3）。如无特殊需求，请直接点击「下一步」。
chinesesimplified.FinishedHeadingLabel=已完成 [name] 安装
chinesesimplified.FinishedLabel=RedemptionVerb v{#MyAppVersion} 已成功安装至您的 VST3 目录。%n%n提示：请打开 Ableton Live 12（或其他 DAW）并点击「重新扫描插件」，即可在 VST3 -> RedemptionAudio 下加载使用。

[Types]
Name: "full"; Description: "完整安装（VST3 插件 + 使用速查手册）"
Name: "vstonly"; Description: "仅安装 VST3 插件"
Name: "custom"; Description: "自定义安装"; Flags: iscustom

[Components]
Name: "vst3"; Description: "RedemptionVerb VST3 插件（64 位核心组件）"; Types: full vstonly custom; Flags: fixed
Name: "docs"; Description: "使用速查手册与开始菜单快捷方式"; Types: full custom

[Files]
; Core VST3 bundle (Contents\x86_64-win\RedemptionVerb.vst3 + Contents\Resources\moduleinfo.json)
Source: "{#MyVst3SourceDir}\*"; DestDir: "{app}\RedemptionVerb.vst3"; Components: vst3; Flags: ignoreversion recursesubdirs createallsubdirs

; User manual (stored outside VST3 folder so DAW plugin scanners stay clean)
Source: "..\USAGE.md"; DestDir: "{commonpf64}\RedemptionAudio\RedemptionVerb"; DestName: "使用速查手册.md"; Components: docs; Flags: ignoreversion

[Icons]
Name: "{group}\使用速查手册（Markdown）"; Filename: "{commonpf64}\RedemptionAudio\RedemptionVerb\使用速查手册.md"; Components: docs
Name: "{group}\打开用户预设目录"; Filename: "{sys}\cmd.exe"; Parameters: "/c if not exist ""%APPDATA%\RedemptionAudio\RedemptionVerb\UserPresets"" mkdir ""%APPDATA%\RedemptionAudio\RedemptionVerb\UserPresets"" && start """" ""%APPDATA%\RedemptionAudio\RedemptionVerb\UserPresets"""; IconFilename: "{sys}\shell32.dll"; IconIndex: 4; Flags: runminimized; Components: docs
Name: "{group}\卸载 RedemptionVerb（救赎混响）"; Filename: "{uninstallexe}"; Components: docs

[Run]
Filename: "{commonpf64}\RedemptionAudio\RedemptionVerb\使用速查手册.md"; Description: "安装完成后打开使用速查手册"; Components: docs; Flags: postinstall shellexec skipifsilent unchecked
