/*
 * myPad: PS2 game pad through the Linux pad driver (/dev/ps2padNM): open
 * refcounts, the init/query state machine, button and analogue stick reading
 * with auto-repeat and smoothing, and the actuators.
 */

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <errno.h>
#include <linux/ps2/pad.h>   /* PS2PAD_IOCSETACTALIGN */

#include "mypad.h"
#include "lib/resuid.h"
#include "usbpad.h"
#include "app/systemoptions.h"

int myPad::aOpenCount[2][8];

/* Opens path as root: bn runs with the effective uid 500 (jobinit2.cpp), which
   may not read /opt0/bn/sysconf; root is taken for the open alone. */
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

/* The confirm button is the "enter" of [pad] in system.ini, set in the
   System Settings (SysOption.getPadEnter(): 1 when cross confirms); a
   language pack without the Controller group in the System Settings cannot
   change it, and it stays circle. This file overrides the setting for the
   pads (not the remote, nor the button names on the screen, which such a
   language pack already draws for cross) by its first character: '0' circle
   confirms; '1' cross confirms (every pad swapped); '2' cross confirms.
   A pad that claims a pressure mode but refuses it (the 8BitDo Retro Receiver
   for PS in its default, white LED mode) already sends cross and circle
   swapped, so it follows '0' and '2' the other way round: swapped back for
   circle, left as it is for cross. Without the file the setting decides, as
   '2' or '0'. A DualShock 1 (no pressure mode at all) is swapped as usual. */
#define PAD_SWAP_FILE "/opt0/bn/sysconf/padswap"

/* The first character of PAD_SWAP_FILE (0 without one), read once. */
static int s_swapFile = -1;

static int swap_file()
{
	if (s_swapFile < 0) {
		int fd = open_as_root(PAD_SWAP_FILE, O_RDONLY);
		char c = 0;

		if (fd >= 0) {
			if (read(fd, &c, 1) != 1)
				c = 0;
			close(fd);
		}
		s_swapFile = c == '0' || c == '1' || c == '2' ? c : 0;
	}
	return s_swapFile;
}

/* 1 when cross confirms and circle goes back, 0 for circle, 2 for 1 with the
   8BitDo exception above. Follows the System Settings as they change. */
static int swap_cross_circle()
{
	int f = swap_file();

	if (f == '0')
		return 0;
	if (f == '1')
		return 1;
	if (f == '2')
		return 2;
	return SysOption.getPadEnter() ? 2 : 0;
}

/* The Confirm Button row of System Settings › Version Information
   (sysconf.sma, natives padGetConfirm/padSetConfirm in syscnf.cpp): 1 when
   the pads confirm with cross, 0 with circle. */
int myPadGetConfirm()
{
	return swap_cross_circle() != 0;
}

/* Writes PAD_SWAP_FILE: '2' for cross (with the 8BitDo exception), '0' for
   circle, and uses it from the next pad read on. Returns 0, or -1 when the
   file cannot be written. */
int myPadSetConfirm(int cross)
{
	char c = cross ? '2' : '0';
	int fd = open_as_root(PAD_SWAP_FILE, O_WRONLY | O_CREAT | O_TRUNC);
	int ok;

	if (fd < 0)
		return -1;
	ok = write(fd, &c, 1) == 1;
	close(fd);
	s_swapFile = c;
	return ok ? 0 : -1;
}

/* open-bn: the mode the pads are put in (System Settings > Controller > Pad Mode),
   PAD_MODE_FILE: '0' pressure-sensitive when the pad has it, '1' (or no file)
   analog without pressures, '2' digital. Read once, written by myPadSetMode.
   Analog is the default because asking for pressure mode turns the 8BitDo
   Retro Receiver for PS from its blue mode to its white one (X/O swapped,
   pressure mode refused), and bn's menus do not use the pressures. */
#define PAD_MODE_FILE "/opt0/bn/sysconf/padmode"

static int s_padMode = -1;

int myPadGetMode()
{
	if (s_padMode < 0) {
		int fd = open_as_root(PAD_MODE_FILE, O_RDONLY);
		char c = 0;

		if (fd >= 0) {
			if (read(fd, &c, 1) != 1)
				c = 0;
			close(fd);
		}
		s_padMode = c == '0' ? PAD_MODE_PRESSURE : c == '2' ? PAD_MODE_DIGITAL : PAD_MODE_ANALOG;
	}
	return s_padMode;
}

