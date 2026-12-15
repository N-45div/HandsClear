# QNX 8.0 Resource Manager Codelab: Safe Hold on Controller Crash

A standalone QNX 8.0 tutorial extracted from [Hands Clear](https://github.com/N-45div/HandsClear), written in the format of [github.com/qnx/codelabs](https://github.com/qnx/codelabs) (`markdown/resmgr-safe-hold/resmgr-safe-hold.md`).

**Lesson:** a QNX resource manager binds the right to run a machine to an open connection (OCB), and holds the machine safe the instant that connection closes for the last time — including when the controller crashes or is terminated with `kill -9`. It stands completely on its own: no robotic arm, no external hardware, two small C files.

| File | What it is |
|---|---|
| [resmgr-safe-hold/resmgr-safe-hold.md](resmgr-safe-hold/resmgr-safe-hold.md) | Complete step-by-step codelab in QNX Codelabs (`claat`) Markdown format |
| [resmgr-safe-hold/safehold.c](resmgr-safe-hold/safehold.c) | Complete QNX 8.0 resource manager (`/dev/machine`, ~170 lines) |
| [resmgr-safe-hold/controller.c](resmgr-safe-hold/controller.c) | Complete client controller (~25 lines) |

The code blocks inside `resmgr-safe-hold.md` match the two `.c` files byte-for-byte.

## Verification Status (Live QNX 8.0 Target)

- **Cross-compiled cleanly** with `qcc` from QNX SDP 8.0 (GCC 12) for both `gcc_ntox86_64` and `gcc_ntoaarch64le` with `-Wall -Wextra` and zero warnings.
- **Verified live on QNX Neutrino RTOS 8.0 (x86_64 QEMU target):**
  - Initial `cat /dev/machine` -> `HELD, no controller`
  - Transient `echo run > /dev/machine` -> `safehold` logs `machine RUNNING` then immediately `machine HELD: pid ... closed its connection`; `cat /dev/machine` stays `HELD, no controller`
  - Running first `./controller` -> `cat /dev/machine` reports `RUNNING, controller is pid <pid>`
  - Starting a second `./controller` while the first holds the lease -> rejected with `run: Resource busy` (`EBUSY`, exit code `1`)
  - Killing the active controller (`kill -9 <pid>`) -> kernel delivers final `close_ocb`, `safehold` logs `machine HELD: pid <pid> closed its connection`, and `cat /dev/machine` immediately reports `HELD, no controller`

### Captured QNX 8.0 Verification Transcript

```text
--- Step A: initial cat /dev/machine ---
HELD, no controller
--- Step B: echo run > /dev/machine (transient open/write/close) ---
HELD, no controller
--- Step C: start first controller ---
RUNNING, controller is pid 5029920
--- Step D: second controller must fail with EBUSY ---
ctl2 rc=1
run: Resource busy
--- Step E: kill -9 first controller (crash test) ---
HELD, no controller
--- safehold log ---
/dev/machine ready, machine HELD
machine RUNNING: pid 4964373 said run
machine HELD: pid 4964373 closed its connection
machine RUNNING: pid 5029920 said run
machine HELD: pid 5029920 closed its connection
```
