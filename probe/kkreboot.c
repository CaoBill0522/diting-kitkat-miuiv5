/* Orderly kernel restart (notifiers run, so Qualcomm's download-mode cookie
 * is cleared): used to leave the native KitKat boot. */
#include <stdio.h>
#include <sys/reboot.h>
#include <unistd.h>
int main(void)
{
    sync();
    reboot(RB_AUTOBOOT);
    perror("reboot");
    return 1;
}
