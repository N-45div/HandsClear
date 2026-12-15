id: resmgr-safe-hold
title: Hold a Machine Safe When Its Controller Dies, with a QNX Resource Manager
summary: Write a small QNX 8.0 resource manager that lets one program run a machine, and puts the machine in a safe state when that program closes its connection, exits, crashes or is killed.
categories: Resource Managers
tags: intermediate
platforms: QEMU
published: 2026-12-15
featured: false
status: published
authors: Divij
feedback_link: https://github.com/N-45div/HandsClear/issues

# Hold a Machine Safe When Its Controller Dies, with a QNX Resource Manager

## Overview
Duration: 2:00

A program that moves a machine can end at any moment: a bug, a failed assertion, an operator's `kill -9`. The code that was supposed to stop the machine cleanly is inside the process that has just gone, so it does not run.

On QNX the fix belongs in the driver. A driver is usually a **resource manager**, a process that owns a path such as `/dev/machine`, and a resource manager is told when a client's open file is closed for the last time. That includes the case where the client died and the operating system did the closing.

In this codelab you write `safehold`, a resource manager of about 170 lines, and a controller program of about 25. The machine is pretend, a single `RUNNING` / `HELD` state, so you need no hardware.

### What you will learn

* How a resource manager takes over `read()`, `write()` and the last close of an open file
* How to tie a right ("this program may run the machine") to an open file and not to a process ID
* What the resource manager sees when its client is killed
* What this technique does not cover

### What you will need

