/*
 * USB game pads (DualShock 3, DualShock 4, DualSense and their clones, Xbox
 * 360 pads, the 2026 Steam Controller) read from user space through usbdevfs. The HID driver of the
 * kernel cuts every report to 32 bytes and drops it, so the pads are claimed
 * here instead. The usbpad kernel module, when loaded, holds the pads in
 * place of HID and lets them go when asked through USBDEVFS_IOCTL.
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>

#include "lib/resuid.h"
#include "usbpad.h"
#include "app/bnexec.h"
#include "input/mypad.h"

/* usbdevfs of the 2.4 kernel (linux/usbdevice_fs.h). */
struct UsbCtrl {
	unsigned char requesttype;
	unsigned char request;
	unsigned short value;
	unsigned short index;
	unsigned short length;
	unsigned int timeout; /* ms */
	void *data;
};

struct UsbIoctl {
	int ifno;
	int ioctl_code;
	void *data;
};

struct UsbUrb {
	unsigned char type;
	unsigned char endpoint;
	int status;
	unsigned int flags;
	void *buffer;
	int buffer_length;
	int actual_length;
	int start_frame;
	int number_of_packets;
	int error_count;
	unsigned int signr;
	void *usercontext;
};

#define USBDEVFS_CONTROL _IOWR('U', 0, struct UsbCtrl)
#define USBDEVFS_CLEAR_HALT _IOR('U', 21, unsigned int)
#define USBDEVFS_SUBMITURB _IOR('U', 10, struct UsbUrb)
#define USBDEVFS_DISCARDURB _IO('U', 11)
#define USBDEVFS_REAPURBNDELAY _IOW('U', 13, void *)
#define USBDEVFS_CLAIMINTERFACE _IOR('U', 15, unsigned int)
#define USBDEVFS_RELEASEINTERFACE _IOR('U', 16, unsigned int)
#define USBDEVFS_IOCTL _IOWR('U', 18, struct UsbIoctl)
/* Bulk transfers on the interrupt endpoints: usbdevfs gives an interrupt URB
   no interval, and the pads answer the IN tokens of either kind. */
#define URB_TYPE_BULK 3

#define USB_ROOT "/proc/bus/usb"
#define USBPAD_RELEASE _IO('U', 0x70) /* to the usbpad module: let the interface go */

/* PS2 pad buttons, active high. */
#define B_SELECT 0x0001
#define B_L3 0x0002
#define B_R3 0x0004
#define B_START 0x0008
#define B_UP 0x0010
#define B_RIGHT 0x0020
#define B_DOWN 0x0040
#define B_LEFT 0x0080
#define B_L2 0x0100
#define B_R2 0x0200
#define B_L1 0x0400
#define B_R1 0x0800
#define B_TRIANGLE 0x1000
#define B_CIRCLE 0x2000
#define B_CROSS 0x4000
#define B_SQUARE 0x8000

enum {
	PAD_DS3 = 1,
	PAD_DS4,
	PAD_DS5,
	PAD_X360,
	PAD_STEAM
};

struct PadId {
	unsigned short vendor;
	unsigned short product;
	int type;
};

static const PadId s_ids[] = {
	{ 0x054c, 0x0268, PAD_DS3 }, /* DualShock 3 */
	{ 0x054c, 0x05c4, PAD_DS4 }, /* DualShock 4 */
	{ 0x054c, 0x09cc, PAD_DS4 }, /* DualShock 4, second model */
	{ 0x054c, 0x0ba0, PAD_DS4 }, /* DualShock 4 wireless adaptor */
	{ 0x146b, 0x0d05, PAD_DS4 }, /* Bigben PS4 Compact Controller */
	{ 0x0f0d, 0x00ee, PAD_DS4 }, /* Hori PS4 Mini */
	{ 0x054c, 0x0ce6, PAD_DS5 }, /* DualSense */
	{ 0x054c, 0x0df2, PAD_DS5 }, /* DualSense Edge */
	/* Steam Controller (2026, "Ibex"; Linux hid-steam.c): by cable one HID interface, through
	   the wireless receiver interfaces 2..5 are the controller slots (the first is read) */
	{ 0x28de, 0x1302, PAD_STEAM },
	{ 0x28de, 0x1304, PAD_STEAM },
	{ 0x28de, 0x1305, PAD_STEAM },
};

#define MAX_PADS 4
#define REPORT_MAX 64
#define SCAN_FRAMES 120 /* about two seconds between looks for new pads */
#define DS3_LED_AGAIN 100 /* reports (one or two seconds) before the DS3 LEDs are set again */
#define STEAM_REPORT 0x42 /* the input report of the Steam Controller, 54 bytes with its ID */
#define STEAM_REPORT_LEN 54
#define MAX_ERRORS 30   /* failed reports in a row before a pad is dropped */

