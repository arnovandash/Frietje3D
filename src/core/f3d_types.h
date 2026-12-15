// Frietje3D core: base types and placement macros.
//
// The core is SDK-free. On the DS target the hot-path macros map to the
// libnds TCM section attributes. On any other target they expand to
// nothing, so the core also compiles and runs on the host for tests.
#ifndef F3D_TYPES_H
#define F3D_TYPES_H

#include <stddef.h>
#include <stdint.h>

#if defined(F3D_TARGET_NDS)
#include <nds/ndstypes.h>
#define F3D_HOT_CODE ITCM_CODE // function lives in the 32 KB ITCM
#define F3D_HOT_DATA DTCM_DATA // data lives in the 16 KB DTCM
#else
#define F3D_HOT_CODE
#define F3D_HOT_DATA
#endif

#define F3D_ALIGNED(n) __attribute__((aligned(n)))

// 32-bit ARM code in a Thumb build, for functions full of 64-bit multiplies:
// Thumb has no long multiply and calls a library routine for each one.
#if defined(__arm__)
#define F3D_ARM_CODE __attribute__((target("arm")))
#else
#define F3D_ARM_CODE
#endif

#endif // F3D_TYPES_H
