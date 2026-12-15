# Hands Clear on a secure QNX image

Hands Clear (internal package name: SurgBot) is a hackathon demonstrator, not a safety-rated system. This page says what
the operating system enforces on the secure image, what only our own code
enforces, and what nothing enforces. Every statement in the first section is a
line of `qnx/image/check.sh`, run on the image.

## The image

`SECURE=1 host/scripts/vm-create.sh` builds a second QEMU image (its own
directory and MAC address; the default image is not touched) with three
differences:

- **Boot into SurgBot.** The programs are in the boot image (`/proc/boot`).
  SLM, the system's launcher, starts them after the base services with no
  manual step (`qnx/image/snippets/slm.surgbot`), restarts one that dies, and
  stops and starts the whole stack: `slmctl "stop surgbot"`, `slmctl "start surgbot"`.
  When the driver is restarted, the monitor and telemetry are restarted with it.
- **A security policy, enforced by the kernel.** Each program runs under its own
  *type* and a user that is not root. A type has no rights except those the
  policy gives it, and that holds for root too.
- **Less in it.** One login (root, SSH key), no debug agent (qconn), no USB,
  and `/data` is mounted noexec.

| Program | Type | User | The policy gives it |
|---|---|---|---|
| devarm | `devarm_t` | 200 | the paths `/dev/surgarm` and `/dev/surgarm-cell`, with owner and mode set by the policy |
| cell | `cell_t` | 204 | the paths `/dev/cell` and `/dev/cell-camera`, `/dev/surgarm-cell`, the disk for the record of who is inside |
| diary | `diary_t` | 206 | the path `/dev/history`, the disk (its own directory `/data/history`), the driver and the keeper for reading only |
| vision (the camera AI) | `vision_t` | 205 | UDP sockets, writing reports to `/dev/cell-camera` |
| safetymon | `safetymon_t` | 201 | the arm driver, its name `surgbot_safety`, priority up to 70, starting the controller |
| armctl | `armctl_t` | 201 | the arm driver, the monitor's name, priority up to 70; the monitor starts it with `-C`, the two points of the block cycle |
| telemetry | `telemetry_t` | 201 | the arm driver (to stop the arm), `/dev/cell` (to pass sign-ins on), UDP sockets |
| aiload | `aiload_t` | 203 | the system log, locking its memory; reads `/surgbot-v5` (mode 640, 201:203) and writes only its own `/surgbot-ai` (mode 640, 203:201) |
| vcpu_spin | `vcpu_spin_t` | 202 | the system log |

The policy is two files in `qnx/image`: `surgbot.policy`, written by hand, for
the table above, and `platform.policy`, for the QNX services of this image,
which is the output of the SDP's policy generator and is specific to this QEMU
machine.

## Enforced by the operating system

Seen in `check.sh`: every line is the same probe program run **as root** under
one type. Under the types of the first group it is granted, so a refusal comes
from the type and not from the probe or from a file permission.

- Only `safetymon_t`, `armctl_t`, `telemetry_t` and `cell_t` can connect to the
  driver, and the cell keeper, as its own user, only to `/dev/surgarm-cell`. A root process of an AI type is refused, for reading and for writing. So is
  the root login shell.
- Only `devarm_t` can put itself on `/dev/surgarm`; it is refused another path
  (`/dev/surgarm2`).
- A root process of an AI type cannot start another program or take a priority
  above 63. `aiload_t` cannot open a network socket either; `vision_t` can, that
  is how the camera reports arrive.
- The camera AI can write to `/dev/cell-camera` and cannot open `/dev/cell`, the
  list of people. The first part of that is its type, the second part is its
  user (205): type `vision_t` running as root could open the list. The policy
  gives it no way to become root. That user shares no group with any other
  program, so it cannot open the shared memory either.
- Nobody but the cell keeper's user opens `/dev/surgarm-cell`, so neither the
  controller nor telemetry can say that the cell is clear.
- The real stack runs under these rules: each program has the type and user of
  the table, and the driver hears the controller, the monitor and the cell keeper.
- **Shared memory isolation.** `/surgbot-v5` belongs to the control user (201), group 203, mode `640`: `aiload` can read the requested worker count and is refused write access, so it cannot alter controller commands, flags, or PIDs. `aiload` writes only its own counters in `/surgbot-ai` (203:201, mode `640`, read-only to `telemetry`). The simulated plant lives in `/surgbot-sim` (200:200, mode `600`), private to `devarm`, so a restarted driver always keeps access and no other process can touch it. `vision` (205) cannot open any of the three.
- **The history.** The diary's user (206) may open `/dev/surgarm` and `/dev/cell` for
  reading, by an ACL on those two paths, and its only question there copies the last
  events and changes nothing. It is not in the control group (201): it is refused
  both devices for writing, and `/dev/surgarm-cell`, and the people record. Only
  `diary_t` can put itself on `/dev/history`; telemetry (and the operator) may read
  it. The AI types and the controller cannot open it, for reading or for writing,
  and cannot open the saved files in `/data/history` (mode 700, user 206). Not even
  root can write to `/dev/history`: the diary refuses every write. So: **only the
  diary writes the history. The AI and the controller cannot submit entries or edit
  the saved log.** They can still cause events, by what they do: a camera "hand"
  adds somebody unknown to the list, a killed controller is a lost connection.
  The checksum in the files is for finding damage, not for proving who wrote them.

## Enforced only by our code

- The rules inside devarm: one controller at a time, the safety lease, the
  freeze when a controller disconnects, read-only against read-write opens.