struct UsbPad {
	int fd; /* -1: free slot */
	int bus, dev;
	int type;
	int ifnum;
	int epIn, epOut; /* epOut 0: none */
	int port;        /* PS2 port it is merged into */
	int errors;
	int reports; /* reports read, for the log */
	int pending;     /* the IN URB is submitted */
	int outPending;  /* the OUT URB is submitted */
	UsbUrb urb;
	unsigned char report[REPORT_MAX];
	UsbUrb outUrb;
	unsigned char out[48]; /* output report on the interrupt OUT endpoint */
	unsigned short buttons; /* active high */
	unsigned char stick[4]; /* LX, LY, RX, RY, 128 = centre */
	unsigned char l2, r2;   /* analogue triggers, 0..255 */
	unsigned char press[12]; /* pressures as in the PS2 packet (right, left, up, down, triangle, circle,
	                            cross, square, L1, R1, L2, R2) */
	int hasPress;            /* press[] is read from the pad (DualShock 3) */
	int home;               /* the PS / guide button is held */
};

#define LOG_FILE "/tmp/usbpad.log"
#define LOG_LINES 300 /* the log stops there: a pad that keeps failing does not fill the disk */

static UsbPad s_pads[MAX_PADS];
static FILE *s_log;
static int s_logLines;

/* Opens path as root: bn runs with the effective uid 500 (jobinit2.cpp), and
   only root may open a usbdevfs file read/write; root is taken for the open
   alone. */
static int open_as_root(const char *path, int flags)
{
	uid_t r, e, s;
	int fd, err;

	if (getresuid(&r, &e, &s) != 0 || setresuid(r, 0, s) != 0)
		return open(path, flags, 0644);
	fd = open(path, flags, 0644);
	err = errno;
	setresuid(r, e, s);
	errno = err;
	return fd;
}

/* What happens to each pad, line by line, for finding why one does not work. */
static void usb_log(const char *fmt, ...)
{
	va_list ap;

	if (s_logLines >= LOG_LINES)
		return;
	if (s_log == 0) {
		int fd = open_as_root(LOG_FILE, O_WRONLY | O_CREAT | O_TRUNC);

		if (fd < 0)
			return;
		fcntl(fd, F_SETFD, FD_CLOEXEC);
		s_log = fdopen(fd, "w");
		if (s_log == 0) {
			close(fd);
			s_logLines = LOG_LINES;
			return;
		}
	}
	va_start(ap, fmt);
	vfprintf(s_log, fmt, ap);
	va_end(ap);
	fputc('\n', s_log);
	fflush(s_log);
	s_logLines++;
}
static int s_ready;
static int s_frames;

static void pad_close(UsbPad *p)
{
	if (p->fd < 0)
		return;
	if (p->pending)
		ioctl(p->fd, USBDEVFS_DISCARDURB, &p->urb);
	if (p->outPending)
		ioctl(p->fd, USBDEVFS_DISCARDURB, &p->outUrb);
	ioctl(p->fd, USBDEVFS_RELEASEINTERFACE, &p->ifnum);
	close(p->fd);
	p->fd = -1;
	p->pending = 0;
	p->outPending = 0;
}

static int submit_in(UsbPad *p)
{
	memset(&p->urb, 0, sizeof p->urb);
	p->urb.type = URB_TYPE_BULK;
	p->urb.endpoint = p->epIn;
	p->urb.buffer = p->report;
	p->urb.buffer_length = REPORT_MAX;
	p->urb.signr = 0;
	p->urb.usercontext = p;
	p->pending = ioctl(p->fd, USBDEVFS_SUBMITURB, &p->urb) == 0;
	return p->pending;
}

static int ctrl(int fd, int type, int req, int value, int index, void *data, int len)
{
	UsbCtrl c;

	c.requesttype = type;
	c.request = req;
	c.value = value;
	c.index = index;
	c.length = len;
	c.timeout = 500;
	c.data = data;
	return ioctl(fd, USBDEVFS_CONTROL, &c);
}

/* Sends p->out[0..len) on the OUT endpoint, without waiting for it: reap()
   skips the URB when it completes. */
static void submit_out(UsbPad *p, int len)
{
	if (p->outPending)
		return;
	memset(&p->outUrb, 0, sizeof p->outUrb);
	p->outUrb.type = URB_TYPE_BULK;
	p->outUrb.endpoint = p->epOut;
	p->outUrb.buffer = p->out;
	p->outUrb.buffer_length = len;
	p->outUrb.usercontext = 0;
	if (ioctl(p->fd, USBDEVFS_SUBMITURB, &p->outUrb) < 0)
		usb_log("%03d/%03d: output report failed: %s", p->bus, p->dev, strerror(errno));
	else
		p->outPending = 1;
}

