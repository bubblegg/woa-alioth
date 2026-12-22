/*
 * f3guard.h - TEMPORARY test-phase boot-loop breaker for new drivers (remove for the permanent package).
 * DriverEntry calls GuardEnter(): it counts unclean starts in Services\<drv>\Parameters\CrashGuard (flushed to disk)
 * and refuses to load once 2 starts in a row never reached GuardArm()'s 60 s stable point. GuardArm() (called once
 * the device works) clears the count after 60 s. Breaks a crash-at-boot loop without a PC-side recovery.
 */
#pragma once
static WCHAR g_guardBuf[300];
static UNICODE_STRING g_guardKey;
static WDFTIMER g_guardTimer;
EVT_WDF_TIMER GuardTimerFn;

static NTSTATUS GuardOpen(_Out_ PHANDLE h)
{
    OBJECT_ATTRIBUTES oa; ULONG disp;
    InitializeObjectAttributes(&oa, &g_guardKey, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    return ZwCreateKey(h, KEY_READ | KEY_WRITE, &oa, 0, NULL, REG_OPTION_NON_VOLATILE, &disp);
}

static VOID GuardWrite(_In_ HANDLE h, _In_ ULONG v)
{
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"CrashGuard");
    (VOID)ZwSetValueKey(h, &n, 0, REG_DWORD, &v, sizeof(v));
    (VOID)ZwFlushKey(h);
}

/* returns FALSE when the driver must not start */
static BOOLEAN GuardEnter(_In_ PUNICODE_STRING RegistryPath, _Out_ PULONG count)
{
    HANDLE h; UNICODE_STRING n = RTL_CONSTANT_STRING(L"CrashGuard");
    UCHAR buf[sizeof(KEY_VALUE_PARTIAL_INFORMATION) + 8]; ULONG r, v = 0;
    *count = 0;
    RtlInitEmptyUnicodeString(&g_guardKey, g_guardBuf, sizeof(g_guardBuf));
    if (!NT_SUCCESS(RtlUnicodeStringCopy(&g_guardKey, RegistryPath)) ||
        !NT_SUCCESS(RtlUnicodeStringCatString(&g_guardKey, L"\\Parameters")) || !NT_SUCCESS(GuardOpen(&h)))
        return TRUE;
    if (NT_SUCCESS(ZwQueryValueKey(h, &n, KeyValuePartialInformation, buf, sizeof(buf), &r))) {
        PKEY_VALUE_PARTIAL_INFORMATION kv = (PKEY_VALUE_PARTIAL_INFORMATION)buf;
        if (kv->Type == REG_DWORD && kv->DataLength == sizeof(ULONG)) v = *(PULONG)kv->Data;
    }
    *count = v;
    if (v >= 2) { ZwClose(h); return FALSE; }
    GuardWrite(h, v + 1);
    ZwClose(h);
    return TRUE;
}

EVT_WDF_OBJECT_CONTEXT_CLEANUP GuardTimerCleanup;
VOID GuardTimerCleanup(_In_ WDFOBJECT Object) { UNREFERENCED_PARAMETER(Object); g_guardTimer = NULL; }

/* clean driver unload (device failed/removed without a crash) */
static VOID GuardClear(VOID)
{
    HANDLE h;
    if (g_guardKey.Length && NT_SUCCESS(GuardOpen(&h))) { GuardWrite(h, 0); ZwClose(h); }
}

VOID GuardTimerFn(_In_ WDFTIMER Timer)
{
    HANDLE h;
    UNREFERENCED_PARAMETER(Timer);
    if (NT_SUCCESS(GuardOpen(&h))) { GuardWrite(h, 0); ZwClose(h); }
}

static VOID GuardArm(_In_ WDFDEVICE dev)
{
    WDF_TIMER_CONFIG tc; WDF_OBJECT_ATTRIBUTES a;
    if (!g_guardTimer) {
        WDF_TIMER_CONFIG_INIT(&tc, GuardTimerFn);
        WDF_OBJECT_ATTRIBUTES_INIT(&a); a.ParentObject = dev; a.ExecutionLevel = WdfExecutionLevelPassive; a.EvtCleanupCallback = GuardTimerCleanup;
        if (!NT_SUCCESS(WdfTimerCreate(&tc, &a, &g_guardTimer))) return;
    }
    (VOID)WdfTimerStart(g_guardTimer, WDF_REL_TIMEOUT_IN_SEC(60));
}