/* Writes PAD_MODE_FILE and sets the pads up again in the new mode. */
int myPadSetMode(int mode)
{
	char c = (char)('0' + mode);
	int fd, ok;

	if (mode < PAD_MODE_PRESSURE || mode > PAD_MODE_DIGITAL)
		return -1;
	fd = open_as_root(PAD_MODE_FILE, O_WRONLY | O_CREAT | O_TRUNC);
	if (fd < 0)
		return -1;
	ok = write(fd, &c, 1) == 1;
	close(fd);
	s_padMode = mode;
	if (pPad0 != 0)
		pPad0->m_state = 0;
	if (pPad1 != 0)
		pPad1->m_state = 0;
	return ok ? 0 : -1;
}

/* Pad debug log: when PAD_DEBUG_FILE exists, every change of the init state,
   of the port state or of the packet mode byte is appended to PAD_DEBUG_LOG
   (at most PAD_DEBUG_MAX lines, so a looping pad cannot fill /tmp). */
#define PAD_DEBUG_FILE "/opt0/bn/sysconf/paddebug"
#define PAD_DEBUG_LOG "/tmp/paddebug.log"
#define PAD_DEBUG_MAX 3000

static int s_padDebug = -1;
static int s_padDebugLines;
static FILE *s_padDebugLog;

static void pad_debug(const char *fmt, int a, int b, int c, int d, int e, int f, int g, int h)
{
	if (s_padDebug < 0) {
		int fd = open_as_root(PAD_DEBUG_FILE, O_RDONLY);

		s_padDebug = 0;
		if (fd >= 0) {
			close(fd);
			/* A new log for every start of bn. */
			fd = open_as_root(PAD_DEBUG_LOG, O_WRONLY | O_CREAT | O_TRUNC);
			if (fd >= 0) {
				fcntl(fd, F_SETFD, FD_CLOEXEC);
				s_padDebugLog = fdopen(fd, "w");
				if (s_padDebugLog == NULL)
					close(fd);
			}
			s_padDebug = s_padDebugLog != NULL;
			if (s_padDebug) {
				fprintf(s_padDebugLog, "bn pad debug, built " __DATE__ " " __TIME__ "\n");
				fflush(s_padDebugLog);
			}
		}
	}
	if (!s_padDebug || s_padDebugLines >= PAD_DEBUG_MAX)
		return;
	if (++s_padDebugLines == PAD_DEBUG_MAX)
		fprintf(s_padDebugLog, "log full, stopping\n");
	else
		fprintf(s_padDebugLog, fmt, a, b, c, d, e, f, g, h);
	fflush(s_padDebugLog);
}

/* The driver struct ps2pad_act (len + 32 bytes of data); the driver uses
 * 6 of the 32 bytes (one per actuator). */
struct myPadActReq {
	int count;
	union {
		myPadAct6 act;
		unsigned char data[32];
	};
};

/* Pad driver request results, one per step of the init sequence. */
static int s_modeCount;  /* number of modes the pad offers (state 40) */
static int s_setModeStat;
static int s_pressModeInfo;
static int s_pressModeStat;
static int s_actAlignStat;
static myPadActReq s_initActReq;
static int s_setActStat;

/* Failed attempts to enter the pressure mode, per port and slot (state 77). */
#define PAD_PRESS_TRIES 3
static int s_pressFails[2][8];

static myPadActReq s_actReq;

/* The pressures of circle and cross in m_neutral. */
static const int PRESS_CIRCLE = 9;
static const int PRESS_CROSS = 10;

/*
 * Swaps circle and cross in a word of buttons, active low or high. With cross
 * as the confirm button, the circle and cross of the pad and of the remote go
 * through it, so that the button that confirms gives PAD_CONFIRM; the keys
 * named for what they do (ENTER, STOP) do not.
 */
unsigned short padSwapEnter(unsigned short buttons)
{
	unsigned short swapped = buttons & ~(PAD_CIRCLE | PAD_CROSS);

	if (buttons & PAD_CIRCLE)
		swapped |= PAD_CROSS;
	if (buttons & PAD_CROSS)
		swapped |= PAD_CIRCLE;
	return swapped;
}

/* Clears the 2x8 open refcount table. */
void myPad::Init()
{
	int i, j, next;

	i = 0;
	do {
		next = i + 1;
		j = 7;
		do {
			aOpenCount[i][j] = 0;
			j--;
		} while (j >= 0);
		i = next;
	} while (i < 2);
}

/* Opens the two devices ("/dev/ps2pad%d%d" RW/NONBLOCK, "/dev/ps2padstat"
 * NONBLOCK), increments the open refcount, resets the button values and
 * initialises the remaining fields. */
