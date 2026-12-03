; installer.nsi - AndView installer, built by build-windows.sh (make dist)
; Installs for the current user only, so it asks for no administrator rights. AndView is added to
; the "Open with" list of the image types; the default program of no type is changed.
Unicode true
SetCompressor /SOLID lzma
!include MUI2.nsh
!include FileFunc.nsh

Name "AndView"
OutFile "${OUT}"
InstallDir "$LOCALAPPDATA\Programs\AndView"
InstallDirRegKey HKCU "Software\AndView" "InstallDir"
RequestExecutionLevel user
BrandingText "AndView ${VERSION}"
VIProductVersion "${VERSION}.0.0"
VIAddVersionKey ProductName "AndView"
VIAddVersionKey ProductVersion "${VERSION}"
VIAddVersionKey FileVersion "${VERSION}"
VIAddVersionKey FileDescription "AndView installer"
VIAddVersionKey CompanyName "Andrea Ancillao"
VIAddVersionKey LegalCopyright "Copyright (C) 2026 Andrea Ancillao. GNU GPL version 3 or later."

!define UNKEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\AndView"
!define PROGID "AndView.Image"
!define MUI_ICON "${ROOT}\data\andview.ico"
!define MUI_UNICON "${ROOT}\data\andview.ico"
!define MUI_FINISHPAGE_RUN "$INSTDIR\andview.exe"

!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${ROOT}\LICENSE"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

; the program's files are in use while it runs: its hidden window tells
!macro CloseFirst un
Function ${un}CloseFirst
    again:
    FindWindow $0 "org.andview.AndView.instance"
    StrCmp $0 0 done
    MessageBox MB_RETRYCANCEL|MB_ICONEXCLAMATION "AndView is running. Close it, then press Retry." /SD IDCANCEL IDRETRY again
    SetErrorLevel 2
    Quit
    done:
FunctionEnd
!macroend
!insertmacro CloseFirst ""
!insertmacro CloseFirst "un."

!macro RemoveFiles
    ; only what the installer put there, never the whole folder the user chose
    Delete "$INSTDIR\andview.exe"
    Delete "$INSTDIR\*.dll"
    Delete "$INSTDIR\README.md"
    Delete "$INSTDIR\LICENSE"
    Delete "$INSTDIR\docs\MANUAL.md"
    RMDir "$INSTDIR\docs"
    RMDir /r "$INSTDIR\lib\gdk-pixbuf-2.0"
    RMDir "$INSTDIR\lib"
    RMDir /r "$INSTDIR\share\icons\Adwaita"
    RMDir /r "$INSTDIR\share\icons\hicolor"
    RMDir "$INSTDIR\share\icons"
    RMDir /r "$INSTDIR\share\glib-2.0"
    RMDir "$INSTDIR\share"
    RMDir /r "$INSTDIR\licenses"
!macroend

!macro Types do
    !insertmacro ${do} "jpg"
    !insertmacro ${do} "jpeg"
    !insertmacro ${do} "jpe"
    !insertmacro ${do} "png"
    !insertmacro ${do} "gif"
    !insertmacro ${do} "bmp"
    !insertmacro ${do} "tif"
    !insertmacro ${do} "tiff"
    !insertmacro ${do} "webp"
    !insertmacro ${do} "avif"
    !insertmacro ${do} "ico"
    !insertmacro ${do} "svg"
    !insertmacro ${do} "ppm"
    !insertmacro ${do} "tga"
!macroend
!macro AddType ext
    WriteRegStr HKCU "Software\Classes\.${ext}\OpenWithProgids" "${PROGID}" ""
    WriteRegStr HKCU "Software\AndView\Capabilities\FileAssociations" ".${ext}" "${PROGID}"
!macroend
!macro DelType ext
    DeleteRegValue HKCU "Software\Classes\.${ext}\OpenWithProgids" "${PROGID}"
!macroend

; the first 1.5 packages also listed AndView for HEIC, which is no longer supported
!macro DropHeic
    !insertmacro DelType "heic"
    !insertmacro DelType "heif"
    DeleteRegValue HKCU "Software\AndView\Capabilities\FileAssociations" ".heic"
    DeleteRegValue HKCU "Software\AndView\Capabilities\FileAssociations" ".heif"
