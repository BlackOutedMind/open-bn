/*
 * USB game pads read through usbdevfs (/proc/bus/usb), turned into the
 * buttons, sticks and pressures of a PS2 pad.
 */

#ifndef USBPAD_H
#define USBPAD_H

/* Finds new pads now and then, and reads the reports that came in. Called
   once per frame, before the PS2 pads are read. */
void UsbPad_Poll();

/* Merges the USB pad given to `port` (a port with no pad plugged in first,
   see UsbPad_SetPortPad) into a PS2 pad packet: `buttons` is active low as the
   driver gives it, `analog` the 16 bytes after them (RX, RY, LX, LY, then the
   12 pressures). With `swap`, its circle and cross are swapped (cross
   confirms). Returns 0 when no USB pad has that port. */
/* Tells whether a pad is plugged in the PS2 port `port` (0 or 1): a USB pad
   takes a port without one, and shows that player number on its LEDs. */
void UsbPad_SetPortPad(int port, int present);

int UsbPad_Merge(int port, unsigned short *buttons, unsigned char *analog, int swap);

/* The kind of USB pad given to `port` ("DualShock 3", ...), 0 when none
   (System Settings > Controller > DS3 Test). */
const char *UsbPad_Name(int port);

#endif