myPad::myPad(int port, int slot)
{
	char path[128];

	sprintf(path, "/dev/ps2pad%d%d", port, slot);
	m_fd = open(path, O_RDWR | O_NONBLOCK);
	if (m_fd >= 0) {
		sprintf(path, "/dev/ps2padstat");
		m_fdStat = open(path, O_RDONLY | O_NONBLOCK);
		if (m_fdStat < 0) {
			close(m_fd);
			m_fd = -1;
			return;
		}
		m_state = 0;
		m_lastMode = 0;
		m_analog = 0;
		m_pressMode = 0;
		aOpenCount[port][slot]++;
		m_port = port;
		m_slot = slot;
		_InitButtonValues();
		_InitButtonValues2();
		m_rightY = 0;
		m_rightX = 0;
		m_leftY = 0;
		m_leftX = 0;
		m_buttonHistory[5] = 0;
		m_buttonHistory[4] = 0;
		m_buttonHistory[3] = 0;
		m_buttonHistory[2] = 0;
		m_buttonHistory[1] = 0;
		m_buttonHistory[0] = 0;
		m_toggle = 0;
		m_togglePrev = 0;
		m_actAlignData[0] = 0;
		m_actAlignData[1] = 1;
		m_actAlignData[2] = 255;
		m_actAlignData[3] = 255;
		m_actAlignData[4] = 255;
		m_actAlignData[5] = 255;
		m_act.b[0] = 0;
		float z = 0.0f;
		m_floatArr[6] = z;
		m_act.b[1] = 0;
		m_floatArr[4] = z;
		m_floatArr[2] = z;
		m_floatArr[0] = z;
		m_floatArr[7] = z;
		m_floatArr[5] = z;
		m_floatArr[3] = z;
		m_floatArr[1] = z;
	}
}

/* Closes the two fds (if open) and decrements the open refcount. */
myPad::~myPad()
{
	if (m_fdStat >= 0)
		close(m_fdStat);
	if (m_fd >= 0)
		close(m_fd);
	aOpenCount[m_port][m_slot]--;
	m_fd = -1;
}

/*
 * State machine of the pad init/query sequence (m_state). Every state issues
 * an ioctl on /dev/ps2padNM and advances (or resets) the state; _MakeSmooth
 * always runs at the end.
 *  0        reset: _InitButtonValues, reads the port state (PS2PAD_IOCGETSTAT);
 *           port 0 means no pad (read anyway), 2 and 3 busy.
 *  1        waits for the 4 low bits of the current mode id.
 *  2        dispatches on the mode found: 4 -> 40, 7 -> 70, other -> 99.
 *  40/41/42 mode 4 configuration chain.
 *  70/76/77 mode 7 chain (76 is the only two-argument ioctl).
 *  80/81    sends the actuator alignment (PS2PAD_IOCSETACTALIGN).
 *  82/83    sends the actuators (PS2PAD_IOCSETACT), same packet as SetAct.
 *  99       error (no case: falls into default).
 * m_retry counts the retries, up to 31. default re-reads the port
 * state: 3 or 0 go back to 0, 1 reads the buttons and updates m_prevMode.
 */
