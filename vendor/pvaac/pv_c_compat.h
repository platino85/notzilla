/* NotZilla 98: lets the PacketVideo AAC decoder (written as C in .cpp files)
   build as plain C99 */
#ifndef PV_C_COMPAT_H
#define PV_C_COMPAT_H
#include <stdbool.h>
#ifndef OSCL_IMPORT_REF
#define OSCL_IMPORT_REF
#endif
#ifndef OSCL_UNUSED_ARG
#define OSCL_UNUSED_ARG(x) ((void)(x))
#endif
#ifndef OSCL_EXPORT_REF
#define OSCL_EXPORT_REF
#endif
#endif
