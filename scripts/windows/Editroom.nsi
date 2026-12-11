Target amd64-unicode
Unicode true
RequestExecutionLevel user
ManifestDPIAware true
CRCCheck force
SetCompressor zlib
!include "MUI2.nsh"
!include "x64.nsh"
!include "LogicLib.nsh"
!include "TextFunc.nsh"
!include "Sections.nsh"
!define UNINSTALL_ROOT "Software\Microsoft\Windows\CurrentVersion\Uninstall"
!define PRIMARY_ID "Editroom-${VERSION}-x64"
!define PRODUCT "Editroom ${VERSION}"
!define DEFAULT_DIR "$LOCALAPPDATA\Programs\Editroom\${VERSION}"
Name "${PRODUCT}"
OutFile "${SETUP_OUTPUT}"
InstallDir "${DEFAULT_DIR}\"
InstallDirRegKey HKCU "${UNINSTALL_ROOT}\${PRIMARY_ID}" "InstallLocation"
!define MUI_ICON "payload\Editroom\Editroom.ico"
!define MUI_UNICON "payload\Editroom\Editroom.ico"
VIProductVersion "${VERSION}.0"
VIAddVersionKey /LANG=1033 "ProductName" "Editroom"
VIAddVersionKey /LANG=1033 "ProductVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "FileVersion" "${VERSION}"
VIAddVersionKey /LANG=1033 "FileDescription" "Editroom Windows x64 Offline Installer"
VIAddVersionKey /LANG=1033 "CompanyName" "Editroom contributors"
VIAddVersionKey /LANG=1033 "LegalCopyright" "Copyright Editroom contributors. Third-party notices included."

Var InstallKey
Var ShortcutName
Var LinkPath
Var LinkTarget
Var Owned

!insertmacro MUI_PAGE_WELCOME
!define MUI_PAGE_CUSTOMFUNCTION_LEAVE ValidateDirectory
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "SimpChinese"
LangString WrongArch ${LANG_ENGLISH} "This installer requires Windows on an x64 (AMD64) processor."
LangString WrongArch ${LANG_SIMPCHINESE} "此安装程序需要 Windows x64（AMD64）。"
LangString OtherDirectory ${LANG_ENGLISH} "Choose an empty folder or an existing Editroom ${VERSION} installation. The selected folder has unrelated files or belongs to another installation."
LangString OtherDirectory ${LANG_SIMPCHINESE} "请选择空目录或已有的 Editroom ${VERSION} 安装目录。所选目录含其他文件或属于另一份安装。"
LangString CoreSection ${LANG_ENGLISH} "Editroom application (required)"
LangString CoreSection ${LANG_SIMPCHINESE} "Editroom 应用（必选）"
LangString DesktopSection ${LANG_ENGLISH} "Create a desktop shortcut"
LangString DesktopSection ${LANG_SIMPCHINESE} "创建桌面快捷方式"
LangString FailedInstall ${LANG_ENGLISH} "Editroom could not finish installing. Close Editroom, then run Setup again."
LangString FailedInstall ${LANG_SIMPCHINESE} "Editroom 未能完成安装。请关闭 Editroom 后重新运行安装程序。"

; A non-default custom path gets its own per-user registration and shortcuts.
; Keep compatibility with the registration used by the original 1.0.0 setup.
!macro IdentityFunction prefix
Function ${prefix}NormalizeDirectory
    System::Call 'kernel32::GetFullPathNameW(w "$INSTDIR", i ${NSIS_MAX_STRLEN}, w .r1, p 0)i.r0'
    StrCmp $0 0 done
    StrCpy $INSTDIR $1
    StrLen $0 $INSTDIR
    IntCmp $0 3 done done
    StrCpy $0 $INSTDIR 1 -1
    StrCmp $0 "\" 0 done
    StrCpy $INSTDIR $INSTDIR -1
  done:
FunctionEnd

Function ${prefix}SetIdentity
    StrCpy $InstallKey "${UNINSTALL_ROOT}\${PRIMARY_ID}"
    StrCpy $ShortcutName "${PRODUCT}"
    ReadRegStr $0 HKCU "$InstallKey" "InstallLocation"
    StrCmp $0 "$INSTDIR" done
    StrCmp $0 "" 0 side_by_side
    StrCmp "$INSTDIR" "${DEFAULT_DIR}" done
  side_by_side:
    ; Upper-case and lower-case paths use the same identity. Check the full
    ; InstallLocation before reusing a resulting key (including hash clashes).
    System::Alloc 16
    Pop $0
    System::Call 'kernel32::lstrlenW(w "$INSTDIR")i.r3'
    IntOp $3 $3 + 1
    IntOp $3 $3 * 2
    System::Alloc $3
    Pop $3
    System::Call 'kernel32::lstrcpyW(p r3, w "$INSTDIR")p'
    System::Call 'ntdll::RtlInitUnicodeString(p r0, p r3)'
    System::Call 'ntdll::RtlHashUnicodeString(p r0, i 1, i 0, *i.r1)i.r2'
    System::Free $3
    System::Free $0
    IntFmt $1 "%08X" $1
    StrCpy $InstallKey "${UNINSTALL_ROOT}\${PRIMARY_ID}-$1"
    StrCpy $ShortcutName "${PRODUCT} [$1]"
  done:
FunctionEnd
!macroend
!insertmacro IdentityFunction ""
!insertmacro IdentityFunction "un."

; Read an existing .lnk with IShortcut/IShellLinkW. A custom link which adds
; command-line arguments does not belong to Setup, even if its target agrees.
!macro LinkFunction prefix
Function ${prefix}CheckShortcut
    StrCpy $Owned 0
    IfFileExists "$LinkPath" 0 done
    System::Call 'ole32::CoInitializeEx(p 0, i 2)i.r5'
    System::Call 'ole32::CoCreateInstance(g "{00021401-0000-0000-C000-000000000046}", p 0, i 1, g "{000214F9-0000-0000-C000-000000000046}", *p.r1)i.r0'
    StrCmp $0 0 0 uninitialize
    System::Call '$1->0(g "{0000010b-0000-0000-C000-000000000046}", *p.r2)i.r0'
    StrCmp $0 0 0 release_link
    System::Call '$2->5(w "$LinkPath", i 0)i.r0'
    StrCmp $0 0 0 release_persist
    System::Call '$1->3(w .r3, i ${NSIS_MAX_STRLEN}, p 0, i 4)i.r0'
    StrCmp $0 0 0 release_persist
    StrCmp $3 $LinkTarget 0 release_persist
    System::Call '$1->10(w .r4, i ${NSIS_MAX_STRLEN})i.r0'
    StrCmp $0 0 0 release_persist
    StrCmp $4 "" 0 release_persist
    StrCpy $Owned 1
  release_persist:
    System::Call '$2->2()i'
  release_link:
    System::Call '$1->2()i'
  uninitialize:
    StrCmp $5 0 close_com
    StrCmp $5 1 close_com done
  close_com:
    System::Call 'ole32::CoUninitialize()'
  done:
FunctionEnd
!macroend
!insertmacro LinkFunction ""
!insertmacro LinkFunction "un."

Function .onInit
    ${IfNot} ${IsNativeAMD64}
        MessageBox MB_OK|MB_ICONSTOP "$(WrongArch)" /SD IDOK
        SetErrorLevel 1
        Abort
    ${EndIf}
    SetShellVarContext current
    SetRegView 64
FunctionEnd

Function DirectoryAllowed
    StrCpy $Owned 0
    Call NormalizeDirectory
    StrLen $0 $INSTDIR
    IntCmp $0 3 done done
    Call SetIdentity
    ReadRegStr $0 HKCU "$InstallKey" "InstallLocation"
    StrCmp $0 "" scan
    StrCmp $0 "$INSTDIR" 0 done
    ; Accept the original installer registration or the same version rebuilt.
    IfFileExists "$INSTDIR\bin\editroom_qt.exe" 0 scan
    IfFileExists "$INSTDIR\BUILD-REVISION.txt" allowed scan
  scan:
    IfFileExists "$INSTDIR\*" 0 allowed
    ClearErrors
    FindFirst $0 $1 "$INSTDIR\*"
    IfErrors allowed
  next_entry:
    StrCmp $1 "" end_scan
    StrCmp $1 "." next
    StrCmp $1 ".." next
    FindClose $0
    Goto done
  next:
    FindNext $0 $1
    IfErrors end_scan next_entry
  end_scan:
    FindClose $0
  allowed:
    StrCpy $Owned 1
  done:
FunctionEnd

Function ValidateDirectory
    Call DirectoryAllowed
    StrCmp $Owned 1 done
    MessageBox MB_OK|MB_ICONSTOP "$(OtherDirectory)" /SD IDOK
    Abort
  done:
FunctionEnd

Function RemoveLegacyLauncher
    ClearErrors
    FileOpen $0 "$INSTDIR\Editroom.cmd" r
    IfErrors done
    FileRead $0 $1
    FileRead $0 $2
    StrCpy $3 ""
    FileRead $0 $3
    FileClose $0
    ${TrimNewLines} $1 $1
    ${TrimNewLines} $2 $2
    StrCmpS $1 "@echo off" 0 done
    StrCmpS $2 'start "" "%~dp0bin\editroom_qt.exe" %*' 0 done
    StrCmpS $3 "" 0 done
    Delete "$INSTDIR\Editroom.cmd"
  done:
FunctionEnd

