# build.ps1 -- AstroDX native Switch loader build
#
# Toolchain: devkitPro devkitA64 r23 (gcc 13.2.0, ld 2.32) + **libnx 4.5.0** +
# switch-mesa 20.1.0 + SDL2 2.28.5, assembled into D:\devkitPro from the
# wii.leseratte10.de devkitPro archive (pkg.devkitpro.org is 403 here).
#
# libnx MUST stay at 4.5.0: 4.12 is built by the 2026 gcc/libnx CI and produces
# NROs that hard-fault during __libnx_init on HOS 23.0.1 with this compiler.
# Measured: libnx 4.12 + gcc 13.2 -> crash; libnx 4.5.0 + gcc 13.2 -> runs.
#
#   pwsh -File build.ps1            # -> astrodx_nx.nro
#
# Notes:
#  * link with g++ (mesa's GLSL compiler needs libstdc++) and -Wl,-z,notext,
#    without which ld 2.32 fails with "read-only segment has dynamic relocations".
#  * memcpy/memmove are NOT wrapped: wrapping them makes newlib's memmove branch
#    out of CONDBR19 range (relocation truncated to fit).

param(
    [string]$ProjectRoot = (Split-Path -Parent $MyInvocation.MyCommand.Path),
    [string]$Devkit = 'D:\devkitPro'
)

$ErrorActionPreference = 'Stop'
$env:DEVKITPRO = $Devkit
$env:DEVKITA64 = "$Devkit\devkitA64"

$gcc = "$Devkit\devkitA64\bin\aarch64-none-elf-gcc.exe"
$gpp = "$Devkit\devkitA64\bin\aarch64-none-elf-g++.exe"
$build = Join-Path $ProjectRoot 'build'
New-Item -ItemType Directory -Force $build | Out-Null

$ff = Join-Path $ProjectRoot 'third_party\ffmpeg\opt\devkitpro\portlibs\switch'
$arch = @('-march=armv8-a+crc+crypto', '-mtune=cortex-a57', '-mtp=soft')
$cflags = @('-c', '-g', '-O2', '-ffunction-sections', '-fPIE', '-D__SWITCH__', '-DLOAD_ADDRESS=0xC0000000',
    "-I$ProjectRoot\source", "-I$ff\include", "-I$Devkit\libnx\include",
    "-I$Devkit\portlibs\switch\include", "-I$Devkit\portlibs\switch\include\SDL2") + $arch

$objs = @()
Get-ChildItem "$ProjectRoot\source\*.c" | ForEach-Object {
    $o = Join-Path $build ($_.BaseName + '.o')
    & $gcc @cflags $_.FullName -o $o
    if ($LASTEXITCODE -ne 0) { throw "compile failed: $($_.Name)" }
    $objs += $o
}
Write-Host "compiled $($objs.Count) objects"

$wraps = @('-Wl,-z,notext', '-Wl,--wrap,free', '-Wl,--wrap,malloc', '-Wl,--wrap,memalign',
    '-Wl,--wrap,calloc', '-Wl,--wrap,realloc')
& $gpp "-specs=$ProjectRoot\notextrel.specs" -g @arch @wraps @objs -o "$ProjectRoot\astrodx_nx.elf" `
    "-L$ff\lib" "-L$Devkit\portlibs\switch\lib" "-L$Devkit\libnx\lib" `
    -lavformat -lavcodec -lswscale -lswresample -lavutil -ldav1d -lbz2 `
    -lSDL2 -lGLESv2 -lEGL -lglapi -ldrm_nouveau -lpng -lz -lnx -lm
if ($LASTEXITCODE -ne 0) { throw "link failed" }

# libstdc++ puts C++ RTTI/vtables in .rodata.*; those objects contain pointers,
# so they need dynamic relocations. libnx's stock switch.ld gathers .rodata into
# the R-only PT_LOAD, which makes ld emit DT_TEXTREL -- and an image carrying
# that flag never runs on this console (every build from 16:44 to 19:33 hung
# before executing a single instruction; reverting the layout fixed it).
# notextrel.specs points ld at switch_notextrel.ld, which keeps only the
# metadata in the read-only segment; strip_textrel.py then removes the (now
# false) DT_TEXTREL entry, because ld 2.4x writes no trailing DT_NULL and a
# plain in-place zero would truncate the array.
python "$ProjectRoot\strip_textrel.py" "$ProjectRoot\astrodx_nx.elf"
if ($LASTEXITCODE -ne 0) { throw "strip_textrel failed (refusing to ship a TEXTREL image)" }

# libnx 4.5.0 keeps its user TLS slots at TLS+0x108. FW 21.0.0 (this console runs
# 23.0.1) moved the kernel's thread_cpu_time into TLS+0x100..0x17F, so those slots
# get overwritten and pthread_getspecific() starts returning garbage -- which is
# exactly how SDL's per-thread error buffer blew up (ldr w1,[x0] with x0=0x5901e0
# inside SDL_TLSGet). Move the slot base to +0x180, as libnx >= 4.10.0 does.
python "$ProjectRoot\tls_abi_patch.py" "$ProjectRoot\astrodx_nx.elf"
if ($LASTEXITCODE -ne 0) { throw "tls_abi_patch failed (TLS slots would stay broken)" }

# Thread-exit TLS destructors. Engine threads carry a bionic TLS block in
# TPIDR_EL0 (install_bionic_tls), while the NRO's own C++ runtime expects its
# __thread variables there; the destructor therefore gets a sign-extended 32-bit
# garbage pointer and faults on thread teardown (observed: eh_globals_dtor,
# far=0xffffffe0d88219b4). Stubbing it leaks a few bytes per thread and keeps the
# process alive.
python "$ProjectRoot\stub_symbols.py" "$ProjectRoot\astrodx_nx.elf" _ZL15eh_globals_dtorPv
if ($LASTEXITCODE -ne 0) { throw "stub_symbols failed" }

& "$Devkit\devkitA64\bin\aarch64-none-elf-strip.exe" -s "$ProjectRoot\astrodx_nx.elf" -o "$ProjectRoot\astrodx_nx.stripped.elf"
$icon = Join-Path $ProjectRoot 'icon.jpg'
if (-not (Test-Path $icon)) { $icon = "$Devkit\libnx\default_icon.jpg" }
& "$Devkit\tools\bin\nacptool.exe" --create "AstroDX 2.2 Pad+" "AstroDX NX" "2.2.0-pad3.6" "$ProjectRoot\astrodx_nx.nacp"
& "$Devkit\tools\bin\elf2nro.exe" "$ProjectRoot\astrodx_nx.stripped.elf" "$ProjectRoot\astrodx_nx.nro" `
    "--icon=$icon" "--nacp=$ProjectRoot\astrodx_nx.nacp"
Write-Host "built $ProjectRoot\astrodx_nx.nro"