/* The DualShock 3 player LEDs: output report 1 as a HID SET_REPORT on the
   control endpoint (wValue 0x0201). On the wire the data has no report ID
   byte (48 bytes, as the USB Host Shield's PS3USB sends it): rumble off,
   padding, the LED bitmap at byte 9 (LED 1 = 0x02 .. LED 4 = 0x10), then the
   blink timing of each LED. With the ID byte in front, a genuine DS3 read the
   bitmap one byte early and turned every LED off. */
static void ds3_leds(UsbPad *p)
{
	static const unsigned char led[5] = { 0xff, 0x27, 0x10, 0x00, 0x32 }; /* steady on */
	unsigned char r[48];
	int i, rc;

	memset(r, 0, sizeof r);
	r[1] = 0xff; /* rumble: right duration, force 0, left duration, force 0 */
	r[3] = 0xff;
	r[9] = 0x02 << p->port;
	for (i = 0; i < 4; i++)
		memcpy(r + 10 + 5 * i, led, sizeof led);
	rc = ctrl(p->fd, 0x21, 0x09, 0x0201, p->ifnum, r, sizeof r);
	usb_log("%03d/%03d: DualShock 3 LED %d: %d (%s)", p->bus, p->dev, p->port + 1, rc,
	    rc < 0 ? strerror(errno) : "ok");
}

/* The DualShock 4 light bar in the colour of the player, as on a PS4: blue,
   red, green, pink. Output report 5 on the interrupt OUT endpoint. */
static void ds4_lightbar(UsbPad *p)
{
	static const unsigned char rgb[4][3] = { { 0x00, 0x00, 0x40 }, { 0x40, 0x00, 0x00 }, { 0x00, 0x40, 0x00 },
		{ 0x20, 0x00, 0x20 } };

	memset(p->out, 0, 32);
	p->out[0] = 0x05;
	p->out[1] = 0x07; /* rumble (off), light bar, blink (off) */
	p->out[6] = rgb[p->port & 3][0];
	p->out[7] = rgb[p->port & 3][1];
	p->out[8] = rgb[p->port & 3][2];
	submit_out(p, 32);
	usb_log("%03d/%03d: DualShock 4 light bar for player %d", p->bus, p->dev, p->port + 1);
}

/* Shows the player number of the PS2 port the pad is merged into: the
   DualShock 3 LEDs, the DualShock 4 light bar, the Xbox 360 ring. */
static void show_player(UsbPad *p)
{
	if (p->type == PAD_DS3) {
		ds3_leds(p);
	} else if (p->type == PAD_DS4 && p->epOut != 0) {
		ds4_lightbar(p);
	} else if (p->type == PAD_X360 && p->epOut != 0) {
		p->out[0] = 0x01;
		p->out[1] = 0x03;
		p->out[2] = 0x06 + p->port; /* player 1..4 LED on */
		submit_out(p, 3);
	}
}

/* What starts a pad sending reports: the DualShock 3 waits for a request of
   its feature report 0xF2 (or a set of 0xF4); an Xbox 360 pad is told which
   player LED to light, which some clones need first. */
/* Sends a command to the Steam Controller: feature report 1 (64 bytes with the ID) as a
   HID SET_REPORT. */
static int steam_command(UsbPad *p, const unsigned char *cmd, int len)
{
	unsigned char buf[64];

	memset(buf, 0, sizeof buf);
	buf[0] = 0x01;
	memcpy(buf + 1, cmd, len);
	return ctrl(p->fd, 0x21, 0x09, 0x0301, p->ifnum, buf, sizeof buf);
}

/* Turns the Steam Controller's "lizard mode" off (its mouse and keyboard emulation,
   which runs when Steam is not there): clear the digital mappings (0x81), then the
   settings (0x87) lizard mode (9) = 0 and the Steam watchdog (71) = 0, as Linux's
   hid-steam does. */
static void steam_gamepad_mode(UsbPad *p)
{
	static const unsigned char clear[1] = { 0x81 };
	static const unsigned char settings[8] = { 0x87, 6, 9, 0, 0, 71, 0, 0 };
	int r1 = steam_command(p, clear, sizeof clear);
	int e1 = errno;
	int r2 = steam_command(p, settings, sizeof settings);

	usb_log("%03d/%03d: Steam Controller: mappings off %d (%s), lizard mode off %d (%s)", p->bus, p->dev, r1,
	    r1 < 0 ? strerror(e1) : "ok", r2, r2 < 0 ? strerror(errno) : "ok");
}