void myPad::GetData(unsigned short force)
{
	int oldState = m_state;
	int oldReadMode = m_readMode;
	int oldMode = m_prevMode;

	if (m_fd < 0)
		return;

	switch (m_state) {
	case 0:
		/* open-bn: not while the port stays empty (port stat 0 last frame too):
		   pad_button_read below then reads the USB pad given to the port every
		   frame, and clearing the previous buttons and the repeat state each
		   frame made every frame a new press, so the menus ran to the end of
		   their lists */
		if (m_readMode != 0)
			_InitButtonValues();
		m_analog = 0;
		m_pressMode = 0;
		ioctl(m_fd, PS2PAD_IOCGETSTAT, &m_readMode);
		if (m_slot == 0)
			UsbPad_SetPortPad(m_port, m_readMode != PS2PAD_STAT_NOTCON);
		if (m_readMode == 0) {
			s_pressFails[m_port][m_slot] = 0;
			pad_button_read(force);
			break;
		}
		if (m_readMode == 3)
			break;
		if (m_readMode == 2)
			break;
		m_retry = 0;
		m_modeInfo.term = 1;
		ioctl(m_fd, PS2PAD_IOCMODEINFO, &m_modeInfo);
		m_state = m_state + 1;
		break;
	case 1:
		m_padId = 0;
		if ((m_modeInfo.result & 0xf) == 0) {
			m_state = 0;
			break;
		}
		m_padId = m_modeInfo.result & 0xff;
		m_modeInfo.term = 2;
		ioctl(m_fd, PS2PAD_IOCMODEINFO, &m_modeInfo);
		m_state = m_state + 1;
		break;
	case 2:
		if (m_modeInfo.result > 0)
			m_padId = m_modeInfo.result;
		switch (m_padId) {
		case 4:
			/* open-bn: Pad Mode digital leaves a digital pad as it is */
			m_state = myPadGetMode() == PAD_MODE_DIGITAL ? 99 : 40;
			break;
		case 7:
			/* open-bn: Pad Mode digital leaves an analog pad in its mode too
			   (setting it digital turned the 8BitDo receiver white, with X/O
			   swapped); m_analog stays 0, so its sticks read as centred */
			m_state = myPadGetMode() == PAD_MODE_DIGITAL ? 99 : 70;
			break;
		default:
			m_state = 99;
			break;
		}
		break;
	case 40: {
		struct ps2pad_modeinfo req;

		req.term = 4;
		req.offs = -1;
		ioctl(m_fd, PS2PAD_IOCMODEINFO, &req);
		s_modeCount = req.result;
		if (req.result == 0) {
			m_state = 99;
			break;
		}
		m_state = m_state + 1;
		break;
	}
	case 41:
		m_mode.offs = 1;
		m_mode.lock = 3;
		ioctl(m_fd, PS2PAD_IOCSETMODE, &m_mode);
		m_state = m_state + 1;
		break;
	case 42:
		ioctl(m_fd, PS2PAD_IOCGETREQSTAT, &s_setModeStat);
		if (s_setModeStat == 1)
			m_state = 0;
		if (s_setModeStat != 0)
			break;
		m_analog = 1;
		m_state = 70;
		break;
	case 70:
		m_analog = 1;
		if (myPadGetMode() == PAD_MODE_ANALOG) {
			/* open-bn: Pad Mode analog: out of the pressure mode, if in it */
			ioctl(m_fd, PS2PAD_IOCEXITPRESSMODE);
			m_state = 80;
			break;
		}
		ioctl(m_fd, PS2PAD_IOCPRESSMODEINFO, &s_pressModeInfo);
		if (s_pressModeInfo != 1) {
			m_state = 99;
			break;
		}
		m_state = 76;
		break;
	case 76:
		ioctl(m_fd, PS2PAD_IOCENTERPRESSMODE);
		m_state = m_state + 1;
		break;
	case 77:
		ioctl(m_fd, PS2PAD_IOCGETREQSTAT, &s_pressModeStat);
		if (s_pressModeStat == 1) {
			/* The pad says it has a pressure mode but refuses to enter
			   it (the 8BitDo Retro Receiver for PS does, until its
			   SELECT+UP+R1+L1 combo). The original started over from 0
			   for ever, never reading the buttons; after a few tries,
			   use the pad in plain analog mode, as for a pad without
			   pressures (state 70). */
			if (++s_pressFails[m_port][m_slot] < PAD_PRESS_TRIES)
				m_state = 0;
			else
				m_state = 99;
			break;
		}
		if (s_pressModeStat == 0) {
			s_pressFails[m_port][m_slot] = 0;
			m_pressMode = 1;
			m_state = 80;
			break;
		}
		m_retry = m_retry + 1;
		if (m_retry < 31)
			break;
		m_state = 0;
		break;
	case 80:
		m_actAlign.len = 6;
		memset(m_actAlign.data, 0, sizeof m_actAlign.data);
		memcpy(m_actAlign.data, m_actAlignData, sizeof m_actAlignData);
		ioctl(m_fd, PS2PAD_IOCSETACTALIGN, &m_actAlign);
		m_state = m_state + 1;
		break;
	case 81:
		ioctl(m_fd, PS2PAD_IOCGETREQSTAT, &s_actAlignStat);
		if (s_actAlignStat == 1) {
			/* The pad refused the actuator layout (no motors, or an
			   adapter that does not take the command): go on without
			   rumble. The original went back to 0 here, which loops for
			   ever on such a pad and never reads its buttons. */
			m_state = 99;
			break;
		}
		if (s_actAlignStat != 0) {
			m_retry = m_retry + 1;
			if (m_retry < 31)
				break;
			m_state = 99;
			break;
		}
		m_state = m_state + 1;
		break;
	case 82:
		s_initActReq.count = 6;
		s_initActReq.act = m_act;
		ioctl(m_fd, PS2PAD_IOCSETACT, &s_initActReq);
		m_state = m_state + 1;
		break;
	case 83:
		ioctl(m_fd, PS2PAD_IOCGETREQSTAT, &s_setActStat);
		if (s_setActStat == 1) {
			/* Failed: send again, but give up after 31 tries (the
			   original resent for ever, the buttons never read). */
			m_retry = m_retry + 1;
			m_state = m_retry < 31 ? m_state - 1 : 99;
			break;
		}
		if (s_setActStat == 0) {
			m_state = 99;
			break;
		}
		m_retry = m_retry + 1;
		if (m_retry < 31)
			break;
		m_state = 99;
		break;
	default:
		ioctl(m_fd, PS2PAD_IOCGETSTAT, &m_readMode);
		if (m_slot == 0)
			UsbPad_SetPortPad(m_port, m_readMode != PS2PAD_STAT_NOTCON);
		if (m_readMode == 3)
			m_state = 0;
		if (m_readMode == 0)
			m_state = 0;
		if (m_readMode != 1)
			break;
		pad_button_read(force);
		if (m_lastMode != 0 && m_lastMode != m_prevMode) {
			m_lastMode = 0;
			m_state = 0;
		}
		m_lastMode = m_prevMode;
		break;
	}
	if (m_state != oldState || m_readMode != oldReadMode || m_prevMode != oldMode || s_padDebug < 0)
		pad_debug("port %d slot %d: state %d -> %d, port stat %d, id %d, "
		          "mode byte 0x%02x, req stat %d\n",
		    m_port, m_slot, oldState, m_state, m_readMode, m_padId, m_prevMode,
		    oldState == 42                       ? s_setModeStat
		        : oldState == 70                 ? s_pressModeInfo
		        : oldState == 77                 ? s_pressModeStat
		        : oldState == 81                 ? s_actAlignStat
		        : oldState == 83                 ? s_setActStat
		        : oldState == 40                 ? s_modeCount
		        : oldState == 1 || oldState == 2 ? m_modeInfo.result
		                                         : -1);
	_MakeSmooth();
}

