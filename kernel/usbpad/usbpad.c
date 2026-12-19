/*
 * usbpad: keeps USB game pads away from the HID driver of the PSBBN kernel
 * (Linux 2.4.17_mvl21), whose 32-byte report buffer drops every report of a
 * DualShock 3, DualShock 4 or DualSense. bn reads the pads itself through
 * usbdevfs (src/input/usbpad.cpp).
 *
 * HID is built into the kernel and registered first, so it would always win a
 * new pad. On load this module registers its own driver, then takes HID off
 * the driver list and puts it back behind it: the pads HID held, and every pad
 * plugged in later, come here; HID takes back everything else (keyboards,
 * mice). The module only holds a pad: USBDEVFS_IOCTL with USBPAD_RELEASE on
 * the pad's interface lets it go, so that usbdevfs can claim it for bn.
 * Unloading hands the pads it still holds back to HID.
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/errno.h>
#include <linux/slab.h>
#include <linux/list.h>
#include <linux/string.h>
#include <linux/smp_lock.h>
#include <linux/usb.h>
#include <asm/ioctl.h>

#define USBPAD_RELEASE _IO('U', 0x70)

MODULE_DESCRIPTION("Holds USB game pads for bn's usbdevfs reader");
MODULE_LICENSE("GPL");

#define HID_IF(vend, prod) \
	{ match_flags: USB_DEVICE_ID_MATCH_DEVICE | USB_DEVICE_ID_MATCH_INT_CLASS, \
	  idVendor: (vend), idProduct: (prod), bInterfaceClass: 3 }

/* Same list as s_ids in src/input/usbpad.cpp (Xbox 360 pads are not HID). */
static struct usb_device_id usbpad_ids[] = {
	HID_IF(0x054c, 0x0268), /* DualShock 3 */
	HID_IF(0x054c, 0x05c4), /* DualShock 4 */
	HID_IF(0x054c, 0x09cc), /* DualShock 4, second model */
	HID_IF(0x054c, 0x0ba0), /* DualShock 4 wireless adaptor */
	HID_IF(0x146b, 0x0d05), /* Bigben PS4 Compact Controller */
	HID_IF(0x0f0d, 0x00ee), /* Hori PS4 Mini */
	HID_IF(0x054c, 0x0ce6), /* DualSense */
	HID_IF(0x054c, 0x0df2), /* DualSense Edge */
	HID_IF(0x28de, 0x1302), /* Steam Controller (2026), cable */
	HID_IF(0x28de, 0x1304), /* Steam Controller (2026) wireless receiver */
	HID_IF(0x28de, 0x1305), /* Steam Controller (2026) wireless receiver */
	{ }
};

static struct usb_driver usbpad_driver;

/* The interface probed, so that release can find it: the core does not pass
   the interface number to ioctl. */
struct held {
	struct usb_device *dev;
	unsigned int ifnum;
};

static void *usbpad_probe(struct usb_device *dev, unsigned int ifnum, const struct usb_device_id *id)
{
	struct held *h = kmalloc(sizeof *h, GFP_KERNEL);

	if (h == NULL)
		return NULL;
	h->dev = dev;
	h->ifnum = ifnum;
	info("usbpad: holding %04x:%04x interface %u for bn", dev->descriptor.idVendor,
	     dev->descriptor.idProduct, ifnum);
	return h;
}

static void usbpad_disconnect(struct usb_device *dev, void *ptr)
{
	kfree(ptr);
}

/* Lets go of every interface of dev this driver holds. */
static int usbpad_ioctl(struct usb_device *dev, unsigned int code, void *buf)
{
	int i, n = 0;

	if (code != USBPAD_RELEASE)
		return -ENOIOCTLCMD;
	if (dev->actconfig == NULL)
		return -ENODEV;
	for (i = 0; i < dev->actconfig->bNumInterfaces; i++) {
		struct usb_interface *intf = &dev->actconfig->interface[i];

		if (intf->driver == &usbpad_driver) {
			kfree(intf->private_data);
			usb_driver_release_interface(&usbpad_driver, intf);
			n++;
		}
	}
	return n > 0 ? 0 : -ENODEV;
}

static struct usb_driver usbpad_driver = {
	name: "usbpad",
	probe: usbpad_probe,
	disconnect: usbpad_disconnect,
	ioctl: usbpad_ioctl,
	id_table: usbpad_ids,
};

static int __init usbpad_init(void)
{
	struct list_head *l;
	struct usb_driver *hid = NULL;
	int ret = usb_register(&usbpad_driver);

	if (ret < 0)
		return ret;
	/* usb_register put this driver at the end of the list, behind HID */
	lock_kernel();
	for (l = usbpad_driver.driver_list.next; l != &usbpad_driver.driver_list; l = l->next) {
		struct usb_driver *d = list_entry(l, struct usb_driver, driver_list);

		if (d->name != NULL && strcmp(d->name, "hid") == 0)
			hid = d;
	}
	unlock_kernel();
	if (hid == NULL) {
		warn("usbpad: no HID driver found, holding only the pads nobody has");
		return 0;
	}
	/* Each interface HID lets go of looks for a new driver: the pads find this
	   one; the rest find none until HID is registered again, behind us. */
	usb_deregister(hid);
	usb_register(hid);
	return 0;
}

static void __exit usbpad_exit(void)
{
	/* the interfaces still held look for another driver: HID */
	usb_deregister(&usbpad_driver);
}

module_init(usbpad_init);
module_exit(usbpad_exit);
