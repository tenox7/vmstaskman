# VMS Task Manager

The Windows NT 4 Task Manager layout, in the DECwindows XUI look, for VAX/VMS.

A clone of [Neozeed's NT 3.1 Task Manager](https://github.com/neozeed/nt31taskman) (NTPERF3X). That is a clone of the Windows NT Task Manager by [Dave Plummer](https://en.wikipedia.org/wiki/Dave_Plummer).

![Applications](applications.png)
![Processes](processes.png)
![Performance](performance.png)

| Page | Shows |
|---|---|
| Applications | Windows on the screen. Switch To, End Task, New Task |
| Processes | Name, PID, user, CPU, CPU time, memory, state, image. End Process, Set Priority (right click) |
| Performance | CPU and memory meters and history, page faults, I/O, page file, pool |

Runs on VAX/VMS 5.5-2 and 5.5-2H4 with DEC C and DECwindows XUI. Uses Xlib only. Colors follow the Session Manager (Customize, Window).

## Quick start

1. Build: `@VMSBUILD`
2. Run: `TASKMAN :== $dev:[dir]TASKMAN` then `TASKMAN`

Options: `-display`, `-geometry`, `-mono`.

## Build

- `@VMSBUILD` builds in `SYS$SYSDEVICE:[TASKMAN.WORK]` and copies `TASKMAN.EXE` back.
- Build on the VAX that runs it: the link takes VMS addresses from its `SYS$SYSTEM:SYS.STB`.
- Test on Linux without a VAX: `cc taskman.c fake.c -lX11`. fake.c gives test data.

## Files

| File | What |
|---|---|
| taskman.c | The window: menus, tabs, lists, graphs, dialogs |
| vms.c | VMS data: $GETJPI, $GETSYI, exec counters (SYS.STB) |
| fake.c | Test data for Linux |
| backend.h | The interface between them |
