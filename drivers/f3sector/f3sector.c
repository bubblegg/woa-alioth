/* f3sector - lets old 32-bit programs read files directly on storage with 4096-byte sectors.
 *
 * Programs from the time of 512-byte disks open files with FILE_FLAG_NO_BUFFERING and read them in steps of 512 or 2048 bytes. Windows only allows multiples of the
 * storage's sector size there, 4096 bytes on this phone, and refuses the rest with ERROR_INVALID_PARAMETER: Just Cause 2 then loads for ever, Forged Alliance loses music.
 * This file system filter takes the "no buffering" wish off such an open, so the file is read through the normal file cache, where every start and length is fine.
 * Only: volumes with sectors above 512 bytes, 32-bit programs, files opened for reading alone. Nothing that writes is touched.
 *
 * Reads of such a file are also finished before the call returns. Just Cause 2 reads with ReadFileEx on one of seven worker threads and only that thread can take the result, the next
 * time it is alertable: right after the current job. If the read is still running then, the thread goes to sleep on a semaphore, and Windows may go on waking the other threads only: the
 * finished block is never taken and the game loads for ever. An overlapped read that is finished at once is normal for cached files, every program has to cope with it.
 */
#include <fltKernel.h>

DRIVER_INITIALIZE DriverEntry;
static PFLT_FILTER g_filter;

typedef struct { ULONG changed; } OPENED;   /* on every open this filter has changed */

#define WRITING (FILE_WRITE_DATA | FILE_APPEND_DATA | FILE_WRITE_ATTRIBUTES | FILE_WRITE_EA | DELETE | WRITE_DAC | WRITE_OWNER | GENERIC_WRITE | GENERIC_ALL | MAXIMUM_ALLOWED)

static FLT_PREOP_CALLBACK_STATUS FLTAPI pre_create(PFLT_CALLBACK_DATA d, PCFLT_RELATED_OBJECTS o, PVOID *ctx)
{
    const PFLT_PARAMETERS p = &d->Iopb->Parameters;
    const ULONG opt = p->Create.Options;

    UNREFERENCED_PARAMETER(ctx);
    if (!(opt & FILE_NO_INTERMEDIATE_BUFFERING) || (opt & (FILE_DIRECTORY_FILE | FILE_OPEN_BY_FILE_ID | FILE_DELETE_ON_CLOSE)) || d->RequestorMode != UserMode)
        return FLT_PREOP_SUCCESS_NO_CALLBACK;
    if ((opt >> 24) != FILE_OPEN || (d->Iopb->OperationFlags & (SL_OPEN_PAGING_FILE | SL_OPEN_TARGET_DIRECTORY)) || !p->Create.SecurityContext || (p->Create.SecurityContext->DesiredAccess & WRITING))
        return FLT_PREOP_SUCCESS_NO_CALLBACK;
    if (!o->FileObject || !o->FileObject->FileName.Length || !IoIs32bitProcess(NULL))   /* no name: the volume itself */
        return FLT_PREOP_SUCCESS_NO_CALLBACK;

    /* The I/O manager checks start and length of every read against this flag before any filter sees the read, so it has to go here, together with the option the file system looks at. */
    p->Create.Options = opt & ~FILE_NO_INTERMEDIATE_BUFFERING;
    o->FileObject->Flags &= ~FO_NO_INTERMEDIATE_BUFFERING;
    FltSetCallbackDataDirty(d);
    return FLT_PREOP_SUCCESS_WITH_CALLBACK;      /* to post_create, for changed opens only */
}

static FLT_POSTOP_CALLBACK_STATUS FLTAPI post_create(PFLT_CALLBACK_DATA d, PCFLT_RELATED_OBJECTS o, PVOID ctx, FLT_POST_OPERATION_FLAGS flags)
{
    OPENED *c;

    UNREFERENCED_PARAMETER(ctx);
    if ((flags & FLTFL_POST_OPERATION_DRAINING) || !NT_SUCCESS(d->IoStatus.Status) || d->IoStatus.Status == STATUS_REPARSE)
        return FLT_POSTOP_FINISHED_PROCESSING;
    if (NT_SUCCESS(FltAllocateContext(o->Filter, FLT_STREAMHANDLE_CONTEXT, sizeof *c, NonPagedPoolNx, (PFLT_CONTEXT *)&c))) {
        c->changed = 1;
        (void)FltSetStreamHandleContext(o->Instance, o->FileObject, FLT_SET_CONTEXT_KEEP_IF_EXISTS, c, NULL);   /* without it reads just stay as they are */
        FltReleaseContext(c);
    }
    return FLT_POSTOP_FINISHED_PROCESSING;
}