/* Sets the force of actuator actNo (clamped to 255) and always sends the whole
 * m_act array with an ioctl (PS2PAD_IOC_SETACTALIGN); ignores actNo >= 6. */
void myPad::SetAct(int actNo, int strength)
{
	if (actNo < 6) {
		if (strength > 255)
			strength = 255;
		m_act.b[actNo] = strength;
		s_actReq.count = 6;
		s_actReq.act = m_act;
		ioctl(m_fd, PS2PAD_IOCSETACT, &s_actReq);
	}
}

/* Angle of the stick from its centre: atan2(x - 128, 128 - y). */
float myPad::CalcStickAngle(unsigned char x, unsigned char y)
{
	float fx = (float)((int)x - 128);
	float fy = (float)(128 - (int)y);
	return (float)atan2(fx, fy);
}

/* Stick tilt: sqrt(dx*dx + dy*dy) / 128. */
float myPad::CalcStickSlantAngle(unsigned char x, unsigned char y)
{
	int dx = x - 128;
	int dy = y - 128;

	dx *= dx;
	dy *= dy;
	return (float)(sqrt((double)(float)(dx + dy)) * 0.0078125);
}

/*
 * Reads a pad packet (32 bytes at this+24), swaps its circle and cross when
 * cross confirms, merges the buttons read with the caller's `force` mask (the
 * remote and the keyboard, already given as the buttons the pages read),
 * computes the press/release edges, runs the auto-repeat state machine and
 * integrates the two analogue sticks into a floating-point position.
 * Packet (mode 0x79): +0 status (0 = valid), +1 mode, +2..3 buttons (active
 * low, the PAD_* bits), +4 RX +5 RY +6 LX +7 LY, +8..19 pressures of right,
 * left, up, down, triangle, circle, cross, square, L1, R1, L2, R2. A button
 * forced by `force` gets pressure 0xff.
 * Stick integration: pos += sign(d) * d * d * 0.002f, clamped to [0, 640] on
 * X and [0, 896] on Y; the integer copy is (int)(pos + 0.5f).
 */