static void pad_start(UsbPad *p)
{
	if (p->type == PAD_STEAM)
		steam_gamepad_mode(p);
	if (p->type == PAD_DS3) {
		unsigned char buf[17];
		unsigned char on[4] = { 0x42, 0x0c, 0x00, 0x00 };

		int r1 = ctrl(p->fd, 0xa1, 0x01, 0x03f2, p->ifnum, buf, sizeof buf);
		int e1 = errno;
		int r2 = ctrl(p->fd, 0x21, 0x09, 0x03f4, p->ifnum, on, sizeof on);

		usb_log("%03d/%03d: DualShock 3 start: get 0xF2 %d (%s), set 0xF4 %d (%s)", p->bus, p->dev, r1,
		    r1 < 0 ? strerror(e1) : "ok", r2, r2 < 0 ? strerror(errno) : "ok");
	}
	show_player(p);
}

static int pick_port(const UsbPad *self);

/* Moves each USB pad to the port pick_port gives now (a pad was plugged in or
   out of a PS2 port, or another USB pad left) and shows the new number. */
static void reassign()
{
	int i, port;

	for (i = 0; i < MAX_PADS; i++) {
		UsbPad *p = &s_pads[i];

		if (p->fd < 0)
			continue;
		port = pick_port(p);
		if (port == p->port)
			continue;
		usb_log("%03d/%03d: moved from port %d to port %d", p->bus, p->dev, p->port + 1, port + 1);
		p->port = port;
		p->buttons = 0;
		show_player(p);
	}
}

/* Reads the descriptors of /proc/bus/usb/<bus>/<dev> into p: the type of pad,
   its interface and endpoints. Returns 0 for a device that is not a known pad. */
static int identify(UsbPad *p, const unsigned char *d, int len)
{
	unsigned short vendor, product;
	int i, pos, curIf = -1, curAlt = 0, want = -1;

	if (len < 18 || d[1] != 1)
		return 0;
	vendor = d[8] | (d[9] << 8);
	product = d[10] | (d[11] << 8);
	p->type = 0;
	for (i = 0; i < (int)(sizeof s_ids / sizeof s_ids[0]); i++)
		if (s_ids[i].vendor == vendor && s_ids[i].product == product)
			p->type = s_ids[i].type;
	p->epIn = p->epOut = 0;
	for (pos = 18; pos + 2 <= len && d[pos] >= 2; pos += d[pos]) {
		const unsigned char *x = d + pos;

		if (pos + x[0] > len)
			break;
		if (x[1] == 4 && x[0] >= 9) { /* interface */
			curIf = x[2];
			curAlt = x[3];
			if (want < 0 && curAlt == 0) {
				if (p->type == 0 && x[5] == 0xff && x[6] == 0x5d && x[7] == 0x01)
					p->type = PAD_X360;
				if (p->type == PAD_X360 ? (x[5] == 0xff && x[6] == 0x5d && x[7] == 0x01)
				                        : (p->type != 0 && x[5] == 3))
					want = curIf;
			}
		} else if (x[1] == 5 && x[0] >= 7 && curIf == want && curAlt == 0 && (x[3] & 3) == 3) {
			if (x[2] & 0x80) {
				if (p->epIn == 0)
					p->epIn = x[2];
			} else if (p->epOut == 0) {
				p->epOut = x[2];
			}
		}
	}
	if (p->type == 0 || want < 0 || p->epIn == 0)
		return 0;
	p->ifnum = want;
	return 1;
}

/* The PS2 port (0 or 1, the two pads bn reads) for a USB pad: the first one
   with neither a pad plugged in nor another USB pad, else the first without
   another USB pad, else port 0. */
#define PS2_PORTS 2

static int s_portPad[PS2_PORTS]; /* a pad is plugged in the port (mypad.cpp) */

void UsbPad_SetPortPad(int port, int present)
{
	if (port >= 0 && port < PS2_PORTS)
		s_portPad[port] = present;
}

static int usb_port_used(const UsbPad *self, int port)
{
	int i;

	for (i = 0; i < MAX_PADS; i++)
		if (&s_pads[i] != self && s_pads[i].fd >= 0 && s_pads[i].port == port)
			return 1;
	return 0;
}

static int pick_port(const UsbPad *self)
{
	int port;

	for (port = 0; port < PS2_PORTS; port++)
		if (!s_portPad[port] && !usb_port_used(self, port))
			return port;
	for (port = 0; port < PS2_PORTS; port++)
		if (!usb_port_used(self, port))
			return port;
	return 0;
}

/* Claims the pad's interface; when the usbpad module holds it, asks the module
   to let it go first. Fails while HID holds it (the module is not loaded). */
