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
    ("P4C5", "esp32p4", "KSDIY ESP32-P4C5 screen board", "usb_reset", "default_reset",
     "SUCCESS. If the screen stays dark, press RST (or unplug and plug the USB cable)."),
]
NAMES = {"default_reset": "Standard reset", "usb_reset": "USB reset"}

TEMPLATE = r"""@echo off
setlocal
cd /d "%~dp0"
echo VOTOL Monitor{ed} - install on {title}
echo This ERASES the board (settings, logs).
py -3.11 --version
if errorlevel 1 goto nopy
py -3.11 -m pip install -q --disable-pip-version-check "esptool>=4.8.1,<5"
if errorlevel 1 goto failed
if not exist "{bin}" goto nofile
if not exist "tools\find_port.py" goto manual

rem ---- find the board's COM port by itself
set "PF=%TEMP%\votol_port_%RANDOM%.txt"
py -3.11 tools\find_port.py {chip} "%PF%"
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
py -3.11 -m esptool --chip {chip} --port "%VCOM%" --baud 460800 --before {r1} --after hard_reset --connect-attempts 2 %JOB%
if not errorlevel 1 goto ok

echo.
echo [2/3] {n2} into download mode...
py -3.11 -m esptool --chip {chip} --port "%VCOM%" --baud 460800 --before {r2} --after hard_reset --connect-attempts 2 %JOB%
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
py -3.11 tools\find_port.py {chip} "%PF%" --new
if errorlevel 1 goto askagain
set /p VCOM=<"%PF%"
del "%PF%" 2>nul
goto flash3
:askagain
set /p VCOM=Enter the COM port (Enter = %OLD%):
:flash3
echo Board port: %VCOM%
py -3.11 -m esptool --chip {chip} --port "%VCOM%" --baud 460800 --before no_reset --after hard_reset %JOB%
if errorlevel 1 goto failed

:ok
echo.
echo {success}
pause
exit /b 0
:nopy
echo Python 3.11 is not installed.
pause
exit /b 1
:nofile
echo {bin} not found next to this file.
pause
exit /b 1
:failed
echo FAILED. Close Arduino IDE / serial monitors / browser flasher tabs and try another USB cable or port.
pause
exit /b 1
"""


def main(argv):
    out = argv[1]
    rs = "--rs485" in argv
    here = os.path.dirname(os.path.abspath(__file__))
    os.makedirs(os.path.join(out, "tools"), exist_ok=True)
    with open(os.path.join(here, "find_port.py"), "rb") as f:
        open(os.path.join(out, "tools", "find_port.py"), "wb").write(f.read())
    for key, chip, title, r1, r2, ok in BOARDS:
        tag = key + ("_RS485" if rs else "")
        text = TEMPLATE.format(ed=" RS485 (EM-260+)" if rs else "", title=title, chip=chip,
                               bin="firmware\\VOTOL_%s_INSTALL.bin" % tag, r1=r1, r2=r2,
                               n1=NAMES[r1], n2=NAMES[r2], success=ok)
        text.encode("ascii")
        with open(os.path.join(out, "FLASH_%s_WINDOWS.bat" % tag), "w", newline="\r\n") as f:
            f.write(text)
        print("FLASH_%s_WINDOWS.bat" % tag)


if __name__ == "__main__":
    main(sys.argv)
