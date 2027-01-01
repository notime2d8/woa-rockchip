/*++

    trace.h, WPP compiled out (Vita Pro UHS-I test build; reused for the Nova WoR build).

    The Wine toolchain has no tracewpp.exe, so build_dwcmshc.py puts this
    file in place of dwcmshc/trace.h: the WPP recorder calls become no-ops
    and the MSHC_LOG_* macros expand to nothing. Nothing else changes.

--*/

#pragma once

extern "C" {
#include <WppRecorder.h>
} // extern "C"

#define MSHC_RECORDER_TOTAL_BUFFER_SIZE       (PAGE_SIZE)
#define MSHC_RECORDER_ERROR_PARTITION_SIZE    (MSHC_RECORDER_TOTAL_BUFFER_SIZE / 4)
#define MSHC_DBG_PRINT_PREFIX      "dwcmshc"
#define MSHC_RECORDER_LOG_ID       "MSHC#%x"
#define MSHC_COMPONENT_ID          DPFLTR_IHVBUS_ID

extern BOOLEAN gCrashdumpMode;
extern BOOLEAN gBreakOnError;

#define SLOTEXT_PA(SLOTEXT)   ((SLOTEXT) ? ((PMSHC_EXTENSION)SLOTEXT)->PhysicalAddress : NULL)

#define WPP_INIT_TRACING(...)           ((void)0)
#define WPP_CLEANUP(...)                ((void)0)

#undef WppRecorderIsDefaultLogAvailable
#undef WppRecorderConfigure
#undef WppRecorderLogGetDefault
#undef WppRecorderLogCreate
#undef WppRecorderLogDelete
#define WppRecorderIsDefaultLogAvailable()  FALSE
#define WppRecorderConfigure(Params)        ((void)(Params))
#define WppRecorderLogGetDefault()          ((RECORDER_LOG)NULL)
#define WppRecorderLogCreate(Params, Log)   ((void)(Params), *(Log) = (RECORDER_LOG)NULL, (NTSTATUS)STATUS_NOT_SUPPORTED)
#define WppRecorderLogDelete(Log)           ((void)(Log))

#define MSHC_LOG_INFO(...)      ((void)0)
#define MSHC_LOG_TRACE(...)     ((void)0)
#define MSHC_LOG_WARN(...)      ((void)0)
#define MSHC_LOG_ERROR(...)     ((void)0)
#define MSHC_LOG_ENTER(...)     ((void)0)
#define MSHC_LOG_EXIT(...)      ((void)0)