static int claim(UsbPad *p)
{
	unsigned int ifnum = p->ifnum;
	UsbIoctl req;

	if (ioctl(p->fd, USBDEVFS_CLAIMINTERFACE, &ifnum) == 0)
		return 1;
	if (errno != EBUSY) {
		usb_log("%03d/%03d: claim of interface %d failed: %s", p->bus, p->dev, p->ifnum, strerror(errno));
		return 0;
	}
	req.ifno = p->ifnum;
	req.ioctl_code = USBPAD_RELEASE;
	req.data = 0;
	if (ioctl(p->fd, USBDEVFS_IOCTL, &req) < 0) {
		static int s_lastBusy; /* bus and device last logged: this repeats at every scan */

		if (s_lastBusy == (p->bus << 8 | p->dev))
			return 0;
		s_lastBusy = p->bus << 8 | p->dev;
		usb_log("%03d/%03d: interface %d busy and not released (usbpad module loaded?): %s", p->bus, p->dev,
		    p->ifnum, strerror(errno));
		return 0;
	}
	if (ioctl(p->fd, USBDEVFS_CLAIMINTERFACE, &ifnum) == 0)
		return 1;
	usb_log("%03d/%03d: claim after release failed: %s", p->bus, p->dev, strerror(errno));
	return 0;
}

static void open_pad(int bus, int dev)
{
	char path[64];
	unsigned char desc[512];
	UsbPad *p = 0;
	int i, len;

	for (i = 0; i < MAX_PADS; i++) {
		if (s_pads[i].fd >= 0 && s_pads[i].bus == bus && s_pads[i].dev == dev)
			return;
		if (s_pads[i].fd < 0 && p == 0)
			p = &s_pads[i];
	}
	if (p == 0)
		return;
	sprintf(path, USB_ROOT "/%03d/%03d", bus, dev);
	p->fd = open_as_root(path, O_RDWR);
	if (p->fd < 0) {
		static int s_lastFailed; /* bus and device last logged: this repeats at every scan */

		if (s_lastFailed != (bus << 8 | dev)) {
			s_lastFailed = bus << 8 | dev;
			usb_log("%03d/%03d: open failed: %s", bus, dev, strerror(errno));
		}
		return;
	}
	fcntl(p->fd, F_SETFD, FD_CLOEXEC);
	len = read(p->fd, desc, sizeof desc);
	p->bus = bus;
	p->dev = dev;
	p->pending = 0;
	p->outPending = 0;
	if (!identify(p, desc, len) || !claim(p)) {
		close(p->fd);
		p->fd = -1;
		return;
	}
	p->port = pick_port(p);
	p->errors = 0;
	p->reports = 0;
	p->buttons = 0;
	p->stick[0] = p->stick[1] = p->stick[2] = p->stick[3] = 128;
	p->l2 = p->r2 = 0;
	p->hasPress = 0;
	memset(p->press, 0, sizeof p->press);
	p->home = 0;
	usb_log("%03d/%03d: pad type %d, interface %d, in 0x%02x, out 0x%02x, port %d", bus, dev, p->type, p->ifnum,
	    p->epIn, p->epOut, p->port);
	pad_start(p);
	if (!submit_in(p)) {
		usb_log("%03d/%03d: first read failed: %s", bus, dev, strerror(errno));
		pad_close(p);
	}
}

/* Looks for new pads in every /proc/bus/usb/<bus>/<dev>. */
static void scan()
{
	DIR *root = opendir(USB_ROOT);
	struct dirent *b;

	if (root == 0)
		return;
	while ((b = readdir(root)) != 0) {
		char path[64];
		DIR *busDir;
		struct dirent *e;
		int bus = 0;

		if (sscanf(b->d_name, "%d", &bus) != 1)
			continue;
		sprintf(path, USB_ROOT "/%s", b->d_name);
		busDir = opendir(path);
		if (busDir == 0)
			continue;
		while ((e = readdir(busDir)) != 0) {
			int dev;

			if (sscanf(e->d_name, "%d", &dev) == 1 && dev > 1) /* 1: the root hub */
				open_pad(bus, dev);
		}
		closedir(busDir);
	}
	closedir(root);
}

static void dpad(UsbPad *p, int hat)
{
	static const unsigned short dirs[8] = { B_UP, B_UP | B_RIGHT, B_RIGHT, B_DOWN | B_RIGHT, B_DOWN,
		B_DOWN | B_LEFT, B_LEFT, B_UP | B_LEFT };

	if (hat < 8)
		p->buttons |= dirs[hat];
}

