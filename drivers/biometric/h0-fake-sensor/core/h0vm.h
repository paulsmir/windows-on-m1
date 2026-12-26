/* h0vm.h - reads the SMBIOS strings that Windows publishes and asks h0core whether they are a VM's. */
#ifndef H0VM_H
#define H0VM_H

#include <windows.h>

#include "h0core.h"

static __inline BOOLEAN H0InKnownVm(void)
{
    static const WCHAR key[] = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    WCHAR maker[128] = L"", product[128] = L"";
    DWORD size = sizeof(maker);

    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"SystemManufacturer", RRF_RT_REG_SZ, NULL, maker, &size) != 0) {
        return FALSE;
    }
    size = sizeof(product);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, L"SystemProductName", RRF_RT_REG_SZ, NULL, product, &size) != 0) {
        return FALSE;
    }
    return h0_is_known_vm((const uint16_t *)maker, (const uint16_t *)product) != 0;
}

#endif
