# Writes the FLASH_*_WINDOWS.bat scripts of a flash package (CRLF, ASCII).
#   python tools/flash/make_bat.py <package dir> [--rs485]
# The scripts find the board's COM port by themselves (tools\find_port.py); typing the
# port is only the fallback when nothing is found.
import os, sys

BOARDS = [
    # file key, chip, title, first reset, second reset, success line
    ("CYD35", "esp32", "ESP32-3248S035 (CYD 3.5 inch)", "default_reset", "usb_reset",
     "SUCCESS. Touch the 4 corner arrows to calibrate the screen."),
    ("S3", "esp32s3", "ESP32-S3 board without screen", "usb_reset", "default_reset",
     "SUCCESS. If nothing happens, press RST (or unplug and plug the USB cable)."),
    ("S3_40", "esp32s3", "ESP32-S3 4.0\" screen board (ES3C40P, 16 MB)", "usb_reset", "default_reset",
     "SUCCESS. If the screen stays dark, press RST (or unplug and plug the USB cable)."),
    ("WSCAN", "esp32s3", "Waveshare ESP32-S3-RS485-CAN (VOTOL CAN listener)", "usb_reset", "default_reset",
     "SUCCESS. Unplug USB, connect CAN H/L and the 12V supply, then open the VOTOL-XXXX Wi-Fi."),
    ("S3CAN", "esp32s3", "ESP32-S3 DevKitC-1 N16R8 + CAN module", "usb_reset", "default_reset",
     "SUCCESS. Connect the CAN module (GPIO15/16) and the controller's CAN H/L, then open the VOTOL-XXXX Wi-Fi."),
    ("P4C5", "esp32p4", "KSDIY ESP32-P4C5 screen board", "usb_reset", "default_reset",
     "SUCCESS. If the screen stays dark, press RST (or unplug and plug the USB cable)."),
]
NAMES = {"default_reset": "Standard reset", "usb_reset": "USB reset"}

FINDPY = r"""rem ---- Python: a Python 3 that really runs (a test print), else install Python 3.11 (winget, no admin)
set "PYEXE="
set "PYARG="
set "PYHOME=%LOCALAPPDATA%\Programs\Python\Python311\python.exe"
call :trypy py -3.11 && goto havepy
call :trypy py -3 && goto havepy
call :trypy python && goto havepy
call :trypy "%PYHOME%" && goto havepy
for /d %%d in ("%LOCALAPPDATA%\Programs\Python\Python3*") do call :trypy "%%d\python.exe" && goto havepy
echo.
echo Python is not working on this computer. Installing Python 3.11 now (one time, 1-3 minutes)...
winget --version >nul 2>&1
if errorlevel 1 goto nopy
winget install -e --id Python.Python.3.11 --scope user --silent --force --accept-package-agreements --accept-source-agreements
call :trypy "%PYHOME%" && goto havepy
goto nopy
:trypy
set "PYTEST="
for /f "delims=" %%v in ('call "%~1" %~2 -c "print(4242)" 2^>nul') do set "PYTEST=%%v"
if not "%PYTEST%"=="4242" exit /b 1
set "PYEXE=%~1"
set "PYARG=%~2"
exit /b 0
:havepy
echo Python: %PYEXE% %PYARG%
"%PYEXE%" %PYARG% -m pip install -q --disable-pip-version-check "esptool>=4.8.1,<5"
if errorlevel 1 goto nopip
"""