/* The face buttons and shoulder byte shared by the DualShock 4 and the
   DualSense: f = hat (low nibble) and square/cross/circle/triangle, s =
   L1 R1 L2 R2 share options L3 R3. */
static void sony_buttons(UsbPad *p, int f, int s)
{
	p->buttons = 0;
	dpad(p, f & 0xf);
	if (f & 0x10)
		p->buttons |= B_SQUARE;
	if (f & 0x20)
		p->buttons |= B_CROSS;
	if (f & 0x40)
		p->buttons |= B_CIRCLE;
	if (f & 0x80)
		p->buttons |= B_TRIANGLE;
	if (s & 0x01)
		p->buttons |= B_L1;
	if (s & 0x02)
		p->buttons |= B_R1;
	if (s & 0x04)
		p->buttons |= B_L2;
	if (s & 0x08)
		p->buttons |= B_R2;
	if (s & 0x10)
		p->buttons |= B_SELECT;
	if (s & 0x20)
		p->buttons |= B_START;
	if (s & 0x40)
		p->buttons |= B_L3;
	if (s & 0x80)
		p->buttons |= B_R3;
}

static unsigned char axis16(const unsigned char *v, int invert)
{
	int a = (short)(v[0] | (v[1] << 8)) >> 8; /* -128..127 */

	if (invert)
		a = -1 - a;
	return (unsigned char)(a + 128);
}

/* A Steam Controller trigger: s16, 0..32767, as 0..255. */
static unsigned char steam_trigger(const unsigned char *v)
{
	int a = (short)(v[0] | (v[1] << 8));

	return a <= 0 ? 0 : (unsigned char)(a >> 7);
}

static void parse(UsbPad *p, const unsigned char *r, int len)
{
	switch (p->type) {
	case PAD_DS3:
		/* report 1: the button bytes are those of a PS2 pad, active high */
		if (len < 10 || r[0] != 0x01)
			return;
		p->buttons = r[2] | (r[3] << 8);
		p->home = r[4] & 0x01;
		p->stick[0] = r[6];
		p->stick[1] = r[7];
		p->stick[2] = r[8];
		p->stick[3] = r[9];
		p->l2 = len > 18 ? r[18] : (p->buttons & B_L2 ? 255 : 0);
		p->r2 = len > 19 ? r[19] : (p->buttons & B_R2 ? 255 : 0);
		/* bytes 14..25: the pressures of up, right, down, left, L2, R2, L1, R1,
		   triangle, circle, cross, square */
		if (len > 25) {
			static const unsigned char order[12] = { 15, 17, 14, 16, 22, 23, 24, 25, 20, 21, 18, 19 };
			int i;

			for (i = 0; i < 12; i++)
				p->press[i] = r[order[i]];
			p->hasPress = 1;
		}
		break;
	case PAD_DS4:
		if (len < 10 || r[0] != 0x01)
			return;
		sony_buttons(p, r[5], r[6]);
		p->home = r[7] & 0x01;
		p->stick[0] = r[1];
		p->stick[1] = r[2];
		p->stick[2] = r[3];
		p->stick[3] = r[4];
		p->l2 = r[8];
		p->r2 = r[9];
		break;
	case PAD_DS5:
		if (len < 10 || r[0] != 0x01)
			return;
		sony_buttons(p, r[8], r[9]);
		p->home = len > 10 && (r[10] & 0x01);
		p->stick[0] = r[1];
		p->stick[1] = r[2];
		p->stick[2] = r[3];
		p->stick[3] = r[4];
		p->l2 = r[5];
		p->r2 = r[6];
		break;
	case PAD_X360:
		/* type 0, length 0x14: the input report (others: LED, rumble) */
		if (len < 14 || r[0] != 0x00 || r[1] != 0x14)
			return;
		p->buttons = 0;
		if (r[2] & 0x01)
			p->buttons |= B_UP;
		if (r[2] & 0x02)
			p->buttons |= B_DOWN;
		if (r[2] & 0x04)
			p->buttons |= B_LEFT;
		if (r[2] & 0x08)
			p->buttons |= B_RIGHT;
		if (r[2] & 0x10)
			p->buttons |= B_START;
		if (r[2] & 0x20)
			p->buttons |= B_SELECT;
		if (r[2] & 0x40)
			p->buttons |= B_L3;
		if (r[2] & 0x80)
			p->buttons |= B_R3;
		p->home = (r[3] & 0x04) != 0; /* guide */
		if (r[3] & 0x01)
			p->buttons |= B_L1;
		if (r[3] & 0x02)
			p->buttons |= B_R1;
		if (r[3] & 0x10)
			p->buttons |= B_CROSS; /* A */
		if (r[3] & 0x20)
			p->buttons |= B_CIRCLE; /* B */
		if (r[3] & 0x40)
			p->buttons |= B_SQUARE; /* X */
		if (r[3] & 0x80)
			p->buttons |= B_TRIANGLE; /* Y */
		p->l2 = r[4];
		p->r2 = r[5];
		if (p->l2 > 0x40)
			p->buttons |= B_L2;
		if (p->r2 > 0x40)
			p->buttons |= B_R2;
		p->stick[0] = axis16(r + 6, 0);
		p->stick[1] = axis16(r + 8, 1); /* up is positive */
		p->stick[2] = axis16(r + 10, 0);
		p->stick[3] = axis16(r + 12, 1);
		break;
	case PAD_STEAM:
		/* report 0x42: buttons in bytes 2..5, triggers and sticks as s16 from byte 6 */
		if (len < STEAM_REPORT_LEN || r[0] != STEAM_REPORT)
			return;
		p->buttons = 0;
		if (r[2] & 0x01)
			p->buttons |= B_CROSS; /* A */
		if (r[2] & 0x02)
			p->buttons |= B_CIRCLE; /* B */
		if (r[2] & 0x04)
			p->buttons |= B_SQUARE; /* X */
		if (r[2] & 0x08)
			p->buttons |= B_TRIANGLE; /* Y */
		if (r[2] & 0x20)
			p->buttons |= B_R3;
		if (r[2] & 0x40)
			p->buttons |= B_START; /* menu */
		if (r[3] & 0x02)
			p->buttons |= B_R1;
		if (r[3] & 0x04)
			p->buttons |= B_DOWN;
		if (r[3] & 0x08)
			p->buttons |= B_RIGHT;
		if (r[3] & 0x10)
			p->buttons |= B_LEFT;
		if (r[3] & 0x20)
			p->buttons |= B_UP;
		if (r[3] & 0x40)
			p->buttons |= B_SELECT; /* view */
		if (r[3] & 0x80)
			p->buttons |= B_L3;
		p->home = r[4] & 0x01; /* Steam button */
		if (r[4] & 0x08)
			p->buttons |= B_L1;
		p->l2 = steam_trigger(r + 6);
		p->r2 = steam_trigger(r + 8);
		if ((r[5] & 0x08) || p->l2 > 0x40)
			p->buttons |= B_L2;
		if ((r[4] & 0x80) || p->r2 > 0x40)
			p->buttons |= B_R2;
		p->stick[0] = axis16(r + 10, 0);
		p->stick[1] = axis16(r + 12, 1); /* up is positive */
		p->stick[2] = axis16(r + 14, 0);
		p->stick[3] = axis16(r + 16, 1);
		break;
	}
}

