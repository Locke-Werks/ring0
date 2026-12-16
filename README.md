<div align="center">

<img src="assets/ring0.ico" width="96" alt="ring0">

# ring0

**A task manager that shows what the machine is actually doing, drawn on the GPU.**

[![release](https://img.shields.io/github/v/release/Locke-Werks/ring0?style=flat-square&color=d6262a)](https://github.com/Locke-Werks/ring0/releases)
[![license](https://img.shields.io/badge/license-GPLv3-d6262a?style=flat-square)](LICENSE)
[![platform](https://img.shields.io/badge/platform-Windows%2011-d6262a?style=flat-square)](#requirements)

</div>

---

![ring0 cpu view](assets/screenshot.webp)

Fourteen views: processes, cpu, memory, disk, network, gpu, forensic, inference, services,
events, tasks, devices, disks, power. Every graph is a
scene-graph node with its own shaders; history scrolls at one constant speed, keyed
to sample timestamps rather than to when a sample happened to arrive.

## What it reads

- **Processes**: CPU, memory, disk and network per process (network and disk through
  a kernel ETW session), GPU utilisation and VRAM, signature status, icons.
- **CPU**: per-core load split user/kernel, a cores-by-time heat map, effective clock
  per core, package power, package and per-chiplet temperature.
- **Memory**: in use, modified, standby and free from the memory manager's own page
  lists, so the composition never double counts; DDR5 module temperatures.
- **Disk**: throughput, active time, drive temperature, mounted volumes, free space.
- **Network**: per adapter in bits per second, against link speed.
- **GPU**: utilisation per engine, adapter-wide VRAM, top processes by utilisation or
  by VRAM.
- **Forensic**: one process in depth. Identity, integrity, parent chain, loaded
  modules with signers, sockets, folded thread stacks, and plain findings (unsigned
  images or modules, binaries in user-writable folders, system binaries with the
  wrong parent).
- **Services**: every Win32 service with config, triggers in plain words, dependencies
  both ways, the busy service inside a shared svchost (thread service tags), 30 days of
  crash history from the System log, and signature findings. Start, stop with
  dependents, restart, pause, startup type, recovery actions, delete. Any process that
  hosts a service gets the same controls in its context menu.
- **Events**: every enabled channel merged into one stream with a live tail. Repeats
  fold into one row with a count, known noise is dimmed with the reason, crashes are
  correlated into stories, and each boot gets a ledger entry. Opens .evtx files from
  other machines; exports .evtx or JSON.
- **Tasks**: every scheduled task including hidden ones, the next seven days of runs and
  the last seven days of results, and persistence findings (unsigned or user-writable
  actions, encoded PowerShell, LOLBins). Run, end, enable, edit triggers, create,
  import and export XML. Turns on the Task Scheduler history log if it is off.
- **Devices**: the device tree by connection or by class, disconnected devices, problem
  codes in plain words, every property, resources, the driver stack with filters and
  signed driver files, live arrival and removal. Enable, disable, uninstall, update from
  an INF, roll back, and clean the driver store.
- **Disks**: every disk's layout, hidden and recovery partitions, health and wear
  counters. Create, format, delete, shrink, extend, letters and mount paths, online,
  offline, initialize, convert MBR/GPT, clean, and VHD(X) create, attach and detach.
  Destructive writes name what they will destroy; the system disk needs its number typed.
- **Power**: every plan setting including the 148 or so Windows hides, with a toggle to
  unhide each, AC and DC values, plan create, rename, delete, import and export, power
  mode, hibernate and fast startup, sleep states, wake timers and wake devices, what
  last woke the machine, what is keeping it awake, and battery health.

## What it changes

Both controls live on the cpu view.

- **Core evacuation.** Select cores (click, Ctrl+click, Shift+click, or drag a box),
  right-click, evacuate. Every process is steered off them with CPU Sets, falling back
  to affinity masks; processes started later are caught within a second. Protected
  processes refuse and are counted. The kernel still schedules interrupts and its own
  threads there, so this empties a core of ordinary work rather than taking it
  offline. At least one core always stays available. On SMT parts adjacent numbers
  are the two threads of one physical core; evacuate both to let the core sleep.
- **Power cap.** A slider from 40 W to uncapped. Once a second ring0 compares package
  power against the target and steps the active power plan: boost off first, then
  maximum processor state down in 5% steps to 30%. It is a feedback loop, not a
  firmware limit, so a sudden load can overshoot for a second. How low it reaches
  depends on the CPU; a Ryzen 9 7950X under all-core load bottoms out near 60-65 W.
  The label says when the lowest step is reached. Uncapped means full speed: dragging
  to uncapped, closing ring0, or reopening it after a crash writes 100% maximum
  processor state and boost on into the plan and leaves them there, whatever the plan
  held before. Switching plans while capped leaves the old plan at full speed and caps
  the new one. Needs a package power reading, so it is inert without PawnIO.

A crash while cores are evacuated leaves the moved processes off those cores until
they exit or the machine restarts.

CPU power, clocks and chiplet temperatures, and DDR5 temperatures, are read through
[PawnIO](https://pawnio.eu), a signed open-source driver. The installer offers it.
Without it those fields are absent and everything else works.

## Requirements

- Windows 11 24H2 (build 26100) or later, x64.
- sudo for Windows enabled in Inline mode. ring0 needs administrator rights for the
  kernel trace session and for other users' processes, and elevates itself through
  sudo rather than a manifest. If sudo is off, it says so and gives the fix:

      sudo config --enable normal

## Install

Download the installer from [releases](https://github.com/Locke-Werks/ring0/releases).
It checks the OS build and sudo before installing anything. Two options, both on by
default:

- **PawnIO driver**, for CPU and memory sensors. Unattended: `/O:pawnio=off`.
- **Use ring0 as the Task Manager**, so Ctrl+Shift+Esc, Ctrl+Alt+Del and the taskbar
  menu open ring0. This sets the Image File Execution Options `Debugger` value on
  `taskmgr.exe`, as Process Explorer does. EDR and antivirus products watch that key
  because malware abuses it, and may alert on or block the change. Uninstalling
  restores the stock Task Manager. Unattended: `/O:replace_taskmgr=off`.

## Build

Visual Studio 2022 (MSVC 14.44+), CMake 3.28+, Ninja, Qt 6.11 for msvc2022_64.

    cmake --preset msvc-release
    cmake --build --preset msvc-release
    cmake --install out/msvc-release --prefix dist

`CMakePresets.json` expects Qt at `C:\Qt\6.11.3\msvc2022_64`.

Set `RING0_ALLOW_UNELEVATED=1` to run without elevating while developing; sensors
that need admin are then empty.

## License

GPL-3.0-or-later. The bundled PawnIO modules in `assets/pawnio` are LGPL-2.1, see
`assets/pawnio/COPYING`.
