# Debugging Shadows of the Empire on an original Xbox

Start by asking the console which XBE is running. On this setup the retail Xbox runs CerBIOS with an Xbox Debug Monitor (XBDM) at `10.0.0.231:731`. A Windows host builds the XBE with NXDK. The installed XDK utilities copy files and launch titles. Most debugging here uses **read-only observations of a running game**, its linker map, and captures written by the Xbox renderer. You can collect all three from a terminal.

## First contact from PowerShell

```powershell
Set-Location -LiteralPath 'C:\Programming\GitHub\!!ARCHIVED\N64Recomp'
Test-NetConnection 10.0.0.231 -Port 731 -InformationLevel Quiet
@'
import socket
with socket.create_connection(("10.0.0.231", 731), timeout=4) as sock:
    with sock.makefile("rwb", buffering=0) as wire:
        print(wire.readline().decode().strip())  # 201 greeting
        wire.write(b"xbeinfo running\r\n")
        reply = wire.readline().decode().strip()
        print(reply)
        if reply.startswith("202"):
            for line in wire:
                if line == b".\r\n":
                    break
                print(line.decode().strip())
'@ | python -B -
```

Record the returned path and timestamp. The console has one Shadows of the Empire installation at `E:\Games\SotE\default.xbe`. A TCP failure calls for checking the console address, connectivity and debug monitor. A successful greeting with an unexpected title means the connection works. Leave another person's session alone.

## Build, identify and launch a candidate

1. Work from the repository root. Keep temp, cache, profile and log destinations inside the checkout for each invoked tool. Use a fresh ignored directory such as `.local/xbox-debug/<run>/` for the evidence. The Xbox build script directs build temp to `build/xbox/tmp`.
2. With the generated game routines and staged assets already present, run `.\xbox\tools\build.ps1` for a code change. Use `-WithTexturePack` when the Xbox pack needs building. The linker emits **three matching files**: `build/xbox/disc/default.xbe`, `build/xbox/main.exe` (the Xbox link image used to produce the XBE), and `build/xbox/sote.map`. Gather live evidence before another build replaces the matching linker map. See the [build prerequisites](README.md#build-and-test).
3. Use the provisioned console installation for an authorized test. Back up any local fixtures and saves the test will change. Check the running title before replacing the XBE and verify each native command succeeds.

```powershell
$bin = 'C:\XDK\Xbox\Bin'
$console = '10.0.0.231'
$remote = 'xE:\Games\SotE\default.xbe'
$xbe = 'build/xbox/disc/default.xbe'
$run = '.local/xbox-debug/candidate-01'  # choose a new run name
New-Item -ItemType Directory -Path $run -ErrorAction Stop | Out-Null
& "$bin/xbcp.exe" /x $console /y $xbe $remote
if ($LASTEXITCODE) { throw 'Upload failed' }
& "$bin/xbcp.exe" /x $console $remote "$run/readback.bin"
if ($LASTEXITCODE) { throw 'Readback failed' }
if ((Get-FileHash $xbe).Hash -ne (Get-FileHash "$run/readback.bin").Hash) {
    throw 'XBE readback differs'
}
Remove-Item -LiteralPath "$run/readback.bin"
& "$bin/xbreboot.exe" /x $console $remote
if ($LASTEXITCODE) { throw 'Title launch failed' }
```

4. Repeat `xbeinfo running`. XDK copy and launch commands use the `xE:` prefix; XBDM reports `e:\games\...`. Match the running path and XBE timestamp before reading symbols. The readback hash identifies the file on disk; the title query identifies what actually booted. Run one target at a time, including Xemu. Restore the test directory's previous configuration and saves after the run.

## Read live state with the matching map

Read the four-byte little-endian XBE timestamp at file offset `0x114` in the deployed XBE. Compare it with `xbeinfo running`. The PE timestamp in the linked main.exe can differ by a second. Look up the absolute address beside `_sote_input_status` in the matching linker map. Send `getmem addr=0x<address> length=4` over the same XBDM connection as above, terminated with CRLF. After the `202` reply, concatenate the hex data lines through the terminating dot, decode the bytes and read one little-endian unsigned word. Sample again a second later. The first word is the input poll number. Use the field declarations in `xbox/src/` when decoding additional words.

**Guest addresses require one more step.** For a guest KSEG0 word, resolve `_rdram` in the map and read the four-byte pointer stored there. Add the guest offset to that pointer. For example, the blaster probe reads the word at `base + 0x13CE0C` and shifts right 16 to recover the story event at guest address `0x8013CE0E` in the word-swizzled memory. This is why treating an N64 address as a native Xbox address gives misleading results. The worked probe is in `.local/xbox-playtest/blaster/state.py`. Verify title identity separately before using it.

## Exercise and verify a gameplay path

For the existing ten-level hardware fixture, run `python -B xbox/tools/prepare_hardware_test.py --mode 720p-16x9`. It generates `xbox-test.cfg`, `xbox-input.txt` and `hwtest.cfg` in `build/xbox/retail-test/`. Copy the three into the installed title directory before launch. The game reads them beside its XBE through `D:\`. Scene jumps and button/stick samples run inside the title. Remove the fixture files and captured output, restore any prior saves, and relaunch the same XBE to return to physical-controller play.

Pull fresh `hardware.log`, `hardware.csv` and `eventNN.ppm` files with `xbcp` from the test directory to the run directory. Check that the log reached `sweep-ended` and that the target event and poll range match this run. The existing sweep collects events 03, 04, 06, 08, 14, 17, 20, 25, 26 and 29. Run the verifier against the downloaded evidence:

```powershell
python -B xbox/tools/verify_hardware_test.py $run --resolution 1280x720
```

For a single bug, decide what observation would distinguish the failure before launching. In Echo Base (event 4), the input poll establishes when the fixture fired, the player-shot counter establishes whether the game spawned a shot, and the Xbox framebuffer shows where it appeared relative to the blaster and HUD. Inspect the actual native image. A muzzle-alignment question needs the firing moment; a standing frame can establish the weapon model but leaves alignment open. The sweep saves half-resolution PPMs, so a 640×360 file can correspond to a 1280×720 framebuffer.

For audio, compare guest buffer completions and AC97 descriptor progress across the same interval. Audible quality on the analogue output needs a listening check. For frame pacing, measure intervals between front-buffer changes over vblanks. Use an instrumented run to locate a GPU wait or asset-read hitch and a separate timing run to measure the player's displayed frame rate. [Recorded retail measurements and their limits](VALIDATION.md)

## When using Xemu

Xemu runs the Xbox XBE and has a separate observation channel. The existing runner uses a repository-local configuration, disk overlay and EEPROM copy. Its loopback monitor reads mapped Xbox words with `x /4wx 0x<address>`. Use the emulator's native screenshot facility or the game's framebuffer output. Keep scripted input inside the game. Before each launch or retry, check for an existing instance and wait for it to exit. Bound the run and terminate only the instance started by the test. Report whether each result came from Xemu or the retail console. See the [emulator procedure](README.md) and [test runner](tools/test_xemu.py).