static void reap(UsbPad *p)
{
	void *done;

	while (p->fd >= 0) {
		if (ioctl(p->fd, USBDEVFS_REAPURBNDELAY, &done) < 0) {
			if (errno != EAGAIN) {
				usb_log("%03d/%03d: gone (%s)", p->bus, p->dev, strerror(errno));
				pad_close(p); /* unplugged */
			}
			return;
		}
		if (done == &p->outUrb) { /* the LED request */
			p->outPending = 0;
			if (p->outUrb.status != 0)
				usb_log("%03d/%03d: output report: status %d", p->bus, p->dev, p->outUrb.status);
			continue;
		}
		if (done != &p->urb)
			continue;
		p->pending = 0;
		if (p->urb.status == 0 && p->urb.actual_length > 0) {
			if (p->reports < 3) {
				char hex[3 * 20 + 1];
				int i, n = p->urb.actual_length < 20 ? p->urb.actual_length : 20;

				for (i = 0; i < n; i++)
					sprintf(hex + 3 * i, " %02x", p->report[i]);
				hex[3 * n] = 0;
				usb_log("%03d/%03d: report of %d bytes:%s", p->bus, p->dev, p->urb.actual_length, hex);
			}
			p->reports++;
			parse(p, p->report, p->urb.actual_length);
			/* A DualShock 3 can drop the LED report sent right after it starts
			   (seen on hardware: the request succeeds, the LEDs go dark): send it
			   again once the pad has been reporting for a moment. */
			if (p->type == PAD_DS3 && (p->reports == DS3_LED_AGAIN || p->reports == 10 * DS3_LED_AGAIN))
				ds3_leds(p);
			/* the same for the Steam Controller's gamepad mode: through the wireless
			   receiver the controller may join after pad_start */
			if (p->type == PAD_STEAM && (p->reports == DS3_LED_AGAIN || p->reports == 10 * DS3_LED_AGAIN))
				steam_gamepad_mode(p);
			p->errors = 0;
		} else {
			usb_log("%03d/%03d: read failed: status %d, length %d", p->bus, p->dev, p->urb.status,
			    p->urb.actual_length);
			unsigned int ep = p->epIn;

			if (p->urb.status == -EPIPE)
				ioctl(p->fd, USBDEVFS_CLEAR_HALT, &ep);
			if (++p->errors > MAX_ERRORS) {
				pad_close(p);
				return;
			}
		}
		if (!submit_in(p)) {
			usb_log("%03d/%03d: read failed to restart: %s", p->bus, p->dev, strerror(errno));
			pad_close(p);
			return;
		}
	}
}