!macroend

Section "AndView" SecMain
    SectionIn RO
    Call CloseFirst
    !insertmacro RemoveFiles   ; an older version: no leftovers among the new files
    !insertmacro DropHeic
    SetOutPath "$INSTDIR"
    File /r "${STAGE}\*.*"
    WriteUninstaller "$INSTDIR\uninstall.exe"
    CreateShortcut "$SMPROGRAMS\AndView.lnk" "$INSTDIR\andview.exe" "" "$INSTDIR\andview.exe" 0

    WriteRegStr HKCU "Software\AndView" "InstallDir" "$INSTDIR"
    WriteRegStr HKCU "${UNKEY}" "DisplayName" "AndView"
    WriteRegStr HKCU "${UNKEY}" "DisplayVersion" "${VERSION}"
    WriteRegStr HKCU "${UNKEY}" "Publisher" "Andrea Ancillao"
    WriteRegStr HKCU "${UNKEY}" "DisplayIcon" "$INSTDIR\andview.exe"
    WriteRegStr HKCU "${UNKEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKCU "${UNKEY}" "URLInfoAbout" "https://github.com/Andrea14-ing/AndView"
    WriteRegStr HKCU "${UNKEY}" "UninstallString" '"$INSTDIR\uninstall.exe"'
    WriteRegStr HKCU "${UNKEY}" "QuietUninstallString" '"$INSTDIR\uninstall.exe" /S'
    WriteRegDWORD HKCU "${UNKEY}" "NoModify" 1
    WriteRegDWORD HKCU "${UNKEY}" "NoRepair" 1
    ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
    IntFmt $0 "0x%08X" $0
    WriteRegDWORD HKCU "${UNKEY}" "EstimatedSize" "$0"
SectionEnd

Section "Add to $\"Open with$\" for images" SecOpenWith
    WriteRegStr HKCU "Software\Classes\${PROGID}" "" "Image"
    WriteRegStr HKCU "Software\Classes\${PROGID}\Application" "ApplicationName" "AndView"
    WriteRegStr HKCU "Software\Classes\${PROGID}\DefaultIcon" "" "$INSTDIR\andview.exe,0"
    WriteRegStr HKCU "Software\Classes\${PROGID}\shell\open\command" "" '"$INSTDIR\andview.exe" "%1"'
    WriteRegStr HKCU "Software\AndView\Capabilities" "ApplicationName" "AndView"
    WriteRegStr HKCU "Software\AndView\Capabilities" "ApplicationDescription" "Fast image browser, viewer and editor"
    WriteRegStr HKCU "Software\RegisteredApplications" "AndView" "Software\AndView\Capabilities"
    !insertmacro Types AddType
    ${RefreshShellIcons}
SectionEnd

Section /o "Desktop shortcut" SecDesktop
    CreateShortcut "$DESKTOP\AndView.lnk" "$INSTDIR\andview.exe" "" "$INSTDIR\andview.exe" 0
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
    !insertmacro MUI_DESCRIPTION_TEXT ${SecMain} "The program and its libraries."
    !insertmacro MUI_DESCRIPTION_TEXT ${SecOpenWith} "Lists AndView when you right-click an image. Your default programs do not change."
    !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop} "An icon on the desktop."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
    Call un.CloseFirst
    !insertmacro RemoveFiles
    Delete "$INSTDIR\uninstall.exe"
    RMDir "$INSTDIR"
    Delete "$SMPROGRAMS\AndView.lnk"
    Delete "$DESKTOP\AndView.lnk"
    !insertmacro Types DelType
    !insertmacro DropHeic
    DeleteRegKey HKCU "Software\Classes\${PROGID}"
    DeleteRegValue HKCU "Software\RegisteredApplications" "AndView"
    DeleteRegKey HKCU "Software\AndView"
    DeleteRegKey HKCU "${UNKEY}"
    ${RefreshShellIcons}
SectionEnd
