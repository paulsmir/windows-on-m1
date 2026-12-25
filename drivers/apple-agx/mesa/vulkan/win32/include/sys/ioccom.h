/* Command numbers for the DRM UAPI headers on Windows. Nothing here reaches a
 * kernel: the numbers only select a case in agx_win32_kernel. The direction is
 * kept in bits 29-30 so that every value fits the int enumerators of the
 * Microsoft ABI (asahi_drm.h puts them in an enum). */
#ifndef AGX_WIN32_SYS_IOCCOM_H
#define AGX_WIN32_SYS_IOCCOM_H

#define AGX_WIN32_IOC(dir, group, number, size) \
   ((int)(((unsigned)(dir) << 29) | (((unsigned)(size) & 0x1fffu) << 16) | \
          ((unsigned)(group) << 8) | (unsigned)(number)))
#define _IO(group, number)         AGX_WIN32_IOC(0, group, number, 0)
#define _IOR(group, number, type)  AGX_WIN32_IOC(1, group, number, sizeof(type))
#define _IOW(group, number, type)  AGX_WIN32_IOC(2, group, number, sizeof(type))
#define _IOWR(group, number, type) AGX_WIN32_IOC(3, group, number, sizeof(type))

#endif
