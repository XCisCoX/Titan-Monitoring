Unicode true
ManifestDPIAware true
RequestExecutionLevel admin
OutFile "${OUTPUT}"
InstallDir "$PROGRAMFILES64\TITAN Kernel Observatory"
SetCompressor /SOLID lzma
ShowInstDetails show
ShowUninstDetails show

!include "MUI2.nsh"
!include "x64.nsh"
!include "WinVer.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "nsDialogs.nsh"
!include "${PAYLOAD}"
!ifdef TITAN_TEST_CERT
Name "TITAN Kernel Observatory (Test-Signed Driver)"
!define MUI_WELCOMEPAGE_TEXT "This development installer embeds a test-signed kernel driver.$\r$\n$\r$\nUse it in an isolated Windows VM with test-signing mode enabled. Setup will ask before trusting the bundled TITAN certificate."
!else
Name "TITAN Kernel Observatory"
!endif
!define PRODUCT_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\TITAN Kernel Observatory"
!define MUI_ABORTWARNING

!ifndef TITAN_EMBED_DRIVER
Var DriverSource
Var DriverInput
!endif
Var Result
Var Details

!insertmacro MUI_PAGE_WELCOME
!ifndef TITAN_EMBED_DRIVER
Page custom DriverPage CheckDriverSource
!endif
!ifdef TITAN_WORKLOAD_DRIVER
!insertmacro MUI_PAGE_COMPONENTS
!endif
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES
!insertmacro MUI_LANGUAGE "English"

Function .onInit
  ${IfNot} ${IsNativeAMD64}
  ${OrIfNot} ${AtLeastBuild} 18362
    MessageBox MB_ICONSTOP "TITAN Setup requires x64 Windows 10 version 1903 or later." /SD IDOK
    SetErrorLevel 1
    Abort
  ${EndIf}
  SetRegView 64
  StrCpy $INSTDIR "$PROGRAMFILES64\TITAN Kernel Observatory"
  SetShellVarContext all
!ifndef TITAN_EMBED_DRIVER
  StrCpy $DriverSource "$EXEDIR\Driver"
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/DRIVERPACKAGE=" $R1
  ${IfNot} ${Errors}
    StrCpy $DriverSource $R1
  ${EndIf}
!endif
FunctionEnd

!ifndef TITAN_EMBED_DRIVER
Function DriverPage
  !insertmacro MUI_HEADER_TEXT "Signed driver package" "Select the folder containing the signed TITAN driver."
  nsDialogs::Create 1018
  Pop $0
  ${If} $0 == error
    Abort
  ${EndIf}
  ${NSD_CreateLabel} 0 0 100% 30u "The folder must contain TitanMonitor.inf, TitanMonitor.sys and TitanMonitor.cat. Windows validates the package before loading the driver."
  Pop $0
  ${NSD_CreateText} 0 42u 76% 13u "$DriverSource"
  Pop $DriverInput
  ${NSD_CreateBrowseButton} 79% 41u 21% 15u "Browse..."
  Pop $0
  ${NSD_OnClick} $0 BrowseDriver
  nsDialogs::Show
FunctionEnd

Function BrowseDriver
  Pop $0
  ${NSD_GetText} $DriverInput $0
  nsDialogs::SelectFolderDialog "Select the signed TITAN driver folder" "$0"
  Pop $0
  ${If} $0 != error
    ${NSD_SetText} $DriverInput "$0"
  ${EndIf}
FunctionEnd

Function CheckDriverSource
  ${NSD_GetText} $DriverInput $DriverSource
  IfFileExists "$DriverSource\TitanMonitor.inf" 0 missing
  IfFileExists "$DriverSource\TitanMonitor.sys" 0 missing
  IfFileExists "$DriverSource\TitanMonitor.cat" 0 missing
  Return
missing:
  MessageBox MB_ICONEXCLAMATION "Select the folder containing the three signed TITAN driver package files."
  Abort
FunctionEnd
!endif

!macro CleanupProduct
  !insertmacro RemovePayload
  Delete "$INSTDIR\Driver\TitanMonitor.cat"
  Delete "$INSTDIR\Driver\TitanMonitor.inf"
  Delete "$INSTDIR\Driver\TitanMonitor.sys"
!ifdef TITAN_WORKLOAD_DRIVER
  Delete "$INSTDIR\Validation\TitanWorkload.sys"
  RMDir "$INSTDIR\Validation"
