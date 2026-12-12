# Codelab draft

A draft for [github.com/qnx/codelabs](https://github.com/qnx/codelabs), to be
submitted there as `markdown/resmgr-safe-hold/resmgr-safe-hold.md`.

**Lesson:** a QNX resource manager gives the right to run a machine to one open
file, and holds the machine when that file is closed for the last time,
including when the program that had it open was killed. It stands on its own:
no arm, no hardware, two small C files.

| File | What it is |
|---|---|
| `resmgr-safe-hold/resmgr-safe-hold.md` | The codelab, in the format of the codelabs repository |
| `resmgr-safe-hold/safehold.c` | The resource manager, complete. The codelab shows it in five pieces. |
| `resmgr-safe-hold/controller.c` | The client, complete |

The code blocks in the codelab are the two `.c` files, byte for byte. If you
change one, change the other.

## Status

- Both programs compile with `qcc` from QNX SDP 8.0 (GCC 12.2.0), for
  `gcc_ntox86_64` and `gcc_ntoaarch64le`, with `-Wall -Wextra` and no warnings.
  The code was taken back out of the codelab's code blocks for that build.
- **Not yet run on a QNX target.** The output shown in the codelab is what the
  code prints; every step still has to be done once on the target.
- Not yet rendered with `claat`.

## Before submitting

1. Do every step of the codelab on the QNX 8.0 target and correct anything that
   differs, in particular:
   - `echo run > /dev/machine` gives the RUNNING line and then the HELD line
   - a second `./controller` fails with `EBUSY`
   - `kill -9` of the controller gives the HELD line, and `cat` then shows
     `HELD, no controller`
   - `scp` to the home directory and running as `root` work as written on the
     image you use
2. Set `authors`, set `published` to the day of the pull request, and change
   `status` to `published`.
3. `categories` is `Resource Managers`, a label the site does not have yet. The
   repository asks for an existing topic where one fits; none of the current
   ones does, but the maintainers may prefer another.
4. Render it: `claat export -f html -o docs ./markdown/resmgr-safe-hold/resmgr-safe-hold.md`.
5. The pull request needs only the `.md` file. Add the `.c` files next to it if
   the maintainers want downloadable sources.
