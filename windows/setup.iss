; Installer of the Windows app, made by "python tools/build.py win --setup" with Inno Setup 7.
; It installs for the current user only and never asks for admin rights: program in %LOCALAPPDATA%\Programs\ShrugTV,
; start menu entry, shrugtv:// links, entry in "Installed apps". A newer setup installs over the old version. Sign-in
; and settings are in %APPDATA%\ShrugTV\ShrugTV and stay; the uninstaller asks whether they should go too.
; tools/build.py passes: Version, Nums (four numbers), Src (the files to ship), Out, Icon.

[Setup]
; never change AppId: it is how a newer setup finds the installed version
AppId={{6E0B4C58-7E0B-4C0D-9C55-5B1E6E3C7A42}
AppName=ShrugTV
AppVersion={#Version}
AppVerName=ShrugTV {#Version}
AppPublisher=ShrugTV
AppPublisherURL=https://github.com/ShrugTV/ShrugTV
AppUpdatesURL=https://github.com/ShrugTV/ShrugTV/releases/latest
VersionInfoVersion={#Nums}
VersionInfoDescription=ShrugTV Setup
DefaultDirName={localappdata}\Programs\ShrugTV
DisableDirPage=auto
DisableProgramGroupPage=yes
PrivilegesRequired=lowest
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
MinVersion=10.0
; held by a running ShrugTV without portable.txt (src/sys/portable.c)
AppMutex=Local\ShrugTV.app
OutputDir={#Out}
OutputBaseFilename=shrugtv-setup-{#Version}
SetupIconFile={#Icon}
UninstallDisplayIcon={app}\shrugtv.exe
UninstallDisplayName=ShrugTV
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern

[Languages]
Name: "en"; MessagesFile: "compiler:Default.isl"
Name: "de"; MessagesFile: "compiler:Languages\German.isl"
Name: "es"; MessagesFile: "compiler:Languages\Spanish.isl"
Name: "fr"; MessagesFile: "compiler:Languages\French.isl"
Name: "it"; MessagesFile: "compiler:Languages\Italian.isl"
Name: "ja"; MessagesFile: "compiler:Languages\Japanese.isl"
Name: "ko"; MessagesFile: "compiler:Languages\Korean.isl"
Name: "pl"; MessagesFile: "compiler:Languages\Polish.isl"
Name: "pt"; MessagesFile: "compiler:Languages\BrazilianPortuguese.isl"
Name: "ru"; MessagesFile: "compiler:Languages\Russian.isl"
Name: "tr"; MessagesFile: "compiler:Languages\Turkish.isl"
Name: "zh"; MessagesFile: "compiler:Languages\ChineseSimplified.isl"

[CustomMessages]
RemoveData=Also delete your ShrugTV sign-in, settings and statistics on this PC?
de.RemoveData=Auch deine ShrugTV-Anmeldung, Einstellungen und Statistiken auf diesem PC löschen?
es.RemoveData=¿Eliminar también tu inicio de sesión, los ajustes y las estadísticas de ShrugTV en este PC?
fr.RemoveData=Supprimer aussi ta connexion, tes paramètres et tes statistiques ShrugTV sur ce PC ?
it.RemoveData=Eliminare anche l'accesso, le impostazioni e le statistiche di ShrugTV su questo PC?
ja.RemoveData=このPCにあるShrugTVのログイン情報、設定、統計も削除しますか？
ko.RemoveData=이 PC에 있는 ShrugTV 로그인 정보, 설정, 통계도 삭제할까요?
pl.RemoveData=Usunąć też logowanie, ustawienia i statystyki ShrugTV z tego komputera?
pt.RemoveData=Excluir também o login, as configurações e as estatísticas do ShrugTV neste PC?
ru.RemoveData=Удалить также вход, настройки и статистику ShrugTV на этом компьютере?
tr.RemoveData=Bu bilgisayardaki ShrugTV oturumu, ayarları ve istatistikleri de silinsin mi?
zh.RemoveData=是否同时删除此电脑上的 ShrugTV 登录信息、设置和统计数据？

[Tasks]
Name: "desktopicon"; Description: "{cm:CreateDesktopIcon}"; GroupDescription: "{cm:AdditionalIcons}"; Flags: unchecked

[InstallDelete]
; what an older version shipped and the new one no longer does
Type: filesandordirs; Name: "{app}\assets"
Type: filesandordirs; Name: "{app}\lib"
Type: filesandordirs; Name: "{app}\licenses"

[Files]
Source: "{#Src}\*"; DestDir: "{app}"; Flags: ignoreversion recursesubdirs createallsubdirs

[Icons]
Name: "{userprograms}\ShrugTV"; Filename: "{app}\shrugtv.exe"; WorkingDir: "{app}"
Name: "{userdesktop}\ShrugTV"; Filename: "{app}\shrugtv.exe"; WorkingDir: "{app}"; Tasks: desktopicon

[Registry]
Root: HKCU; Subkey: "Software\Classes\shrugtv"; ValueType: string; ValueData: "URL:ShrugTV"; Flags: uninsdeletekey
Root: HKCU; Subkey: "Software\Classes\shrugtv"; ValueType: string; ValueName: "URL Protocol"; ValueData: ""
Root: HKCU; Subkey: "Software\Classes\shrugtv\shell\open\command"; ValueType: string; ValueData: """{app}\shrugtv.exe"" ""%1"""

[Run]
Filename: "{app}\shrugtv.exe"; Description: "{cm:LaunchProgram,ShrugTV}"; Flags: nowait postinstall skipifsilent
; the update from inside the app runs this setup with /SILENT and wants the app back
Filename: "{app}\shrugtv.exe"; Flags: nowait; Check: StartedByApp

[Code]
{ /SHRUGSTART=1 comes from the running ShrugTV, which ends right after it started this setup (src/sys/updinst.c) }
function StartedByApp: Boolean;
begin
  Result := ExpandConstant('{param:SHRUGSTART|0}') = '1';
end;

{ Up to 30 s for that; without the wait AppMutex above would ask the user to close ShrugTV by hand. A silent setup from
  elsewhere (winget) neither waits nor starts the app. }
function InitializeSetup: Boolean;
var
  I: Integer;
begin
  for I := 1 to 300 do
    if StartedByApp and CheckForMutexes('Local\ShrugTV.app') then
      Sleep(100);
  Result := True;
end;

procedure CurUninstallStepChanged(CurUninstallStep: TUninstallStep);
begin
  { a silent uninstall keeps the data }
  if (CurUninstallStep = usPostUninstall) and not UninstallSilent then
    if MsgBox(CustomMessage('RemoveData'), mbConfirmation, MB_YESNO or MB_DEFBUTTON2) = IDYES then
    begin
      DelTree(ExpandConstant('{userappdata}\ShrugTV\ShrugTV'), True, True, True);
      DelTree(ExpandConstant('{localappdata}\ShrugTV\backup'), True, True, True);
      DelTree(ExpandConstant('{localappdata}\ShrugTV\cache'), True, True, True);
    end;
end;
