# Windows 0.9.8 audio thread crashes

Both reports stopped in guest thread 3, inside the same invocation path of `func_800120B0`. Each fault accessed the four-byte slot holding the MIPS return address. The reported access types correspond to opposite ends of that function.

| Issue | Action reported | Windows executable RVA | Guest instruction | Operation |
| --- | --- | --- | --- | --- |
| [#33](https://github.com/GTTeancum/SotE-Recomp/issues/33) | Unspecified | `0x1DE6E6` | `0x80012238`, `lw ra, 0x3C(sp)` | Restore the return address |
| [#37](https://github.com/GTTeancum/SotE-Recomp/issues/37) | Closing the window | `0x1DE39E` | `0x800120C8`, `sw ra, 0x3C(sp)` | Save the return address |

## How the addresses were identified

The Windows 0.9.8 ZIP matched the release SHA-256, `2c1a4cc3df67bfaf16137ff8b3895eed53f2597133bbce24c04679e3c33147e1`. Matching the return addresses to direct calls and unwind entries in that executable identifies its load address in each report. The executable's recompilation table maps those host functions back to guest code.

The executable itself has SHA-256 `15c38d5cbae3a1668cadb698bf07ddc33249372e365763e21d5db38536dc58eb`. Its function table places `func_800120B0` at RVA `0x1DE300`. The #37 instruction lies in that function's primary unwind range. The #33 instruction lies in a secondary range starting at `0x1DE6DB` whose unwind record chains to the same primary range. The November 26 handoff named `func_80011F04` as the faulting routine. Its table entry is at RVA `0x1DDE70`, further up the call chain.

Both stacks lead from `80017CC8 → 800BB7A0 → 800BB630 → 80011E0C → 80011F04 → 80006218 → 800123FC → 800120B0`. Thread 3 starts with a stack top of `0x801158A0`. Subtracting the thread bootstrap's 16 bytes and those eight functions' stack frames, then adding the return-address offset of `0x3C`, gives **`0x80115774`**. This is inside the game's guest RAM. In #37 the same prologue had already written two other words on that page before the return-address store failed.

## Shutdown defect and existing fix

In 0.9.8 the thread cleaner exited when the quit flag was set. It joined only workers already handed to it for cleanup. Joining the cleaner therefore left live guest workers unaccounted for. The runtime could then call `VirtualFree` on guest RAM while a worker was still executing translated code. This explains how an ordinary stack access could fault when the window closed.

The current runtime tracks every guest thread context, wakes parked workers during shutdown, unwinds guest message waits and joins the workers before freeing RAM. The Windows build applies this through [the cumulative runtime patch](../patches/0012-n64modernruntime-current.patch).

## Issue #33 disposition

**Keep #33 open.** The common stack and the release's guest-memory lifetime make the #37 shutdown race the leading explanation. The evidence confirms that the worker failed while reading its saved return address. It leaves open whether teardown had released the mapping or the worker calculated an invalid host address. A bad value *stored* in the return-address slot cannot explain this exception because the read itself failed before the guest could use the value. [Original report and maintainer follow-up](https://github.com/GTTeancum/SotE-Recomp/issues/33)

**Address check.** The eight guest frames consume `0x158` bytes. The expected offset into the host allocation is `0x115774`. Subtracting that offset from the reported host addresses gives the following results.

| Report | Host address in the exception record | Implied guest RAM allocation base |
| --- | --- | --- |
| #33 | `0x0000024F384A5774` | `0x0000024F38390000` |
| #37 | `0x000001A78B3B5774` | `0x000001A78B2A0000` |

Both inferred bases have the 64 KiB alignment measured on the Windows x64 validation host. This independently checks the low 16 bits of the expected offset against each report. Neither log records the actual allocation base, so the subtraction cannot establish the upper bits of the guest stack pointer or the page's mapping at the instant of the fault. [Windows allocation granularity](https://learn.microsoft.com/en-us/windows/win32/api/sysinfoapi/ns-sysinfoapi-system_info)

**Mapping lifetime.** The runtime pinned by 0.9.8 makes the first 512 MiB of guest RAM read/write at startup. Once the game is running, its release of that allocation follows the quit flag and thread cleanup. The same mapping spans level changes. With the expected stack pointer and RAM base, the release shutdown race explains exactly how this in-range read could fail. Confirming it for #33 requires evidence from the affected session, such as a dump showing the worker's registers, the mapping and the teardown thread. The reporter's last action would establish whether to pursue the close path or active play. [Release runtime allocation and teardown](https://github.com/N64Recomp/N64ModernRuntime/blob/ae1ffbb909d9f93c88c41830deb539f7feef5ed2/librecomp/src/recomp.cpp)

**The 2,150-second timing.** The last reported VI, 128,844, corresponds to about 2,147.4 seconds at 60 Hz. That is close to the signed 32-bit microsecond boundary of 2,147.483648 seconds. The guest audio scheduler stores the timestamp in two 32-bit words and compares them as an unsigned pair. An isolated check ran the generated `func_80011F04` with the release runtime's multiply and divide helpers, a controlled tick input, and a stubbed audio dispatch. All 200,001 successive timestamps from 100,000 microseconds before the boundary to 100,000 after it matched. It dispatched audio work on both sides and restored its guest stack on every call. The VI and launcher clocks alone cannot date the reported exception to that boundary.

A retained Windows development run crossed the reported duration in Echo Base after scripted transitions through Hoth, Ord Mantell and Skyhook. Its audio trace recorded buffer 43,133 at 2,150.080 seconds and buffer 43,530 at 2,169.864 seconds. It then logged `shutdown complete`. The executable's SHA-256 is `e6e69d61bf764e9ca43943d885290602ce17d360c5d47d16da02ee8f9381cbac`. This was a separate direct launch with SDL dummy audio. The retained logs establish audio queuing and shutdown for that run. They do not identify the reporter's level or last action. The logs are under `.local/confirm-open/windows-soak/`, and the isolated clock check is under `.local/issue33-37/clock-check/`.

## Windows diagnostics

The Windows window-close handler now writes the close request and VI count to the error log. On an unhandled exception, the game records whether the runtime has received a quit request. For an access violation it also queries the faulting address and records whether the page is free, reserved, or committed, with the protection flags for a committed page. The query describes the mapping at the time the handler runs.

A repeat report should include `logs/sote-latest-errors.log` from the affected session, the build, the level or menu, and the last action. The added fields are available in builds containing this diagnostic change.

## November 29 Windows verification

The Windows x64 Release build from the local working tree had executable SHA-256 `9460f511db8569782045c8f1e0c78661f0ddc9b57fbb4e91ba7e4c90b809`. Each direct launch invoked the normal Win32 close handler through the game's offscreen, process-local diagnostic. Each run logged the close request and `shutdown complete`, exited with code 0, and produced no native exception.

| When the window was closed | Elapsed | VI at close | Evidence |
| --- | ---: | ---: | --- |
| Startup | 7.27 s | 95 | Guest audio had begun queuing buffers. |
| Escape from Echo Base | 32.45 s | 1,800 | Native capture showed Dash in the icy hangar. The final second of stereo PCM contained non-silent audio. |
| Escape from Echo Base, extended session | 682.97 s | 40,800 | Event 4 remained active at close. The last audio trace recorded buffer 13,650 at 680.49 s of audio queuing. |
| Echo Base restart with the extended session's save | 27.70 s | 1,517 | The scripted route entered event 4 again with non-silent guest audio. The 512-byte EEPROM file matched the previous session byte for byte after exit. |

The test used the SDL dummy audio device and inspected game-produced samples and native frames. Physical playback, RecompLauncher, and the stock 0.9.8 window-close path remain unverified. The published executable lacks the process-local window-close hook. The reporter's 2,150-second session and last action in #33 remain unverified.

The ROM-free `guest_shutdown_harness` passed 20 consecutive Windows runs. It holds one worker inside its guest entry until a second, parked worker exits during shutdown. It checks that the next guest message poll unwinds and that both host threads have exited when the runtime's join returns. A configured Windows checkout can build and run the test with CMake and CTest.

```powershell
cmake --build build/runtime --config Release --target guest_shutdown_harness
ctest --test-dir build/runtime -C Release -R "^guest_shutdown_harness$" --output-on-failure
```

A separate check supplied synthetic exception records to the Windows logging code. It correctly reported both quit states and distinguished committed read/write memory, reserved memory, and a free address. Local logs and captures are under `.local/issue33-37/verification/`.
