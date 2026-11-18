/*
 * Compatibility declarations for Microsoft's public d3d10umddi.h header.
 * The WDK NuGet distribution references the private dxmini.h header but does
 * not ship it. The public D3D10 UMD declarations only need these opaque
 * kernel-memory and SAL annotation tokens in this user-mode build.
 */
#ifndef OSVGPU_DXMINI_COMPAT_H
#define OSVGPU_DXMINI_COMPAT_H
#ifndef _Maybenull_
#define _Maybenull_
#endif
typedef struct _MDL MDL;
typedef MDL *PMDL;
typedef LONG NTSTATUS;
#endif