!endif
!ifdef TITAN_TEST_CERT
  Delete "$INSTDIR\Driver\TitanDriverTest.cer"
!endif
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR\Driver"
  RMDir "$INSTDIR"
!macroend

Section "TITAN Kernel Observatory" TitanApplication
  SectionIn RO
  System::Call 'kernel32::GetFileAttributesW(w "$INSTDIR") i .r0'
  ${If} $0 != -1
    MessageBox MB_ICONSTOP "TITAN's install directory already exists. Uninstall the previous installation first." /SD IDOK
    SetErrorLevel 1638
    Abort
  ${EndIf}

!ifndef TITAN_EMBED_DRIVER
  IfFileExists "$DriverSource\TitanMonitor.inf" 0 source_missing
  IfFileExists "$DriverSource\TitanMonitor.sys" 0 source_missing
  IfFileExists "$DriverSource\TitanMonitor.cat" 0 source_missing
!endif

  ClearErrors
  !insertmacro InstallPayload
  IfErrors copy_failed
  SetOutPath "$INSTDIR\Driver"
  ClearErrors
!ifdef TITAN_EMBED_DRIVER
  File "${TITAN_EMBED_DRIVER}\TitanMonitor.inf"
  File "${TITAN_EMBED_DRIVER}\TitanMonitor.sys"
  File "${TITAN_EMBED_DRIVER}\TitanMonitor.cat"
!ifdef TITAN_TEST_CERT
  File /oname=TitanDriverTest.cer "${TITAN_TEST_CERT}"
!endif
!else
  CopyFiles /SILENT /FILESONLY "$DriverSource\TitanMonitor.inf" "$INSTDIR\Driver"
  IfErrors copy_failed
  CopyFiles /SILENT /FILESONLY "$DriverSource\TitanMonitor.sys" "$INSTDIR\Driver"
  IfErrors copy_failed
  CopyFiles /SILENT /FILESONLY "$DriverSource\TitanMonitor.cat" "$INSTDIR\Driver"
!endif
  IfErrors copy_failed
  SetOutPath "$INSTDIR"
  ClearErrors
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  IfErrors copy_failed

!ifdef TITAN_TEST_CERT
  nsExec::ExecToStack '"$INSTDIR\bin\TitanDriverSetup.exe" test-trust-status "$INSTDIR" "${TITAN_TEST_CERT_SHA256}"'
  Pop $Result
  Pop $Details
  ${If} $Result == "5101"
    IfSilent trust_silent trust_prompt
trust_silent:
    ${GetParameters} $R0
    ClearErrors
    ${GetOptions} $R0 "/TRUSTTESTCERT" $R1
    IfErrors trust_declined trust_enroll
trust_prompt:
    MessageBox MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2 "Trust the bundled TITAN test certificate on this machine?$\r$\n$\r$\nSetup will add it to Local Machine Trusted Root and Trusted Publishers. Use this installer only in an isolated Windows test VM.$\r$\n$\r$\nSHA-256: ${TITAN_TEST_CERT_SHA256}" /SD IDNO IDYES trust_enroll
trust_declined:
    MessageBox MB_ICONSTOP "Windows requires trust in the test certificate to install the driver. To authorize enrollment in silent mode, use /TRUSTTESTCERT." /SD IDOK
    Goto cleanup
trust_enroll:
    nsExec::ExecToStack '"$INSTDIR\bin\TitanDriverSetup.exe" trust-test "$INSTDIR" "${TITAN_TEST_CERT_SHA256}"'
    Pop $Result
    Pop $Details
  ${EndIf}
  ${If} $Result != "0"
    DetailPrint "$Details"
    MessageBox MB_ICONSTOP "TITAN test driver preflight failed.$\r$\n$Details" /SD IDOK
    Goto cleanup
  ${EndIf}
  nsExec::ExecToStack '"$INSTDIR\bin\TitanDriverSetup.exe" install-test "$INSTDIR"'
!else
  nsExec::ExecToStack '"$INSTDIR\bin\TitanDriverSetup.exe" install "$INSTDIR"'
