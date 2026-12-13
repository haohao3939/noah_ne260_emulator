# Noah NE260 ARM926EJ-S Emulator v1.0

Self-contained C++20 ARM926EJ-S (ARMv5TE) emulator and UPG unpacker for the Noah NE260 (`A:/spring.bin`).

## Build

Requires `clang++` (C++20, tested with LLVM-MinGW 23.1.1):

```powershell
clang++ -std=c++20 -O2 -Wall -Wextra -static emu/unpack_upg.cpp -o emu/unpack_upg.exe
clang++ -std=c++20 -O3 -Wall -Wextra -static emu/main.cpp emu/arm_cpu.cpp emu/memory.cpp emu/mmio.cpp emu/display.cpp emu/vfs_hle.cpp emu/audio_hle.cpp emu/video_hle.cpp emu/fast_hle.cpp emu/logger.cpp -lgdi32 -luser32 -lwinmm -lole32 -lmfplat -lmfreadwrite -lmfuuid -o emu/ne260_emu.exe
```

## Usage

### 1. Unpack `NE260_prg.upg` and verify checksums

```powershell
.\emu\unpack_upg.exe NE260_prg.upg extracted
```

Extracts all 65 files into `extracted/A/` and `extracted/B/` (with GBK-to-UTF-16 filename conversion) and verifies all 63 entries in `B/NE260_ChkSum_ab.bin`.

### 2. Boot `spring.bin` (Live 320×240 Window or Headless Screenshot)

```powershell
# Live Win32 window (640x480, close window to exit):
.\emu\ne260_emu.exe

# Headless run with BMP screenshot export:
.\emu\ne260_emu.exe --headless --max-steps 30000000 --dump-fb emu/screen.bmp
```

Optional flags:
- `--bin <path>` — Firmware binary (default: `extracted\A\spring.bin`)
- `--max-steps <N>` — Max instructions (`0` = unlimited in GUI, `30000000` default in headless)
- `--headless` — Run without opening Win32 window
- `--scale <N>` — Window scale factor (default: `2` -> `640x480`)
- `--mips <N>` — GUI CPU speed limit in MIPS (default: `0` = unlimited; `--headless` is always unthrottled)
- `--dump-fb <path.bmp>` — Save final LCD framebuffer to BMP on exit
- `--dump-first-fb <bmp>` — Save first non-black LCD frame to BMP
- `--trace-mmio` — Print first 8 reads/writes of each MMIO register
- `--trace-fs` — Print verbose VFS reads/seeks/lengths
- `--drive-a <dir>` / `--drive-b <dir>` / `--drive-c <dir>` — Override host directories for `A:/`, `B:/`, `C:/`
- `--trace-pc <N>` — Print first `N` executed PCs
- `--timer-irq <N>` — Trigger System Timer IRQ every `N` steps (default: `10000`, `0` = off; 7:1 ratio of bit 17 OS timer to bit 16 HW scan)
- `--inject-touch <x,y>` — Headless test helper: inject a touch tap at `(x,y)` after the main menu renders
- `--no-fast-delay` — Do not skip busy-wait delay loops (`0x30049b8c`, `0x30049bbc`)
- `--chip-id <hex>` — BootROM chip ID at `0x00003934` (default: `2020200A`)
- `--dump-regs` — Dump CPU registers on exit
- `--log <path>` — Override log file path (default: `ne260_emu.log` next to `ne260_emu.exe`)
- `--no-log` — Disable writing the log file

## Milestone 1, 2A & 2B Findings (Verified)