- What an event says. The driver and the keeper make their own events, where they
  happen, and each keeps only its last 64. The diary does not decide what they say,
  and it writes down only what the event knows: "gripper commanded closed", never
  "carrying"; "connection lost", never "died". Which names were on the list when a
  start was refused comes from the keeper's events by time, never from today's list.
- What a camera report means: that "clear" only takes away the camera's own veto,
  and that "hand" puts an unknown person on the list (`qnx/common/roster.c`).
- Who may sign out, the codes, and that "unknown" leaves only by an override from
  root on this machine (`qnx/cell/cell.c`). Codes travel over the local network
  as plain text. A sign-out names the visit it ends (its ID), so a late or repeated
  one cannot end a newer visit of the same name.
- The two copies of the record: the first is written and synced, then the second.
  Two copies that differ mean everybody on either; one that cannot be read means
  the names of the other, and "unknown".
- The start number: a press of START counts only with the number the driver shows
  for its present state, once.
- A hand counts as a person after about a quarter of a second of reports (300 ms,
  less what the two thinnings of the reports may cut off); a glimpse does not.
- The safety monitor: heartbeat, deadline count, hold and restart of armctl.
- The priorities the programs choose for themselves (see the next section).

## What the camera AI can and cannot do

Nothing written to `/dev/cell-camera` can lift a hold it did not set. A camera
report can set or lift only the camera's own veto, and can add "unknown" to the
list. So, compared with the same cell without a camera, the camera AI can only
remove movement; a wrong "clear" returns the cell to what it is without a
camera, never beyond. This is a statement about the camera path, not about the
network the AI's computer is on.

## Not covered

- **A disk that fails.** When a sign-in cannot be written down, the person is
  on the list and the arm is held, but the answer is an error. The keeper removes
  the first copy of the record and keeps the second, so a restarted keeper reads
  the names written before, and "unknown". If the disk has turned read-only, the
  first copy cannot be removed, and after a restart the list is the last one that
  was written. Only the answer "is inside" without an error is a promise. A
  sign-out counts once the second copy has its new name; if the last sync of the
  directory is lost after that, the person is back on the list, which is the safe side.
- **The camera's clock and lies.** The camera program cannot tell how old a picture
  is. Reports whose stamps run backwards, which only a lying camera AI sends, can
  push a hand report out of the queue in `vision`. Neither can sign anybody out or
  start the arm.
- **What the history cannot do.** It can miss events: if more than 64 happen between
  two looks (about 20 a second), or a program dies in the instant before the diary
  looked. When it knows, it writes "some events were missed". A source that restarts
  while the diary looks is a note too; one that restarted before is told by its own
  first event. A full or failing disk shows "NOT SAVED" and is tried again; the
  files have a fixed size, so the diary itself cannot fill the disk. Root is trusted:
  anybody with root on the controller can stop the diary or delete its files.
- **The network.** Anybody on the local network of the QNX machine can send
  "clear" reports and stop commands. They cannot start the real arm: its start
  button is wired to the arm board.

- **Priorities up to 63.** On QNX they need no privilege, so the policy does
  not keep an AI process below the controller (60); `check.sh` shows this as a
  gap. aiload asks for 10 of its own accord. The monitor (70) is out of reach
  and holds the arm when the controller is late. Closing it means lowering the
  system's limit for unprivileged priorities (a `procnto` option) and learning
  the base policy again; not done.
- **The operator is trusted.** Root over SSH may start a program under any
  SurgBot type (that is how `check.sh` works), stop the stack, and take people
  off the list. SLM is
  trusted too. A product would have no such login.
- **The boot chain.** Nothing verifies the image before it runs.
- **Real hardware.** The image was tested with the simulated arm only. The
  serial arm board (`devarm -s /dev/ser2`) needs rules that are not written,
  and other hardware needs its own `platform.policy`.
- `surgbot-status.sh` and `deploy.sh` are for the default image. Here, read
  the driver with `on -T telemetry_t cat /dev/surgarm`, and rebuild the image
  to change a program.

## Reproduce

From WSL, with the SDP in `~/qnx800` and the bridge up (`host/scripts/net-setup.sh`):

```
SECURE=1 host/scripts/vm-create.sh
(cd ~/surgbot-secvm && setsid nohup mkqnximage --run=-h >run.log 2>&1 </dev/null &)
grep 52:54:00:fb:0e:40 /var/lib/misc/dnsmasq-br0.leases     # newest line: its address
ssh root@ADDRESS /proc/boot/surgbot-check.sh                # ok/FAIL per access, exit 0 if all ok
ssh root@ADDRESS 'slay -s KILL -Q safetymon; sleep 4; pidin -f an_W | grep -E "safetymon|armctl"'
ssh root@ADDRESS 'slmctl "stop surgbot"; sleep 3; slmctl "start surgbot"'
```

`host/tests/pull_plug.sh` signs somebody in, kills the virtual machine abruptly
(`kill -9`, no shutdown) three times and checks that they are still on the list
after every boot, and that every entry the diary showed as saved (a refused start, each
sign-in) is in `/dev/history` afterwards, from before the restart, with the entry
numbers going on. The host stays up, so this does not test a disk that loses its
own cache.

`SECURE=1 SECPOL=open host/scripts/vm-create.sh` builds the same image in the
SDP's learning mode. Nothing is enforced there, and `check.sh` fails on every
refusal, which shows that it can fail. In that mode
`/dev/secpolgenerate/policy` lists what the two policy files do not yet allow:
that is how `platform.policy` was made and how to make it again.