void myPad::pad_button_read(unsigned short force)
{
	myPadBtn cur;
	myPadBtn prevBtn;
	myPadBtn chg;
	unsigned short raw;
	int merged;
	short dx, dy;
	unsigned char c;
	int sw;
	int preswapped;

	if (m_readMode == 1) {
		int n = read(m_fd, &m_bufStat, 32);

		if (n == 0)
			return;
		if (m_bufStat != 0)
			return;
		/* Only a packet just read: after a failed read (-1) the buffer holds the
		   last one, already swapped. Its pressures (m_neutral starts at +4) only
		   when the packet has them. Cross confirms as swap_cross_circle says;
		   a pad that already sends them swapped (the 8BitDo receiver in white
		   mode) follows the setting the other way round: left as it is for
		   cross, swapped back for circle. */
		sw = swap_cross_circle();
		preswapped = s_pressFails[m_port][m_slot] >= PAD_PRESS_TRIES;
		if (n > 0 && (sw == 1 || (sw == 2 && !preswapped) || (sw == 0 && preswapped))) {
			m_bufBtn = padSwapEnter(m_bufBtn);
			if (n > 4 + PRESS_CROSS) {
				c = m_neutral[PRESS_CIRCLE];
				m_neutral[PRESS_CIRCLE] = m_neutral[PRESS_CROSS];
				m_neutral[PRESS_CROSS] = c;
			}
		}
	} else {
		m_bufStat = 0;
		m_bufBtn = 0xffff;
		m_neutral[0] = 128;
		m_neutral[1] = 128;
		m_neutral[2] = 128;
		m_neutral[3] = 128;
		m_neutral[4] = 0;
		m_neutral[5] = 0;
		m_neutral[6] = 0;
		m_neutral[7] = 0;
		m_neutral[8] = 0;
		m_neutral[9] = 0;
		m_neutral[10] = 0;
		m_neutral[11] = 0;
		m_neutral[12] = 0;
		m_neutral[13] = 0;
		m_neutral[14] = 0;
		m_neutral[15] = 0;
		m_bufMode = m_prevMode;
	}
	raw = m_bufBtn;
	/* a USB pad given to this port, swapped as the settings say */
	if (m_slot == 0)
		UsbPad_Merge(m_port, &raw, m_neutral, swap_cross_circle() != 0);
	merged = force | ~raw;
	m_prevBtn = m_buttons[0].w;
	m_buttons[0].w = merged;
	m_prevMode = m_bufMode;
	if ((m_buttons[0].w & 0x80) && (m_buttons[0].w & 0x20))
		m_buttons[0].w = merged & 0xffdf;
	if ((m_buttons[0].w & 0x10) && (m_buttons[0].w & 0x40))
		m_buttons[0].w = m_buttons[0].w & 0xffbf;

	if (force != 0) {
		{
			int r = m_neutral[4];
			int t = r | 0xff;

			if ((force & 0x20) == 0)
				t = r;
			m_neutral[4] = t;
		}
		{
			int r = m_neutral[5];
			int t = r | 0xff;

			if ((force & 0x80) == 0)
				t = r;
			m_neutral[5] = t;
		}
		{
			int r = m_neutral[6];
			int t = r | 0xff;

			if ((force & 0x10) == 0)
				t = r;
			m_neutral[6] = t;
		}
		{
			int r = m_neutral[7];
			int t = r | 0xff;

			if ((force & 0x40) == 0)
				t = r;
			m_neutral[7] = t;
		}
		{
			int r = m_neutral[9];
			int t = r | 0xff;

			if ((force & 0x2000) == 0)
				t = r;
			m_neutral[9] = t;
		}
		{
			int r = m_neutral[11];
			int t = r | 0xff;

			if ((force & 0x8000) == 0)
				t = r;
			m_neutral[11] = t;
		}
		{
			int r = m_neutral[8];
			int t = r | 0xff;

			if ((force & 0x1000) == 0)
				t = r;
			m_neutral[8] = t;
		}
		{
			int r = m_neutral[10];
			int t = r | 0xff;

			if ((force & 0x4000) == 0)
				t = r;
			m_neutral[10] = t;
		}
		{
			int r = m_neutral[12];
			int t = r | 0xff;

			if ((force & 0x400) == 0)
				t = r;
			m_neutral[12] = t;
		}
		{
			int r = m_neutral[14];
			int t = r | 0xff;

			if ((force & 0x100) == 0)
				t = r;
			m_neutral[14] = t;
		}
		{
			int r = m_neutral[13];
			int t = r | 0xff;

			if ((force & 0x800) == 0)
				t = r;
			m_neutral[13] = t;
		}
		{
			int r = m_neutral[15];
			int t = r | 0xff;

			if ((force & 0x200) == 0)
				t = r;
			m_neutral[15] = t;
		}
	}

	cur = m_buttons[0];
	prevBtn.w = m_prevBtn;
	chg.w = cur.w ^ prevBtn.w;
	m_buttons[2].w = cur.w & chg.w;
	m_buttons[3].w = prevBtn.w & chg.w;
	switch (m_repeatState) {
	case 0:
		if (cur.w == 0)
			break;
		m_repeatBtn = cur.w;
		m_repeatCount = 10;
		m_repeatState = 1;
		goto emitRepeat;
	case 1:
		if ((m_repeatBtn & cur.w) != 0) {
			m_repeatCount--;
			if (m_repeatCount > 0)
				break;
			m_repeatCount = 2;
			m_repeatState = 2;
			break;
		}
		m_repeatState = 0;
		goto emitRepeat;
	case 2:
		if ((m_repeatBtn & cur.w) != 0) {
			m_repeatCount--;
			if (m_repeatCount != 0)
				break;
			m_repeatCount = 2;
			goto emitRepeat;
		}
		m_repeatState = 0;
		goto emitRepeat;
	default:
		goto repeatDone;
	}
	m_buttons[1].w = 0;
	goto repeatDone;
emitRepeat:
	m_buttons[1].w = cur.w;
repeatDone:

	if (m_analog == 0) {
		unsigned char *p = &m_bufStat;

		p[4] = 128;
		p[5] = 128;
		p[6] = 128;
		m_neutral[3] = 128;
	}
	m_buttonHistory[0] = m_buttonHistory[1];
	m_buttonHistory[1] = m_buttons[0].w & 2;
	m_buttonHistory[2] = m_buttonHistory[3];
	m_buttonHistory[3] = m_buttons[0].w & 0x400;
	m_buttonHistory[4] = m_buttonHistory[5];
	m_buttonHistory[5] = m_buttons[0].w & 0x100;
	m_togglePrev = m_toggle;
	if (m_buttons[2].w & 2)
		m_toggle = m_toggle ^ 1;

	dx = 0;
	dy = 0;
	c = m_neutral[2];
	if (c < 108)
		dx = c - 108;
	else if (c >= 149)
		dx = c - 148;
	c = m_neutral[3];
	if (c < 108)
		dy = c - 108;
	else if (c >= 149)
		dy = c - 148;

	{
		float fx = (float)dx;
		float sx = 1.0f;

		m_floatArr[0] = m_floatArr[1];
		if (fx < 0.0f)
			sx = -1.0f;
		m_floatArr[1] = m_floatArr[1] + sx * fx * fx * 0.002f;
		if (m_floatArr[1] < 0.0f)
			m_floatArr[1] = 0.0f;
		else if (m_floatArr[1] > 640.0f)
			m_floatArr[1] = 640.0f;
		m_leftXPrev = m_leftX;
		m_leftX = (int)(m_floatArr[1] + 0.5f);
	}

	{
		float fy = (float)dy;
		float sy = 1.0f;

		m_floatArr[2] = m_floatArr[3];
		if (fy < 0.0f)
			sy = -1.0f;
		m_floatArr[3] = m_floatArr[3] + sy * fy * fy * 0.002f;
		if (m_floatArr[3] < 0.0f)
			m_floatArr[3] = 0.0f;
		else if (m_floatArr[3] > 896.0f)
			m_floatArr[3] = 896.0f;
		m_leftYPrev = m_leftY;
		m_leftY = (int)(m_floatArr[3] + 0.5f);
	}

	dx = 0;
	dy = 0;
	c = m_neutral[0];
	if (c < 108)
		dx = c - 108;
	else if (c >= 149)
		dx = c - 148;
	c = m_neutral[1];
	if (c < 108)
		dy = c - 108;
	else if (c >= 149)
		dy = c - 148;

	{
		float fx = (float)dx;
		float sx = 1.0f;

		m_floatArr[4] = m_floatArr[5];
		if (fx < 0.0f)
			sx = -1.0f;
		m_floatArr[5] = m_floatArr[5] + sx * fx * fx * 0.002f;
		if (m_floatArr[5] < 0.0f)
			m_floatArr[5] = 0.0f;
		else if (m_floatArr[5] > 640.0f)
			m_floatArr[5] = 640.0f;
		m_rightXPrev = m_rightX;
		m_rightX = (int)(m_floatArr[5] + 0.5f);
	}

	{
		float fy = (float)dy;
		float sy = 1.0f;

		m_floatArr[6] = m_floatArr[7];
		if (fy < 0.0f)
			sy = -1.0f;
		m_floatArr[7] = m_floatArr[7] + sy * fy * fy * 0.002f;
		if (m_floatArr[7] < 0.0f)
			m_floatArr[7] = 0.0f;
		else if (m_floatArr[7] > 896.0f)
			m_floatArr[7] = 896.0f;
		m_rightYPrev = m_rightY;
		m_rightY = (int)(m_floatArr[7] + 0.5f);
	}
}

