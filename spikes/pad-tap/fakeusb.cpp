// THROWAWAY. Stands in for libusb: calls ioctl the way its event loop does.
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>
extern "C" __attribute__((visibility("default"))) int fake_reap(usbdevfs_urb **urb) { return ioctl(7, USBDEVFS_REAPURBNDELAY, urb); }
