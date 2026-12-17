// Stands in for libusb: calls ioctl the way its event loop does. With NO_IOCTL, a libusb of unknown layout.
#include <linux/usbdevice_fs.h>
#include <sys/ioctl.h>

extern "C" __attribute__((visibility("default"))) int fake_reap(unsigned long request, usbdevfs_urb **urb)
{
#ifdef NO_IOCTL
    return request && urb ? -1 : 0;
#else
    return ioctl(7, request, urb);
#endif
}
