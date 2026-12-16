# ring0-tui: terminal front end for SSH

## Intent

Check on a machine and act on what is found from a plain `ssh` session, with no RDP and
no GUI. The SSH account is always a local administrator, so the shell has a full token.

## Goals

- Four views: processes, memory, GPU, services.
- Actions: end a process; start, stop, restart a service. Each confirmed before it runs.
- Works in the Windows OpenSSH shell (ConPTY, VT sequences), any terminal size from 80x24 up.

## Non-goals

- The other ten views (cpu, disk, network, forensic, inference, events, tasks, devices,
  disks, power). A later pass may add some.
- Process icons, window actions, anything tied to the interactive desktop. The SSH
  session is not in it.
- Remote access of its own. SSH is the transport.

## Anti-goals

- Pulling Qt into the TUI. `ring0_core` is Qt-free and the TUI stays that way.
- Changing GUI behaviour or `ring0_core` semantics to suit the TUI.

## Approaches considered

1. Separate `ring0-tui.exe` on FTXUI, linking `ring0_core`. **Chosen.** One MIT
   dependency via FetchContent; layout, tables, input, resize and mouse come with it.
2. Separate exe with a hand-rolled VT renderer. No dependency, but diffing, scrolling,
   input parsing and resize all become ours to write and debug.
3. `--tui` flag on `ring0.exe`. Rejected: it is a WIN32-subsystem app with no console,
   would need to attach one under sshd, and would load Qt for nothing.

## Design

- Target `ring0-tui` (console subsystem), sources in `src/tui/`, links `ring0_core` and
  `ftxui::component`. FTXUI pinned to a release tag.
- A sampler thread runs the process, memory, GPU and ETW samplers once per second,
  same order as the GUI, and hands each Snapshot to the UI thread, which posts a redraw.
- Tab row: `1` processes, `2` memory, `3` gpu, `4` services. `q` quits. `?` shows keys.
- **Processes:** table of name, pid, cpu %, memory, disk, net, gpu %. Column sort with
  `s` / click on header, `/` filter by name, arrows and PgUp/PgDn move. `k` ends the
  selected process via `ring0::terminate_process` after a y/n prompt naming the process.
- **Memory:** in use / modified / standby / free as a stacked bar plus numbers, commit,
  a 60-second braille sparkline of in-use, DIMM temperatures when present.
- **GPU:** per adapter: engine utilisation bars, dedicated and shared VRAM, a
  sparkline of 3D utilisation, top processes by utilisation and by VRAM.
- **Services:** table from `services::enumerate` and `enumerate_status` (name, display
  name, state, start type, pid), refreshed every 2 s. `/` filters. `S` start, `T` stop,
  `R` restart, each confirmed; stop with running dependents lists them in the prompt.
  The result or error string shows in the status line.
- Status line: host name, uptime, sample age, and a warning when the token is not
  elevated, naming what goes empty.
- Installer: `ring0-tui.exe` ships beside `ring0.exe` and the install dir goes on the
  machine PATH so the SSH shell finds it. Signed the same way as `ring0.exe`.

## Left to the builder

- Exact column widths and colours (follow the GUI theme's accent where the terminal
  supports 24-bit colour, fall back to 16).
- How the sampler-thread handoff is wired (mutex-guarded shared_ptr swap is fine).
- Whether ETW startup failure is retried.