/* Exponential moving average over 16 channels: the first 4 (analogue axes)
 * with alpha 1/4, the other 12 (pressure-sensitive buttons) with alpha 1/16.
 * The filtered values accumulate in m_axisSmooth/m_pressSmooth and are mirrored in
 * m_axis/m_press; the raw values are read from m_neutral in the order
 * 3,2,1,0,4,5,6,7,9,11,8,10,12,14,13,15. */
void myPad::_MakeSmooth()
{
	m_axisSmooth[0] += (m_neutral[3] - m_axisSmooth[0]) >> 2;
	m_axis[0] = m_axisSmooth[0];
	m_axisSmooth[1] += (m_neutral[2] - m_axisSmooth[1]) >> 2;
	m_axis[1] = m_axisSmooth[1];
	m_axisSmooth[2] += (m_neutral[1] - m_axisSmooth[2]) >> 2;
	m_axis[2] = m_axisSmooth[2];
	m_axisSmooth[3] += (m_neutral[0] - m_axisSmooth[3]) >> 2;
	m_axis[3] = m_axisSmooth[3];
	m_pressSmooth[0] += (m_neutral[4] - m_pressSmooth[0]) >> 4;
	m_press[0] = m_pressSmooth[0];
	m_pressSmooth[1] += (m_neutral[5] - m_pressSmooth[1]) >> 4;
	m_press[1] = m_pressSmooth[1];
	m_pressSmooth[2] += (m_neutral[6] - m_pressSmooth[2]) >> 4;
	m_press[2] = m_pressSmooth[2];
	m_pressSmooth[3] += (m_neutral[7] - m_pressSmooth[3]) >> 4;
	m_press[3] = m_pressSmooth[3];
	m_pressSmooth[4] += (m_neutral[9] - m_pressSmooth[4]) >> 4;
	m_press[4] = m_pressSmooth[4];
	m_pressSmooth[5] += (m_neutral[11] - m_pressSmooth[5]) >> 4;
	m_press[5] = m_pressSmooth[5];
	m_pressSmooth[6] += (m_neutral[8] - m_pressSmooth[6]) >> 4;
	m_press[6] = m_pressSmooth[6];
	m_pressSmooth[7] += (m_neutral[10] - m_pressSmooth[7]) >> 4;
	m_press[7] = m_pressSmooth[7];
	m_pressSmooth[8] += (m_neutral[12] - m_pressSmooth[8]) >> 4;
	m_press[8] = m_pressSmooth[8];
	m_pressSmooth[9] += (m_neutral[14] - m_pressSmooth[9]) >> 4;
	m_press[9] = m_pressSmooth[9];
	m_pressSmooth[10] += (m_neutral[13] - m_pressSmooth[10]) >> 4;
	m_press[10] = m_pressSmooth[10];
	m_pressSmooth[11] += (m_neutral[15] - m_pressSmooth[11]) >> 4;
	m_press[11] = m_pressSmooth[11];
}

