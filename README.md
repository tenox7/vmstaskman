# VMS Task Manager

The Windows NT 4 Task Manager layout, in the DECwindows XUI look, for OpenVMS on VAX, Alpha and Itanium.

A clone of [Neozeed's NT 3.1 Task Manager](https://github.com/neozeed/nt31taskman) (NTPERF3X). That is a clone of the Windows NT Task Manager by [Dave Plummer](https://en.wikipedia.org/wiki/Dave_Plummer).

![Applications](applications.png)
![Processes](processes.png)
![Performance](performance.png)

| Page | Shows |
|---|---|
| Applications | Windows on the screen. Switch To, End Task, New Task |
| Processes | Name, PID, user, CPU, CPU time, memory, state, image. End Process, Set Priority (right click) |
| Performance | CPU and memory meters and history, page faults, I/O, page file, pool |

| CPU | Tested on | Desktop | File |
|---|---|---|---|
| VAX | VAX/VMS 5.5-2 to 7.3 | DECwindows XUI, Motif | `TASKMAN_VAX.EXE` |
| Alpha | OpenVMS 8.4 | CDE | `TASKMAN_AXP.EXE` |
| Itanium | OpenVMS 8.4 | CDE | `TASKMAN_I64.EXE` |

Uses Xlib only. Colors follow the Session Manager (Customize, Window).

![Motif on VAX/VMS 7.3](motif-vax.png)
![CDE on OpenVMS 8.4 Alpha](cde-alpha.png)

## Quick start

1. Download the file for your CPU from [Releases](https://github.com/tenox7/vmstaskman/releases). Copy it to VMS with FTP in binary mode.
2. Run: `TASKMAN :== $dev:[dir]TASKMAN_VAX` (or `TASKMAN_AXP`, `TASKMAN_I64`) then `TASKMAN`

Options: `-display`, `-geometry`, `-mono`.

## Build

- `@VMSBUILD` builds with DEC C or HP C in `SYS$SYSDEVICE:[TASKMAN.WORK]` and copies `TASKMAN.EXE` back.
- VAX: the .exe reads the exec addresses from `SYS$SYSTEM:SYS.STB` when it starts, so one .exe runs on all VAX/VMS versions. Link on the oldest VMS: an .exe linked on 5.5-2 runs on 7.3, but not the other way.
- Alpha and Itanium: CPU and memory come from `$GETRMI`.
- Test on Linux without a VAX: `cc taskman.c fake.c -lX11`. fake.c gives test data.

Written by Dave Clanker