* QNX SDP 8.0 on your development host, with its environment set up so that `qcc` is on your `PATH`. A free non-commercial licence is available at [https://www.qnx.com/getqnx](https://www.qnx.com/getqnx).
* A QNX 8.0 target that you can reach with `ssh` and log in to as `root`: a QEMU virtual machine or a board such as the Raspberry Pi 5. The other codelabs on this site show how to set one up.
* Some C. No earlier experience with resource managers is needed.

---

## The idea
Duration: 3:00

When a client calls `open("/dev/machine", ...)`, the resource manager library creates an **open control block** (OCB): the resource manager's record of that one open file. Every later `read()`, `write()` or `devctl()` on the file descriptor arrives at the resource manager together with a pointer to that OCB.

The OCB lives until the last file descriptor that refers to it is closed. Then the library calls the resource manager's `close_ocb` handler. The client does not have to call `close()` for this to happen. When a process ends, for whatever reason, the operating system closes its connections, and the library turns that into the same `close_ocb` call.

That gives you a lease:

```
controller process                      safehold (resource manager)

fd = open("/dev/machine")      ---->    a new OCB
write(fd, "run")               ---->    controller = that OCB    machine RUNNING
   ...
   killed
(the OS closes fd)             ---->    close_ocb(that OCB)      machine HELD
```

The right to run the machine belongs to the open file. It ends when the open file ends, and the resource manager, a different process from the one that failed, is the one that acts on it.

---

## The machine and its state
Duration: 3:00

Create a directory for the lab and start a file called `safehold.c` with this:

```c
/*
 * safehold.c - a QNX resource manager that owns a machine: /dev/machine
 *
 *   cat /dev/machine      shows the machine's state
 *   write "run"           the writer becomes the controller, the machine runs
 *   write "stop"          the machine is held
 *
 * The machine runs only while the controller keeps /dev/machine open. When
 * the controller's open file is closed for the last time, the machine is
 * held. It does not matter how that happened: close(), exit(), a crash or
 * kill -9.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/stat.h>

#define DEV_PATH "/dev/machine"

static iofunc_ocb_t *controller;      /* the open file that may run the machine */
static pid_t         controller_pid;
static int           running;

/* The only place that touches the machine. A real driver switches its
 * outputs here. */
static void machine_set(int run, pid_t pid, const char *why)
{
    running = run;
    printf("machine %s: pid %d %s\n", run ? "RUNNING" : "HELD", (int)pid, why);
}
```

Three variables hold everything:

* `controller` is the OCB of the client that was allowed to run the machine, or `NULL`.
* `controller_pid` is that client's process ID. It is kept only for messages.
* `running` is the machine.

`machine_set()` is where a real driver would switch a relay, write a register or send a frame. Keeping it in one function means that every path that holds the machine goes through the same few lines.

> aside positive
>
> Include `<sys/iofunc.h>` before `<sys/dispatch.h>`. The first one defines the OCB type that the handler prototypes in the second one use.

---

## Reading the state
Duration: 4:00

Add the `read()` handler. It lets you see the state with nothing more than `cat /dev/machine`.

```c
/* read(): one line of state for each open, so that "cat" works. */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    static char text[80];

    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->offset != 0) {                 /* this open has had its line: end of file */
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }

    int len;
    if (controller == NULL) {
        len = snprintf(text, sizeof(text), "HELD, no controller\n");
    } else {
        len = snprintf(text, sizeof(text), "%s, controller is pid %d\n",
                       running ? "RUNNING" : "HELD", (int)controller_pid);
    }
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes > (size_t)len) {
        nbytes = (size_t)len;
    }
    SETIOV(ctp->iov, text, nbytes);
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset = len;
    return _RESMGR_NPARTS(1);
}
```

What it does:

* `iofunc_read_verify()` checks that the client opened the file for reading.
* The handler answers each open file once with one line of text, and remembers that in `ocb->offset`. The next `read()` on the same open file returns 0 bytes, which `cat` takes as the end of the file.
* `SETIOV()` and `_RESMGR_NPARTS(1)` tell the library to reply to the client with that buffer. The library sends the reply after the handler returns.

`text` can be a `static` buffer because this resource manager has one thread and handles one message at a time. You will see that in `main()`.

---

## Run and stop
Duration: 5:00

Now the `write()` handler, which takes two commands as text: `run` and `stop`.

```c
/* write(): the commands "run" and "stop". */
static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;                      /* e.g. not opened for writing */
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    char   word[16] = "";
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    size_t n = nbytes < sizeof(word) - 1 ? nbytes : sizeof(word) - 1;
    if (resmgr_msgget(ctp, word, n, sizeof(msg->i)) == -1) {
        return errno;
    }
    word[strcspn(word, "\r\n")] = '\0';

    if (strcmp(word, "run") == 0) {
        if (controller != NULL && controller != ocb) {
            return EBUSY;                   /* one controller at a time */
        }
        controller = ocb;                   /* the open file, not the process */
        controller_pid = ctp->info.pid;
        machine_set(1, controller_pid, "said run");
    } else if (strcmp(word, "stop") == 0) {
        if (running) {
            machine_set(0, ctp->info.pid, "said stop");
        }
    } else {
        return EINVAL;
    }
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return _RESMGR_NPARTS(0);
}
```

The interesting lines are in the `run` branch:

* `controller = ocb` records **which open file** asked to run the machine. A process ID would be a weaker key: a process can open the device twice, and a process ID can be used again by a later process. The OCB is exactly the thing whose end the library reports.
* A second open file that says `run` while the first is still open gets `EBUSY`. One controller at a time.
* `ctp->info.pid` is the process ID of the client that sent this message. It is saved now because the close, when it comes, may not come from the client at all.

`stop` is accepted from any client that opened the device for writing. Stopping is always allowed; only running is a right.

`resmgr_msgget()` copies the bytes that follow the message header, which is where the client's data is. The handler looks at no more than 15 of them and cuts the word at the newline that `echo` adds.

---

## The last close
Duration: 4:00

This is the handler the codelab is about.

```c
/* Called when an open file is closed for the last time, also when the
 * kernel did the closing because the client died. */
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    if (ocb == controller) {
        if (running) {
            machine_set(0, controller_pid, "closed its connection");
        }
        controller = NULL;
        controller_pid = 0;
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}
```

The library calls `close_ocb` once for an open file, when the last file descriptor that refers to it has been closed. If that open file was the controller's, the machine is held and the right is given up, so that another program can ask for it.

Two details matter:

* **Do the safe thing first, then tidy up.** `machine_set(0, ...)` comes before anything else.
* **There is no client to talk to.** This call does not belong to a message from the client, which may no longer exist. So the handler does not look in `ctp` for a process ID; it uses the one saved at `run`. It ends by calling `iofunc_close_ocb_default()`, which frees the OCB.

---

## Attaching to /dev/machine
Duration: 4:00

Finish the file with `main()`.

```c
int main(void)
{
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t      io_funcs;
    static iofunc_attr_t          attr;

    setvbuf(stdout, NULL, _IOLBF, 0);

    dispatch_t *dpp = dispatch_create_channel(-1, DISPATCH_FLAG_NOLOCK);
    if (dpp == NULL) {
        perror("dispatch_create_channel");
        return EXIT_FAILURE;
    }

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    /* Start from the library's defaults, then take over three handlers. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.read64 = io_read;
    io_funcs.write = io_write;
    io_funcs.write64 = io_write;
    io_funcs.close_ocb = io_close_ocb;

    /* 0666 keeps the lab simple. On a product, give write access only to
     * the user or group that is allowed to run the machine. */
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, DEV_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " DEV_PATH);
        return EXIT_FAILURE;
    }

    resmgr_context_t *ctp = resmgr_context_alloc(dpp);
    if (ctp == NULL) {
        perror("resmgr_context_alloc");
        return EXIT_FAILURE;
    }

    printf("%s ready, machine HELD\n", DEV_PATH);

    /* One thread, one message at a time: the handlers need no locks. */
    for (;;) {
        if (resmgr_block(ctp) == NULL) {
            perror("resmgr_block");
            return EXIT_FAILURE;
        }
        resmgr_handler(ctp);
    }
}
```

Step by step:

* `dispatch_create_channel()` creates the channel that client messages arrive on.
* `iofunc_func_init()` fills two tables with the library's default handlers. Those defaults already make `open()`, `close()`, `stat()` and the rest behave as for an ordinary file. You then replace only the entries you care about. `read64` and `write64` are the entries for the large-size forms of the same two messages, so they get the same handlers.
* `iofunc_attr_init()` sets the type and permissions that `ls -l /dev/machine` will show.
* `resmgr_attach()` puts `/dev/machine` in the pathname space. From here on, any process that opens that path is connected to this program.
* The loop at the end receives one message, handles it, and goes round again. There is one thread, so two handlers never run at the same time and the three variables need no lock.

---

## Build it and try it from the shell
Duration: 5:00

On your development host, in the directory with `safehold.c`:

```bash
qcc -Vgcc_ntox86_64 -Wall -Wextra -o safehold safehold.c
```

For an ARM target such as the Raspberry Pi 5, use `-Vgcc_ntoaarch64le` instead. Both programs in this codelab compile for both targets with no warnings, using `qcc` from QNX SDP 8.0 (GCC 12).

Copy the program to your home directory on the target:

```bash
scp safehold root@<target-ip>:
```

Log in to the target as `root`, which has the privileges needed to attach a path under `/dev`, and start the resource manager in the background:

```bash
./safehold &
```

It prints:

```
/dev/machine ready, machine HELD
```

Ask it for its state:

```bash
cat /dev/machine
```

```
HELD, no controller
```

Now tell the machine to run, from the shell:

```bash
echo run > /dev/machine
```

`safehold` prints two lines, one straight after the other. The process ID will be different on your system:

```
machine RUNNING: pid 1234 said run
machine HELD: pid 1234 closed its connection
```

That is the lease at work. The shell opened `/dev/machine`, wrote `run`, and closed the file again as soon as `echo` had finished. The machine ran for exactly as long as the file was open. To keep it running, a program has to keep the file open, which is what a controller does.

---

## A controller
Duration: 4:00

On your development host, create `controller.c`:

```c
/*
 * controller.c - stands in for the program that runs the machine.
 *
 * It opens /dev/machine, says "run" and then keeps the file open. It has no
 * clean-up code at all: holding the machine when this process ends is the
 * resource manager's job.
 */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(void)
{
    int fd = open("/dev/machine", O_WRONLY | O_CLOEXEC);
    if (fd == -1) {
        perror("open /dev/machine");
        return 1;
    }
    if (write(fd, "run\n", 4) == -1) {
        perror("run");
        return 1;
    }
    printf("controller: pid %d is running the machine\n", (int)getpid());
    for (;;) {
        pause();            /* a real controller does its work here */
    }
}
```

Notice what is missing: there is no signal handler, no `atexit()` function, no code at all for stopping the machine. Build it and copy it to the target:

```bash
qcc -Vgcc_ntox86_64 -Wall -Wextra -o controller controller.c
scp controller root@<target-ip>:
```

On the target, with `safehold` still running, start it in the background:

```bash
./controller &
```

```
machine RUNNING: pid 5678 said run
controller: pid 5678 is running the machine
```

```bash
cat /dev/machine
```

```
RUNNING, controller is pid 5678
```

Try to start a second controller:

```bash
./controller
```

It fails at `write()` with the error `EBUSY` and exits. The first one still has the right.

---

## Kill it
Duration: 3:00

Now end the controller in the way that gives it no chance to clean up. Use the process ID it printed:

```bash
kill -9 5678
```

`safehold` prints:

```
machine HELD: pid 5678 closed its connection
```

and the state agrees:

```bash
cat /dev/machine
```

```
HELD, no controller
```

The controller never called `close()`. It was given no chance to run any more code. The operating system closed its file descriptors for it, the resource manager library turned that into a `close_ocb` call, and the handler held the machine.

Some more things to try:

* Start `./controller` in the foreground and press Ctrl+C.
* Start `./controller &`, then `echo stop > /dev/machine`, then `cat /dev/machine`. The machine is held, and the controller still has its right.
* Start `./controller &` again after the kill. It gets the right, because the handler gave it up.

---

## Things to know before you rely on this
Duration: 4:00

### An open file can have more than one owner

`close_ocb` is called when the **last** file descriptor for an open file is closed. If the controller duplicates the descriptor, or starts a child process that inherits it, the open file lives on until every copy is closed. A child that outlives a dead controller would keep the machine running.

That is why `controller.c` opens the device with `O_CLOEXEC`: the descriptor is not passed on to a program the controller starts. A child made with `fork()` alone still shares it. Give the device to one process and keep it there.

### Permissions are part of the design

The lab uses mode `0666` so that anything can open the device. In a product, decide who may run the machine and give write access only to that user or group. `iofunc_write_verify()` already refuses a client that opened the device read-only, so anyone can still be allowed to `cat` the state.

### What this does not cover

* **A controller that is alive but stuck.** A program in an endless loop still has its file open. To catch that, the controller has to prove regularly that it is making progress, and something has to hold the machine when the proof stops arriving. The lease handles death; a deadline handles silence. A real system needs both.
* **The resource manager itself.** If `safehold` dies, nothing in it can act. The hardware has to go to a safe state by itself when its driver stops talking to it.
* **A safe state that needs work.** Here "held" is one assignment. If your machine has to be driven to a safe position, the driver has to be able to do that with no controller.

> aside negative
>
> This codelab shows one mechanism. It is not a safety case, and a machine that can hurt someone needs far more than this.

---

## The same lease, for a monitor
Duration: 2:00

The right in this codelab is "may run the machine". The same few lines work for a different right: "may release a hold".

Suppose a separate monitor process checks the controller and tells the driver when the machine is allowed to move. If the driver remembers the OCB of the client that released the hold, then `close_ocb` for that OCB can put the hold back. A machine that was released by a monitor does not stay released when the monitor is gone.

As an exercise, add this to `safehold`:

1. A second flag, `hold`, that starts set. The machine runs only when `running` is set and `hold` is clear.
2. Two more commands, `release` and `hold`. Remember the OCB that said `release`.
3. In `io_close_ocb()`, set `hold` again when that OCB closes.

Stop the running `safehold` on the target with `slay safehold` before you copy a new build over it.

---

## Summary
Duration: 1:00

You wrote a resource manager that:

* answers `cat` with its state
* gives the right to run a machine to one open file at a time
* holds the machine when that open file is closed for the last time, whether the client closed it, exited or was killed

The pattern is short enough to put in any driver whose device must not be left running with nobody in charge. From here you could replace the text commands with `devctl()` commands that carry binary data, add the monitor lease from the last section, or add a deadline so that a stuck controller is caught as well as a dead one.

Questions and corrections are welcome at [https://github.com/qnx/codelabs/issues](https://github.com/qnx/codelabs/issues).