- **Architecture**: ARM926EJ-S (ARMv5TE), loaded at SDRAM `0x30000000` (16 MB: `0x30000000..0x30FFFFFF`), internal SRAM at `0x40000000`.
- **BootROM Chip ID**: Physical `0x00003934` must be `0x2020200A` (AK3610) for `0x3004a5a4` to pass without printing `This is error chip`.
- **Delay Loops**: `0x30049b8c` (`mini_delay`) and `0x30049bbc` (`delay_ms`) can be fast-forwarded via HLE hooks; `0x3005c14c` is `printf`.
- **MMU**: Enabled by `spring.bin` at step `19355` (`pc=0x300002e0`, `ttbr=0x30ffc000`).
- **Host VFS HLE (`emu/vfs_hle.cpp`)**:
  - Hooks `FS_Init` (`0x3004297c`), `File_*` (`0x3006732c`, `0x30067844`, `0x30067870`, `0x300678b4`, `0x3006754c`, `0x30067918`, `0x300678e4`, `0x30067988`), `File_Stat` (`0x3006757c`), directory enumeration (`Fs_FindFirst` `0x30067a24`, `Fs_FindNext` `0x30067de0`, `Fs_FindClose` `0x3006750c`, `Fs_FindGetAttr` `0x30067e58`, `Fs_FindGetLen` `0x30067e8c`, `Fs_FindGetName` `0x30067ea0`, `Fs_FindGetModTime` `0x30067ff0`), directory management (`Fs_MkDir` `0x30068028`, `Fs_RmDir` `0x300680b8`, `Fs_IsDir` `0x30068150`), and disk space (`Fs_GetFreeSpace` `0x30067664`/`0x300676fc`/`0x30067794`).
  - Supports both UTF-16LE (`TCHAR*`) and GBK (`char*`) guest paths, with DOS/FAT wildcard matching (`*`, `*.*`, `?`).
  - Maps `A:/` -> `extracted/A/`, `B:/` -> `extracted/B/`, `C:/` -> `NE260点读机U盘出厂数据/` with a copy-on-write/delete/mkdir overlay in `emu_overlay/` so original files are never modified.
- **Discovered MMIO Registers**:
  - `0x20000014` / `0x20000018`: Anyka IRQ status / mask registers
  - `0x20010000..0x20010058`: Anyka LCD controller (`0x20010008 = 0x000f0140` = 320x240; `0x20010014 = 0x30cd317c` framebuffer address; `0x20010058` bit 3 = refresh complete)
  - `0x20060000` / `0x2006000c`: UART0 TX data / TX status
  - `0x20090000..0x20090068`: System / GPIO / Clock control registers
  - `0x20090114`: 30-bit hardware down-counter timer (bit 31 = enable, bit 30 = overflow flag)
  - `0x200d0000..0x200d0014`: RTC registers

## Boot Log Progression Achieved

```text
[UART] Chip Type: AK3610
[MMU] ENABLED at step=19355 pc=0x300002e0 ttbr=0x30ffc000
[UART] VME_Main
[UART] *** This is userware ***
[UART] ********This is AK3610L chip
[UART] enter MIDI_Init ok..........
[UART] ENTER _AK_MP3_Init
[UART] _AK_FLAC_Init.............
[UART] fs init mtd1 OK!
[UART] Reset1 LCD
[VFS OPEN] 'A:/NE260_AkResData.bin' mode=0 -> fd=1
[UART] Resource Init Successfully
[VFS OPEN] 'A:/NE260_BMPRESDATA.BIN' mode=0 -> fd=2
[VFS OPEN] 'A:/Startmusic.mp3' mode=0 -> fd=3
[UART] fs init mtd12 OK!
[VFS OPEN] 'A:/DynamicFont4_16.bin' mode=0 -> fd=5
[VFS OPEN] 'A:/DynamicFont4_12.bin' mode=0 -> fd=6
[VFS OPEN] 'A:/LangCodepage.bin' mode=0 -> fd=7
[VFS OPEN] 'A:/NE260_noahrom.bin' mode=0 -> fd=8
[VFS OPEN] 'A:/NE260_pngdata.bin' mode=0 -> fd=9
[UART] Nep_InitGlobal .. Nep_InitGlobal3
[UART] Init OK!
[UART] exit from vme_main()
```

## Milestone 3 Results (Verified)

- **Win32 LCD Display (`emu/display.cpp`)**: Renders RGB565 `320x240` framebuffer (`0x30cd317c`) in real time via GDI `StretchDIBits` and exports 24-bit BMP screenshots (`emu/screen.bmp`).
- **Verified Visual Output**: Booting `spring.bin` renders the real Noah NE260 splash screen (`Noah 诺亚舟™ 点读学习机 — 又见面了！ — 系统加载中...`) with crisp RGB565 colors (`76,599 / 76,800` non-black pixels) and advances into `SYSTER START EVENT` / `VME_SystemInit` / `touch_adc_init`.

## Milestone 4–6 Results (Verified)