!endif
  Pop $Result
  Pop $Details
  DetailPrint "$Details"
  ${If} $Result == "0"
  ${OrIf} $Result == "3010"
  ${OrIf} $Result == "1604"
    WriteRegStr HKLM "${PRODUCT_KEY}" "DisplayName" "TITAN Kernel Observatory"
    WriteRegStr HKLM "${PRODUCT_KEY}" "DisplayVersion" "0.2.0"
    WriteRegStr HKLM "${PRODUCT_KEY}" "Publisher" "TITAN Kernel Observatory"
    WriteRegStr HKLM "${PRODUCT_KEY}" "DisplayIcon" "$INSTDIR\bin\TitanDashboard.exe"
    WriteRegStr HKLM "${PRODUCT_KEY}" "InstallLocation" "$INSTDIR"
    WriteRegStr HKLM "${PRODUCT_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
    WriteRegStr HKLM "${PRODUCT_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
    WriteRegDWORD HKLM "${PRODUCT_KEY}" "NoModify" 1
    WriteRegDWORD HKLM "${PRODUCT_KEY}" "NoRepair" 1
    ${If} $Result == "1604"
      MessageBox MB_ICONSTOP "Setup failed and Windows could not finish rollback. The uninstaller was kept for recovery.$\r$\n$Details" /SD IDOK
      SetErrorLevel 1604
      Abort
    ${EndIf}
    CreateShortcut "$SMPROGRAMS\TITAN Kernel Observatory.lnk" "$INSTDIR\bin\TitanDashboard.exe" "--live"
    CreateShortcut "$SMPROGRAMS\TITAN Driver Profiling.lnk" "$INSTDIR\bin\TitanDashboard.exe" "--live --drivers"
    ${If} $Result == "3010"
      SetRebootFlag true
      SetErrorLevel 3010
    ${EndIf}
    Return
  ${EndIf}
  MessageBox MB_ICONSTOP "TITAN setup failed.$\r$\n$Details" /SD IDOK
  Goto cleanup

!ifndef TITAN_EMBED_DRIVER
source_missing:
  MessageBox MB_ICONSTOP "The signed driver files are missing. Supply a Driver folder next to Setup or use /DRIVERPACKAGE=folder." /SD IDOK
  SetErrorLevel 1603
  Abort
!endif

copy_failed:
  MessageBox MB_ICONSTOP "Could not copy the TITAN installation files." /SD IDOK
cleanup:
  SetOutPath "$PROGRAMFILES64"
  !insertmacro CleanupProduct
  SetErrorLevel 1603
  Abort
SectionEnd

!ifdef TITAN_WORKLOAD_DRIVER
Section "Test workload driver files" TitanWorkload
  SetOutPath "$INSTDIR\Validation"
  ClearErrors
  File /oname=TitanWorkload.sys "${TITAN_WORKLOAD_DRIVER}"
  ${If} ${Errors}
    MessageBox MB_ICONEXCLAMATION "Setup could not copy the optional test workload driver." /SD IDOK
    SetErrorLevel 1603
    Abort
  ${EndIf}
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${TitanApplication} "Dashboard, collectors, Windows driver, profiling and validation tools."
  !insertmacro MUI_DESCRIPTION_TEXT ${TitanWorkload} "Copies the signed workload fixture to Validation. Test VM use."
!insertmacro MUI_FUNCTION_DESCRIPTION_END
!endif

Function un.onInit
  SetRegView 64
  StrCpy $INSTDIR "$PROGRAMFILES64\TITAN Kernel Observatory"
  SetShellVarContext all
FunctionEnd

Section "Uninstall"
  SetOutPath "$PROGRAMFILES64"
  nsExec::ExecToStack '"$INSTDIR\bin\TitanDriverSetup.exe" uninstall "$INSTDIR"'
  Pop $Result
  Pop $Details
  DetailPrint "$Details"
  ${If} $Result != "0"
  ${AndIf} $Result != "3010"
    MessageBox MB_ICONSTOP "TITAN could not finish removal.$\r$\n$Details" /SD IDOK
    SetErrorLevel 1603
    Abort
  ${EndIf}
  Delete "$SMPROGRAMS\TITAN Kernel Observatory.lnk"
  Delete "$SMPROGRAMS\TITAN Driver Profiling.lnk"
  DeleteRegKey HKLM "${PRODUCT_KEY}"
  !insertmacro CleanupProduct
  ${If} $Result == "3010"
    SetRebootFlag true
    SetErrorLevel 3010
  ${EndIf}
SectionEnd

