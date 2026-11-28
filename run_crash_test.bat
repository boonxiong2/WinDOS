@echo off
cd /d %~dp0
set QEMU=C:\Program Files\qemu\qemu-system-x86_64.exe
echo === WinDOS crash blackbox test ===
echo Serial log: %~dp0bb.log
echo.
"%QEMU%" -m 512 ^
  -bios C:/Users/Administrator/Desktop/STORAGE/OVMF.fd ^
  -drive file=fat:rw:C:/Users/Administrator/Desktop/STORAGE/tolset/WinDOS/esp,format=raw,if=none,id=esp ^
  -device ide-hd,drive=esp,bootindex=1 ^
  -drive file=esp/memdisk.img,format=raw,if=none,id=md ^
  -device ide-hd,drive=md ^
  -serial file:bb.log
echo.
echo === QEMU exited. Log: %~dp0bb.log ===
pause