static FLT_PREOP_CALLBACK_STATUS FLTAPI pre_read(PFLT_CALLBACK_DATA d, PCFLT_RELATED_OBJECTS o, PVOID *ctx)
{
    OPENED *c;

    UNREFERENCED_PARAMETER(ctx);
    if (!FLT_IS_IRP_OPERATION(d) || d->RequestorMode != UserMode || KeGetCurrentIrql() != PASSIVE_LEVEL || FltIsOperationSynchronous(d))
        return FLT_PREOP_SUCCESS_NO_CALLBACK;
    if (!NT_SUCCESS(FltGetStreamHandleContext(o->Instance, o->FileObject, (PFLT_CONTEXT *)&c)))
        return FLT_PREOP_SUCCESS_NO_CALLBACK;
    FltReleaseContext(c);
    return FLT_PREOP_SYNCHRONIZE;      /* the filter manager waits for the end of the read in this thread */
}

static FLT_POSTOP_CALLBACK_STATUS FLTAPI post_read(PFLT_CALLBACK_DATA d, PCFLT_RELATED_OBJECTS o, PVOID ctx, FLT_POST_OPERATION_FLAGS flags)
{
    UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(flags);
    return FLT_POSTOP_FINISHED_PROCESSING;
}

static NTSTATUS FLTAPI attach(PCFLT_RELATED_OBJECTS o, FLT_INSTANCE_SETUP_FLAGS flags, DEVICE_TYPE dev, FLT_FILESYSTEM_TYPE fs)
{
    FLT_VOLUME_PROPERTIES v;
    ULONG n;
    const NTSTATUS st = FltGetVolumeProperties(o->Volume, &v, sizeof v, &n);

    UNREFERENCED_PARAMETER(flags);
    if (dev != FILE_DEVICE_DISK_FILE_SYSTEM || (fs != FLT_FSTYPE_NTFS && fs != FLT_FSTYPE_REFS && fs != FLT_FSTYPE_EXFAT && fs != FLT_FSTYPE_FAT))
        return STATUS_FLT_DO_NOT_ATTACH;
    if ((!NT_SUCCESS(st) && st != STATUS_BUFFER_OVERFLOW) || v.SectorSize <= 512)
        return STATUS_FLT_DO_NOT_ATTACH;
    return STATUS_SUCCESS;
}

static NTSTATUS FLTAPI detach_ok(PCFLT_RELATED_OBJECTS o, FLT_INSTANCE_QUERY_TEARDOWN_FLAGS flags)
{
    UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(flags);
    return STATUS_SUCCESS;
}

static NTSTATUS FLTAPI unload(FLT_FILTER_UNLOAD_FLAGS flags)
{
    UNREFERENCED_PARAMETER(flags);
    FltUnregisterFilter(g_filter);
    return STATUS_SUCCESS;
}

static const FLT_OPERATION_REGISTRATION g_ops[] = { { IRP_MJ_CREATE, 0, pre_create, post_create, NULL }, { IRP_MJ_READ, FLTFL_OPERATION_REGISTRATION_SKIP_PAGING_IO, pre_read, post_read, NULL }, { IRP_MJ_OPERATION_END, 0, NULL, NULL, NULL } };
static const FLT_CONTEXT_REGISTRATION g_ctx[] = { { FLT_STREAMHANDLE_CONTEXT, 0, NULL, sizeof(OPENED), 'cs3f', NULL, NULL, NULL }, { FLT_CONTEXT_END, 0, NULL, 0, 0, NULL, NULL, NULL } };
static const FLT_REGISTRATION g_reg = { sizeof(FLT_REGISTRATION), FLT_REGISTRATION_VERSION, 0, g_ctx, g_ops, unload, attach, detach_ok };

NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    NTSTATUS st;

    UNREFERENCED_PARAMETER(reg);
    ExInitializeDriverRuntime(DrvRtPoolNxOptIn);
    st = FltRegisterFilter(drv, &g_reg, &g_filter);
    if (NT_SUCCESS(st)) { st = FltStartFiltering(g_filter); if (!NT_SUCCESS(st)) FltUnregisterFilter(g_filter); }
    return st;
}