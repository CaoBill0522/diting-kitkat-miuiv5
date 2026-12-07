#ifndef DITING_QCA_HSP_H
#define DITING_QCA_HSP_H
#include <stdint.h>
/* power the controller through /dev/btpower */
int qca_hsp_power(int on);
/* firmware download etc. on an open tty; 0 when the controller answers HCI reset at 3M */
int qca_hsp_setup(int fd, const char *fwdir, uint8_t *bdaddr_out);
/* power cycle, open tty, setup (one retry); returns the tty fd or -1 */
int qca_hsp_open(const char *tty, const char *fwdir, uint8_t *bdaddr_out);
/* program the BD address (display order, MSB first) */
int qca_hsp_set_bdaddr(int fd, const uint8_t *addr);
#endif
