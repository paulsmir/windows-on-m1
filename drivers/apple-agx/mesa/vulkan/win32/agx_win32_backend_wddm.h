/* The D3DKMT thunks the WDDM backend uses; a test can replace them. There is
 * none that creates a context or submits. */
#ifndef AGX_WIN32_BACKEND_WDDM_H
#define AGX_WIN32_BACKEND_WDDM_H

#include <windows.h>
#include <bcrypt.h> /* NTSTATUS */
#include <d3dkmthk.h>

#define AGX_WDDM_THUNKS(X)                                                     \
   X(EnumAdapters2, PFND3DKMT_ENUMADAPTERS2)                                   \
   X(CloseAdapter, PFND3DKMT_CLOSEADAPTER)                                     \
   X(QueryAdapterInfo, PFND3DKMT_QUERYADAPTERINFO)                             \
   X(CreateDevice, PFND3DKMT_CREATEDEVICE)                                     \
   X(DestroyDevice, PFND3DKMT_DESTROYDEVICE)                                   \
   X(CreatePagingQueue, PFND3DKMT_CREATEPAGINGQUEUE)                           \
   X(DestroyPagingQueue, PFND3DKMT_DESTROYPAGINGQUEUE)                         \
   X(WaitForSynchronizationObjectFromCpu,                                      \
     PFND3DKMT_WAITFORSYNCHRONIZATIONOBJECTFROMCPU)                            \
   X(CreateAllocation2, PFND3DKMT_CREATEALLOCATION)                            \
   X(DestroyAllocation2, PFND3DKMT_DESTROYALLOCATION2)                         \
   X(MakeResident, PFND3DKMT_MAKERESIDENT)                                     \
   X(Lock2, PFND3DKMT_LOCK2)                                                   \
   X(Unlock2, PFND3DKMT_UNLOCK2)                                               \
   X(ReserveGpuVirtualAddress, PFND3DKMT_RESERVEGPUVIRTUALADDRESS)             \
   X(MapGpuVirtualAddress, PFND3DKMT_MAPGPUVIRTUALADDRESS)                     \
   X(FreeGpuVirtualAddress, PFND3DKMT_FREEGPUVIRTUALADDRESS)                   \
   X(CreateSynchronizationObject2, PFND3DKMT_CREATESYNCHRONIZATIONOBJECT2)     \
   X(DestroySynchronizationObject, PFND3DKMT_DESTROYSYNCHRONIZATIONOBJECT)     \
   X(SignalSynchronizationObjectFromCpu,                                       \
     PFND3DKMT_SIGNALSYNCHRONIZATIONOBJECTFROMCPU)                             \
   X(GetDeviceState, PFND3DKMT_GETDEVICESTATE)

struct agx_wddm_thunks {
#define FIELD(name, type) type name;
   AGX_WDDM_THUNKS(FIELD)
#undef FIELD
};

/* Before the first agx_win32_open, instead of the exports of gdi32.dll. */
void agx_wddm_set_thunks(const struct agx_wddm_thunks *thunks);

#endif