/* Holding the PS button (the guide button of an Xbox 360 pad, the Steam button) for about a
   second restarts the console, as the PSBBN menu's restart does: like the
   reset button. The hold keeps a knock on the button from restarting it. */
#define HOME_FRAMES 60

static int s_homeFrames;

static void check_home()
{
	int i, held = 0;

	for (i = 0; i < MAX_PADS; i++)
		if (s_pads[i].fd >= 0 && s_pads[i].home)
			held = 1;
	if (!held) {
		s_homeFrames = 0;
		return;
	}
	if (++s_homeFrames == HOME_FRAMES) {
		usb_log("PS button held: restart");
		bnArmReboot();
	}
}

void UsbPad_Poll()
{
	int i;

	if (!s_ready) {
		for (i = 0; i < MAX_PADS; i++)
			s_pads[i].fd = -1;
		s_ready = 1;
		s_frames = SCAN_FRAMES;
	}
	if (++s_frames >= SCAN_FRAMES) {
		s_frames = 0;
		scan();
		reassign();
	}
	for (i = 0; i < MAX_PADS; i++)
		if (s_pads[i].fd >= 0)
			reap(&s_pads[i]);
	check_home();
}

/* A stick far enough from the centre to count: smaller moves are noise. */
static int deflected(unsigned char x, unsigned char y)
{
	return x < 128 - 24 || x > 128 + 24 || y < 128 - 24 || y > 128 + 24;
}

int UsbPad_Merge(int port, unsigned short *buttons, unsigned char *analog, int swap)
{
	/* pressure bytes (analog[4..15]): right, left, up, down, triangle, circle,
	   cross, square, L1, R1, L2, R2 */
	static const unsigned short press[12] = { B_RIGHT, B_LEFT, B_UP, B_DOWN, B_TRIANGLE, B_CIRCLE, B_CROSS,
		B_SQUARE, B_L1, B_R1, B_L2, B_R2 };
	UsbPad *p = 0;
	int i, mode = myPadGetMode();

	for (i = 0; i < MAX_PADS; i++)
		if (s_pads[i].fd >= 0 && s_pads[i].port == port)
			p = &s_pads[i];
	unsigned short held;

	if (p == 0)
		return 0;
	/* swap: cross confirms, so circle and cross trade places as on the pads of the ports */
	held = p->buttons;
	if (swap)
		held =
		    (held & ~(B_CIRCLE | B_CROSS)) | (held & B_CIRCLE ? B_CROSS : 0) | (held & B_CROSS ? B_CIRCLE : 0);
	*buttons &= ~held;
	if (mode == PAD_MODE_DIGITAL)
		return 1; /* Pad Mode digital: buttons only */
	if (deflected(p->stick[2], p->stick[3])) {
		analog[0] = p->stick[2];
		analog[1] = p->stick[3];
	}
	if (deflected(p->stick[0], p->stick[1])) {
		analog[2] = p->stick[0];
		analog[3] = p->stick[1];
	}
	if (mode == PAD_MODE_PRESSURE && p->hasPress) {
		/* the DualShock 3's own pressures (circle and cross swapped with the buttons) */
		for (i = 0; i < 12; i++) {
			int j = !swap ? i : i == 5 ? 6 : i == 6 ? 5 : i;

			if (p->press[j] > analog[4 + i])
				analog[4 + i] = p->press[j];
		}
		return 1;
	}
	for (i = 0; i < 12; i++)
		if (held & press[i])
			analog[4 + i] = 0xff;
	if (p->l2 > analog[14])
		analog[14] = p->l2;
	if (p->r2 > analog[15])
		analog[15] = p->r2;
	return 1;
}

const char *UsbPad_Name(int port)
{
	static const char *names[] = { "USB pad", "DualShock 3", "DualShock 4", "DualSense", "Xbox 360" };
	int i;

	for (i = 0; i < MAX_PADS; i++)
		if (s_pads[i].fd >= 0 && s_pads[i].port == port)
			return s_pads[i].type >= 1 && s_pads[i].type <= 4 ? names[s_pads[i].type] : names[0];
	return 0;
}