Section "$(CoreSection)" Application
    SectionIn RO
    Call DirectoryAllowed
    StrCmp $Owned 1 copy
    MessageBox MB_OK|MB_ICONSTOP "$(OtherDirectory)" /SD IDOK
    SetErrorLevel 1
    Quit
  copy:
    ClearErrors
    SetOverwrite on
    SetOutPath "$INSTDIR"
    File /r "payload\Editroom\*"
    SetOutPath "$INSTDIR\licenses"
    File /oname=NSIS-COPYING.txt "NSIS-COPYING.txt"
    IfErrors failed
    SetOutPath "$INSTDIR\bin"
    WriteUninstaller "$INSTDIR\Uninstall.exe"
    IfErrors failed
    Call RemoveLegacyLauncher
    CreateDirectory "$SMPROGRAMS\$ShortcutName"
    StrCpy $LinkTarget "$INSTDIR\bin\editroom_qt.exe"
    StrCpy $LinkPath "$SMPROGRAMS\$ShortcutName\Editroom.lnk"
    IfFileExists "$LinkPath" 0 start_app
    Call CheckShortcut
    StrCmp $Owned 1 start_app start_uninstall
  start_app:
    CreateShortCut "$LinkPath" "$LinkTarget" "" "$INSTDIR\Editroom.ico" 0
  start_uninstall:
    StrCpy $LinkTarget "$INSTDIR\Uninstall.exe"
    StrCpy $LinkPath "$SMPROGRAMS\$ShortcutName\Uninstall Editroom.lnk"
    IfFileExists "$LinkPath" 0 write_uninstall
    Call CheckShortcut
    StrCmp $Owned 1 write_uninstall register
  write_uninstall:
    CreateShortCut "$LinkPath" "$LinkTarget" "" "$INSTDIR\Editroom.ico" 0
  register:
    WriteRegStr HKCU "$InstallKey" "DisplayName" "$ShortcutName (x64)"
    WriteRegStr HKCU "$InstallKey" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "$InstallKey" "Publisher" "Editroom contributors"
    WriteRegStr HKCU "$InstallKey" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "$InstallKey" "DisplayIcon" "$INSTDIR\Editroom.ico"
    WriteRegStr HKCU "$InstallKey" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKCU "$InstallKey" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegStr HKCU "$InstallKey" "URLInfoAbout" "https://github.com/Sakura520222/Editroom"
    WriteRegDWORD HKCU "$InstallKey" "NoModify" 1
    WriteRegDWORD HKCU "$InstallKey" "NoRepair" 1
    Goto done
  failed:
    MessageBox MB_OK|MB_ICONSTOP "$(FailedInstall)" /SD IDOK
    SetErrorLevel 1
    Quit
  done:
SectionEnd

Section "$(DesktopSection)" DesktopLink
    SetOutPath "$INSTDIR\bin"
    StrCpy $LinkTarget "$INSTDIR\bin\editroom_qt.exe"
    StrCpy $LinkPath "$DESKTOP\$ShortcutName.lnk"
    IfFileExists "$LinkPath" 0 create
    Call CheckShortcut
    StrCmp $Owned 1 create done
  create:
    CreateShortCut "$LinkPath" "$LinkTarget" "" "$INSTDIR\Editroom.ico" 0
  done:
SectionEnd

Section -DesktopPreference
    SectionGetFlags ${DesktopLink} $0
    IntOp $0 $0 & ${SF_SELECTED}
    StrCmp $0 0 0 done
    StrCpy $LinkTarget "$INSTDIR\bin\editroom_qt.exe"
    StrCpy $LinkPath "$DESKTOP\$ShortcutName.lnk"
    Call CheckShortcut
    StrCmp $Owned 1 0 done
    Delete "$LinkPath"
  done:
SectionEnd

Function un.onInit
    SetShellVarContext current
    SetRegView 64
    Call un.NormalizeDirectory
    Call un.SetIdentity
    ReadRegStr $0 HKCU "$InstallKey" "InstallLocation"
    StrCmp $0 "$INSTDIR" +2
    Abort
FunctionEnd

Section "Uninstall"
    StrCpy $LinkTarget "$INSTDIR\bin\editroom_qt.exe"
    StrCpy $LinkPath "$DESKTOP\$ShortcutName.lnk"
    Call un.CheckShortcut
    StrCmp $Owned 1 0 +2
    Delete "$LinkPath"
    StrCpy $LinkPath "$SMPROGRAMS\$ShortcutName\Editroom.lnk"
    Call un.CheckShortcut
    StrCmp $Owned 1 0 +2
    Delete "$LinkPath"
    StrCpy $LinkTarget "$INSTDIR\Uninstall.exe"
    StrCpy $LinkPath "$SMPROGRAMS\$ShortcutName\Uninstall Editroom.lnk"
    Call un.CheckShortcut
    StrCmp $Owned 1 0 +2
    Delete "$LinkPath"
    RMDir "$SMPROGRAMS\$ShortcutName"
    !include "remove-payload.nsh"
    DeleteRegKey HKCU "$InstallKey"
    SetOutPath "$TEMP"
    Delete "$INSTDIR\Uninstall.exe"
    RMDir "$INSTDIR"
SectionEnd
