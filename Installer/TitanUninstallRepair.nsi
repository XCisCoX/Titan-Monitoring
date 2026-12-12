Unicode true
RequestExecutionLevel admin
SetCompressor /SOLID lzma
Name "TITAN Uninstall Repair"
OutFile "${OUTPUT}"
ShowInstDetails show
Page instfiles

!include "x64.nsh"
!include "LogicLib.nsh"

Function .onInit
  ${IfNot} ${IsNativeAMD64}
    Abort
  ${EndIf}
  SetRegView 64
  StrCpy $INSTDIR "$PROGRAMFILES64\TITAN Kernel Observatory"
  ReadRegStr $0 HKLM "Software\Microsoft\Windows\CurrentVersion\Uninstall\TITAN Kernel Observatory" "InstallLocation"
  StrCmp $0 $INSTDIR 0 missing
  IfFileExists "$INSTDIR\Uninstall.exe" 0 missing
  System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR") i .r0'
  IntOp $1 $0 & 0x410
  IntCmp $1 0x10 0 missing missing
  System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR\bin") i .r0'
  IntOp $1 $0 & 0x410
  IntCmp $1 0x10 0 missing missing
  MessageBox MB_YESNO|MB_ICONQUESTION "Repair the installed TITAN uninstaller and start normal removal?" /SD IDNO IDYES approved
  Abort
missing:
  MessageBox MB_ICONSTOP "Setup could not verify an existing TITAN installation in Program Files." /SD IDOK
  SetErrorLevel 1603
  Abort
approved:
FunctionEnd

Section
  SetOutPath "$INSTDIR\bin"
  SetOverwrite on
  ClearErrors
  File /oname=TitanDriverSetup.exe "${HELPER}"
  IfErrors failed
  SetOutPath "$PROGRAMFILES64"
  ClearErrors
  ExecWait '"$INSTDIR\Uninstall.exe"' $0
  IfErrors failed
  SetErrorLevel $0
  Goto done
failed:
  MessageBox MB_ICONSTOP "Repair could not update or start the TITAN uninstaller. Close the previous uninstall window and retry." /SD IDOK
  SetErrorLevel 1603
done:
SectionEnd