- **FS Callback Table Fix**: Moved the `FS_Init` skip hook from `0x300428fc` to `0x3004297c` so `0x3025f664` populates the `0x3032f098` callback table (`malloc`/`free`/`printf`) before skipping NAND mount; also fixed RTC status register `0x200d0010` (`0x10` ready).
- **Calibration & Battery / External Power Bypass**:
  - Bypassed the blocking resistive ADC calibration wait (`0x3005e0c8` -> `0x3005e644`), and cleared `g_batlowflag` (`0x30d96fcf`) + `0x30010fe8`.
  - Hooked external DC power / charging status (`0x300485d8` -> return `1`) so the firmware runs as if plugged into external power even without AA batteries, cleanly disabling `AutoPowerOff` (`0x3001df88`), `BatWarn` (`0x3001e360`), and `LowBatPowerOff` (`0x30035a20`).
  - Added real-time `delay_ms` (`0x30049bbcu`), real-time 84 MHz (dynamic via `0x30d1f8f8`) `0x20090114` hardware timer, and hardware-accurate Timer 1 (`0x20090014` -> IRQ Bit 17, 1000 ms @ 84 MHz) & Timer 2 (`0x20090018` -> IRQ Bit 16, 5 ms @ 84 MHz) QPC scheduling plus idle `Sleep(1)` yield in GUI mode (`!headless`) so boot animations, scrolling text, popups, video/audio, and OS timers run at authentic hardware speed.
- **Verified Main Menu & Touchscreen Interaction**:
  - Boots cleanly through the loading bar into the **Noah NE260 Main Menu Desktop** (`英语学习`, `语文学习`, `数学学习`, `疯狂宝贝`, `课外辅导`, `轻松乐园`, `电子词典`, `系统工具`).
  - Verified `--inject-touch 200,185` (`1=DN`, `0=UP`, `2=MV` to `0x30003fbc`) highlights `电子词典` in `emu/screen_click.bmp`.
- **Host Audio HLE (`emu/audio_hle.cpp`)**:
  - Unlocks the GPIO-23 speaker-amp voltage check (`0x300ea594` -> return `1`) and hooks `_AKSD_PlayFromBuffer` (`0x3026b778`), `_AKSD_Play` (`0x3026c02c`), `_AKSD_Stop` (`0x3026c8ec`), `FCMP3_FeedLoop` (`0x300474d0`), and AVI/video streaming helpers (`0x30270378`, `0x302703c8`, `0x3026cf4c`, `0x3026cb6c`, `0x3026cc98`) to play MP3 / WAV / MIDI and AVI audio tracks via Win32 `winmm` MCI (`mciSendStringW`), automatically firing `0x30328b54` (`FCMP3_End`) and `0x30328b58` (`Fwl_AudioEnd`) on completion.
  - Decrypts the remaining `FCMP3_Play` file tail (matching `0x30047408` + `0x302be54c` XOR/encrypted modes) so full-song/LRC tracks such as `疯狂儿歌` play continuously without stopping early at 32 KB.
- **Host Video HLE (`emu/video_hle.cpp` + `emu/mmio.cpp`)**:
  - Unblocks the AK3610 hardware VDEC status register `0x20040034` (`0x1` = decode finished) so `VDEC_CheckFinish` (`0x3020c8f8`) never stalls on `##Playback: checking decoding finish##`.
  - Hooks `Fwl_DisplayYUV` (`0x3004e8f0`, `0x3004e87c`), `MOVIE_Close` (`0x3020ad30`), and `MOVIE_Seek` (`0x3020b28c`) to decode AVI (`DX50`/MPEG-4) frames via Windows Media Foundation (`MFCreateSourceReaderFromURL` -> `MFVideoFormat_RGB32`) directly into the guest RGB565 framebuffer and Win32 LCD display.
- **Interactive Controls (Win32 GUI Window)**:
  - **Mouse Left-Click / Drag**: Mapped to `touch_callback(type, x, y)` (`0x30003fbc`) in `0..319 x 0..239` coordinates (`1=DN`, `0=UP`, `2=MV`, rotation-compensated).
  - **Keyboard**: Arrow keys (`Up/Down/Left/Right`), `Enter`/`Space` (OK), `Esc`/`Backspace` (Back/Menu) mapped to `keypad_callback` (`0x30003b10`) using safe low SRAM (`0x0000f800`).
