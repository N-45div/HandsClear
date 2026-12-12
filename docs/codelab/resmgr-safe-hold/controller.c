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
