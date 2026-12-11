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
!include "FileFunc.nsh"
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
Var RegisteredLocation
Var BlockedPath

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
LangString TargetUnavailable ${LANG_ENGLISH} "Setup cannot write to:$\r$\n$BlockedPath$\r$\nClose Editroom and any program using this path, then retry."
LangString TargetUnavailable ${LANG_SIMPCHINESE} "安装程序无法写入：$\r$\n$BlockedPath$\r$\n请关闭 Editroom 和占用该路径的程序后重试。"

; A non-default custom path gets its own per-user registration and shortcuts.
; Keep compatibility with the registration used by the original 1.0.0 setup.
!macro IdentityFunction prefix
Function ${prefix}NormalizePath
    Exch $0
    Push $1
    Push $2
    StrCpy $1 $0 2
    StrCmp $1 "\\" full_path
    StrCpy $1 $0 2 1
    StrCmp $1 ":\" full_path
    StrCmp $1 ":/" 0 invalid
  full_path:
    System::Call 'kernel32::GetFullPathNameW(w r0, i ${NSIS_MAX_STRLEN}, w .r1, p 0)i.r2'
    StrCmp $2 0 invalid
    IntCmp $2 ${NSIS_MAX_STRLEN} invalid 0 invalid
    StrCpy $0 $1
    ; Resolve existing 8.3 aliases as well as normalizing separators.
    System::Call 'kernel32::GetLongPathNameW(w r0, w .r1, i ${NSIS_MAX_STRLEN})i.r2'
    StrCmp $2 0 trim
    IntCmp $2 ${NSIS_MAX_STRLEN} trim 0 trim
    StrCpy $0 $1
  trim:
    StrLen $2 $0
    IntCmp $2 3 done done
    StrCpy $1 $0 1 -1
    StrCmp $1 "\" 0 done
    StrCpy $0 $0 -1
    Goto trim
  invalid:
    StrCpy $0 ""
  done:
    Pop $2
    Pop $1
    Exch $0
FunctionEnd

Function ${prefix}ReadRegisteredLocation
    ReadRegStr $RegisteredLocation HKCU "$InstallKey" "InstallLocation"
    Push $RegisteredLocation
    Call ${prefix}NormalizePath
    Pop $RegisteredLocation
FunctionEnd

Function ${prefix}SetIdentity
    StrCpy $InstallKey "${UNINSTALL_ROOT}\${PRIMARY_ID}"
    StrCpy $ShortcutName "${PRODUCT}"
    Call ${prefix}ReadRegisteredLocation
    StrCmp $RegisteredLocation "$INSTDIR" done
    ReadRegStr $4 HKCU "$InstallKey" "InstallLocation"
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
    Call ${prefix}ReadRegisteredLocation
    StrCmp $RegisteredLocation "$INSTDIR" done
    StrCmp $4 "" 0 done
    Push "${DEFAULT_DIR}"
    Call ${prefix}NormalizePath
    Pop $0
    StrCmp "$INSTDIR" $0 0 done
    StrCpy $InstallKey "${UNINSTALL_ROOT}\${PRIMARY_ID}"
    StrCpy $ShortcutName "${PRODUCT}"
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
    Push $INSTDIR
    Call NormalizePath
    Pop $0
    StrCmp $0 "" done
    System::Call 'shlwapi::PathIsRootW(w r0)i.r1'
    StrCmp $1 0 0 done
    StrCpy $INSTDIR $0
    ; Do not follow a directory junction into a different installation.
    Call CheckParentDirectories
    StrCmp $BlockedPath "" 0 done
    System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR")i.r0 ?e'
    Pop $1
    StrCmp $0 -1 missing
    Call SetIdentity
    ReadRegStr $0 HKCU "$InstallKey" "InstallLocation"
    StrCmp $0 "" scan
    Call ReadRegisteredLocation
    StrCmp $RegisteredLocation "$INSTDIR" 0 done
    ReadRegStr $0 HKCU "$InstallKey" "DisplayVersion"
    StrCmp $0 "${VERSION}" 0 done
    IfFileExists "$INSTDIR\bin\editroom_qt.exe" 0 scan
    IfFileExists "$INSTDIR\BUILD-REVISION.txt" allowed scan
  missing:
    StrCmp $1 2 check_registration
    StrCmp $1 3 0 done
  check_registration:
    Call SetIdentity
    ReadRegStr $0 HKCU "$InstallKey" "InstallLocation"
    StrCmp $0 "" allowed
    Call ReadRegisteredLocation
    StrCmp $RegisteredLocation "$INSTDIR" allowed done
  scan:
    Push "$INSTDIR"
    Call DirectoryTreeIsEmpty
    Goto done
  allowed:
    StrCpy $Owned 1
  done:
FunctionEnd

; Uninstalling an older setup can leave empty QML folders. A directory tree
; without files can be reused, but reparse points and inaccessible trees fail.
Function DirectoryTreeIsEmpty
    Exch $0
    Push $1
    Push $2
    Push $3
    StrCpy $Owned 0
    ClearErrors
    FindFirst $1 $2 "$0\*"
    IfErrors done
  next_entry:
    StrCmp $2 "" empty
    StrCmp $2 "." next
    StrCmp $2 ".." next
    System::Call 'kernel32::GetFileAttributesW(w "$0\$2")i.r3'
    IntOp $3 $3 & 0x410
    StrCmp $3 16 0 close
    Push "$0\$2"
    Call DirectoryTreeIsEmpty
    StrCmp $Owned 1 0 close
  next:
    ClearErrors
    FindNext $1 $2
    IfErrors empty next_entry
  empty:
    StrCpy $Owned 1
    Goto finish
  close:
    StrCpy $Owned 0
  finish:
    FindClose $1
  done:
    Pop $3
    Pop $2
    Pop $1
    Pop $0
FunctionEnd

; OPEN_EXISTING with write access detects running binaries or files held open
; without changing them. Check every payload target before any is written.
Function CheckTarget
    Pop $0
    System::Call 'kernel32::GetFileAttributesW(w "$BlockedPath")i.r1 ?e'
    Pop $2
    StrCmp $1 -1 missing
    IntOp $1 $1 & 0x410
    StrCmp $1 $0 0 done
    StrCmp $0 16 allowed
    System::Call 'kernel32::CreateFileW(w "$BlockedPath", i 0x40000000, i 7, p 0, i 3, i 0, p 0)p.r1'
    StrCmp $1 -1 done
    System::Call 'kernel32::CloseHandle(p r1)'
    Goto allowed
  missing:
    StrCmp $2 2 allowed
    StrCmp $2 3 allowed done
  allowed:
    StrCpy $BlockedPath ""
  done:
FunctionEnd

Function CheckParentDirectories
    StrCpy $4 "$INSTDIR"
  parent:
    StrCpy $BlockedPath $4
    Push 16
    Call CheckTarget
    StrCmp $BlockedPath "" 0 done
    ${GetParent} "$4" $4
    StrCmp $4 "" done parent
  done:
FunctionEnd

Function CheckInstallTargets
    !include "check-payload.nsh"
FunctionEnd

Function ValidateDirectory
    Call DirectoryAllowed
    StrCmp $Owned 1 targets
    MessageBox MB_OK|MB_ICONSTOP "$(OtherDirectory)" /SD IDOK
    Abort
  targets:
    Call CheckInstallTargets
    StrCmp $BlockedPath "" done
    MessageBox MB_OK|MB_ICONSTOP "$(TargetUnavailable)" /SD IDOK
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
    StrCmp $Owned 1 targets
    MessageBox MB_OK|MB_ICONSTOP "$(OtherDirectory)" /SD IDOK
    SetErrorLevel 1
    Quit
  targets:
    Call CheckInstallTargets
    StrCmp $BlockedPath "" copy
    MessageBox MB_OK|MB_ICONSTOP "$(TargetUnavailable)" /SD IDOK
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
    Push $INSTDIR
    Call un.NormalizePath
    Pop $INSTDIR
    StrCmp $INSTDIR "" 0 +2
    Abort
    Call un.SetIdentity
    Call un.ReadRegisteredLocation
    StrCmp $RegisteredLocation "$INSTDIR" +2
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