TEMPLATE = r"""@echo off
setlocal
cd /d "%~dp0"
echo VOTOL Monitor{ed} - install on {title}
echo This ERASES the board (settings, logs).
{findpy}if not exist "{bin}" goto nofile
if not exist "tools\find_port.py" goto manual

rem ---- find the board's COM port by itself
set "PF=%TEMP%\votol_port_%RANDOM%.txt"
"%PYEXE%" %PYARG% tools\find_port.py {chip} "%PF%"
if errorlevel 1 goto manual
set /p VCOM=<"%PF%"
del "%PF%" 2>nul
goto haveport
:manual
set /p VCOM=Enter COM port (e.g. COM7):
:haveport
if not defined VCOM exit /b 1
echo Board port: %VCOM%
rem erase + write in ONE connection: no reset in between (the chip's own USB port drops on reset)
set JOB=write_flash --erase-all 0x0 "{bin}"

echo.
echo [1/3] {n1} into download mode...
"%PYEXE%" %PYARG% -m esptool --chip {chip} --port "%VCOM%" --baud 460800 --before {r1} --after hard_reset --connect-attempts 2 %JOB%
if not errorlevel 1 goto ok

echo.
echo [2/3] {n2} into download mode...
"%PYEXE%" %PYARG% -m esptool --chip {chip} --port "%VCOM%" --baud 460800 --before {r2} --after hard_reset --connect-attempts 2 %JOB%
if not errorlevel 1 goto ok

echo.
echo ===================================================================
echo [3/3] Put the board in download mode by hand:
echo    1. Unplug the USB cable
echo    2. Hold the BOOT button
echo    3. Plug the USB cable back in (keep holding BOOT)
echo    4. Release BOOT  - the screen stays dark, that is normal
echo    The new COM port is found by itself.
echo ===================================================================
set "OLD=%VCOM%"
set "PF=%TEMP%\votol_port_%RANDOM%.txt"
"%PYEXE%" %PYARG% tools\find_port.py {chip} "%PF%" --new
if errorlevel 1 goto askagain
set /p VCOM=<"%PF%"
del "%PF%" 2>nul
goto flash3
:askagain
set /p VCOM=Enter the COM port (Enter = %OLD%):
:flash3
echo Board port: %VCOM%
"%PYEXE%" %PYARG% -m esptool --chip {chip} --port "%VCOM%" --baud 460800 --before no_reset --after hard_reset %JOB%
if errorlevel 1 goto failed

:ok
echo.
echo {success}
pause
exit /b 0
:nopy
echo Could not install Python by itself. Opening the download page:
echo install Python 3.11 (tick "Add python.exe to PATH"), then run this file again.
start "" "https://www.python.org/downloads/release/python-3119/"
pause
exit /b 1
:nofile
echo {bin} not found next to this file.
pause
exit /b 1
:nopip
echo Could not install esptool with pip: the computer needs internet for this step.
pause
exit /b 1
:failed
echo FAILED. Close Arduino IDE / serial monitors / browser flasher tabs and try another USB cable or port.
pause
exit /b 1
"""


LOG = r"""@echo off
setlocal
cd /d "%~dp0"
echo VOTOL Monitor - record the start-up messages of the board (40 seconds)
echo Plug in BOTH USB-C ports of the board if you can (two COM numbers in Device Manager).
""" + FINDPY + r"""set /p VCOM=Enter COM port(s), separated by a space (e.g. COM26 COM25): 
if not defined VCOM exit /b 1
echo The board restarts by itself now. If nothing appears, press RST once.
"%PYEXE%" %PYARG% tools\serial_log.py %VCOM%
echo.
echo Send the file p4_log.txt from this folder.
pause
exit /b 0
:nopy
echo Python is not installed: run one of the FLASH_*.bat files first (it installs Python).
pause
exit /b 1
:nopip
echo Could not install the tools with pip: the computer needs internet for this step.
pause
exit /b 1
:failed
pause
exit /b 1
"""


def main(argv):
    out = argv[1]
    rs = "--rs485" in argv
    only = argv[argv.index("--only") + 1].split(",") if "--only" in argv else ["CYD35", "S3", "S3_40", "P4C5"]
    here = os.path.dirname(os.path.abspath(__file__))
    os.makedirs(os.path.join(out, "tools"), exist_ok=True)
    with open(os.path.join(here, "find_port.py"), "rb") as f:
        open(os.path.join(out, "tools", "find_port.py"), "wb").write(f.read())
    for key, chip, title, r1, r2, ok in BOARDS:
        if key not in only:
            continue
        tag = key + ("_RS485" if rs else "")
        text = TEMPLATE.format(findpy=FINDPY, ed=" RS485 (EM-260+)" if rs else "", title=title, chip=chip,
                               bin="firmware\\VOTOL_%s_INSTALL.bin" % tag, r1=r1, r2=r2,
                               n1=NAMES[r1], n2=NAMES[r2], success=ok)
        text.encode("ascii")
        with open(os.path.join(out, "FLASH_%s_WINDOWS.bat" % tag), "w", newline="\r\n") as f:
            f.write(text)
        print("FLASH_%s_WINDOWS.bat" % tag)
    with open(os.path.join(out, "LOG_WINDOWS.bat"), "w", newline="\r\n") as f:
        f.write(LOG)


if __name__ == "__main__":
    main(sys.argv)