/* Resets the buttons, the auto-repeat state and the analogue values of the
 * packet (sticks to 128 = centre, pressures to 0). */
void myPad::_InitButtonValues()
{
	unsigned char *p = &m_bufStat;
	m_buttons[3].w = 0;
	m_buttons[2].w = 0;
	m_buttons[1].w = 0;
	m_buttons[0].w = 0;
	m_repeatState = 0;
	m_repeatBtn = 0;
	m_repeatCount = 0;
	m_prevBtn = 0;
	p[4] = 128;
	p[5] = 128;
	p[6] = 128;
	m_neutral[3] = 128;
	p[19] = 0;
	p[17] = 0;
	p[18] = 0;
	p[16] = 0;
	p[14] = 0;
	p[12] = 0;
	p[15] = 0;
	p[13] = 0;
	p[11] = 0;
	p[10] = 0;
	p[9] = 0;
	m_neutral[4] = 0;
}

/* Two identical blocks {int[4] = 128; int[12] = 0}, one per analogue axis pair. */
void myPad::_InitButtonValues2()
{
	m_axisSmooth[3] = 128;
	m_axisSmooth[2] = 128;
	m_axisSmooth[1] = 128;
	m_axisSmooth[0] = 128;
	m_pressSmooth[11] = 0;
	m_pressSmooth[10] = 0;
	m_pressSmooth[9] = 0;
	m_pressSmooth[8] = 0;
	m_pressSmooth[7] = 0;
	m_pressSmooth[6] = 0;
	m_pressSmooth[5] = 0;
	m_pressSmooth[4] = 0;
	m_pressSmooth[3] = 0;
	m_pressSmooth[2] = 0;
	m_pressSmooth[1] = 0;
	m_pressSmooth[0] = 0;
	m_axis[3] = 128;
	m_axis[2] = 128;
	m_axis[1] = 128;
	m_axis[0] = 128;
	m_press[11] = 0;
	m_press[10] = 0;
	m_press[9] = 0;
	m_press[8] = 0;
	m_press[7] = 0;
	m_press[6] = 0;
	m_press[5] = 0;
	m_press[4] = 0;
	m_press[3] = 0;
	m_press[2] = 0;
	m_press[1] = 0;
	m_press[0] = 0;
}
