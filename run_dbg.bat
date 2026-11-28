@echo off
cd /d %~dp0
set QEMU=C:\Program Files\qemu\qemu-system-x86_64.exe
echo === WinDOS debug (monitor on 5810) ===
"%QEMU%" -m 512 ^
  -bios C:/Users/Administrator/Desktop/STORAGE/OVMF.fd ^
  -drive file=fat:rw:C:/Users/Administrator/Desktop/STORAGE/tolset/WinDOS/esp,format=raw,if=none,id=esp ^
  -device ide-hd,drive=esp,bootindex=1 ^
  -drive file=esp/memdisk.img,format=raw,if=none,id=md ^
  -device ide-hd,drive=md ^
  -serial file:dbg.log ^
  -monitor tcp:127.0.0.1:5810,server,nowait
echo.
echo === exited ===
pause
