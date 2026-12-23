/* Immutable direct-slot shader resource dimension requirements.
 * SPDX-License-Identifier: MIT
 */
#ifndef DXBC_RESOURCES_H
#define DXBC_RESOURCES_H
#include <stdint.h>
#define DXBC_RESOURCE_SLOTS 128
/* OTHER deliberately preserves legacy non-cube view handling. */
enum dxbc_srv_dimension {
   DXBC_SRV_UNUSED = 0,
   DXBC_SRV_OTHER = 1,
   DXBC_SRV_CUBE = 2,
   DXBC_SRV_CUBE_ARRAY = 3,
   DXBC_SRV_3D = 4,
   DXBC_SRV_1D = 5,
   DXBC_SRV_1D_ARRAY = 6,
};
#define DXBC_UAV_DIMENSION_SLOTS 8
/* dxbc_nir_uav_no_store (dxbc_to_nir.h), next to one bit per u-slot */
#define DXBC_NIR_NO_TABLE_STORE 0x80000000u
enum dxbc_uav_dimension {
   DXBC_UAV_UNUSED = 0,
   DXBC_UAV_OTHER = 1,
   DXBC_UAV_1D = 2,
   DXBC_UAV_1D_ARRAY = 3,
};
#endif
