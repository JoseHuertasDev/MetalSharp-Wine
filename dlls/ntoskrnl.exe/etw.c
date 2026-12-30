/*
 * Local kernel event tracing and I/O activity propagation.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "ntoskrnl_private.h"
#include "evntprov.h"

WINE_DEFAULT_DEBUG_CHANNEL(kerneletw);

typedef void (WINAPI *classic_callback)( const GUID *, UCHAR, void *, void * );

struct provider
{
    struct list entry;
    GUID id;
    REGHANDLE handle;
    PENABLECALLBACK callback;
    classic_callback classic;
    void *context;
    BOOL enabled;
    DWORD notifying;
    BOOL deferred_remove;
};

static struct list providers = LIST_INIT(providers);
static REGHANDLE next_handle;
DECLARE_CRITICAL_SECTION(provider_cs);
static CONDITION_VARIABLE provider_changed = CONDITION_VARIABLE_INIT;

static struct provider *find_provider( REGHANDLE handle )
{
    struct provider *provider;

    LIST_FOR_EACH_ENTRY( provider, &providers, struct provider, entry )
        if (provider->handle == handle) return provider;
    return NULL;
}

static void notify_provider( struct provider *provider, ULONG enable )
{
    if (provider->callback)
        provider->callback( &provider->id, enable, 0, ~(ULONGLONG)0, 0, NULL, provider->context );
    else if (provider->classic)
        provider->classic( &provider->id, enable, NULL, provider->context );
}

static NTSTATUS register_provider( const GUID *id, PENABLECALLBACK callback, classic_callback classic,
                                   void *context, REGHANDLE *handle )
{
    struct provider *provider;
    BOOL notify;

    if (!id || !handle) return STATUS_INVALID_PARAMETER;
    if (!(provider = calloc( 1, sizeof(*provider) ))) return STATUS_INSUFFICIENT_RESOURCES;
    provider->id = *id;
    provider->callback = callback;
    provider->classic = classic;
    provider->context = context;
    /* The opt-in Wine channel is the only local consumer. */
    provider->enabled = TRACE_ON(kerneletw);
    notify = provider->enabled && (callback || classic);
    if (notify) provider->notifying = GetCurrentThreadId();
    EnterCriticalSection( &provider_cs );
    provider->handle = *handle = ++next_handle;
    list_add_tail( &providers, &provider->entry );
    LeaveCriticalSection( &provider_cs );

    /* Do not invoke a driver callback under the global registry lock. */
    if (notify)
    {
        BOOL remove;

        notify_provider( provider, 1 );
        EnterCriticalSection( &provider_cs );
        remove = provider->deferred_remove;
        provider->notifying = 0;
        WakeAllConditionVariable( &provider_changed );
        LeaveCriticalSection( &provider_cs );
        if (remove)
        {
            notify_provider( provider, 0 );
            free( provider );
        }
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI EtwRegister( const GUID *id, PENABLECALLBACK callback, void *context, REGHANDLE *handle )
{
    return register_provider( id, callback, NULL, context, handle );
}

NTSTATUS WINAPI EtwRegisterClassicProvider( const GUID *id, ULONG type, classic_callback callback,
                                             void *context, REGHANDLE *handle )
{
    return register_provider( id, NULL, callback, context, handle );
}

NTSTATUS WINAPI EtwUnregister( REGHANDLE handle )
{
    struct provider *provider;

    EnterCriticalSection( &provider_cs );
    if (!(provider = find_provider( handle )))
    {
        LeaveCriticalSection( &provider_cs );
        return STATUS_INVALID_HANDLE;
    }
    list_remove( &provider->entry );
    if (provider->notifying == GetCurrentThreadId())
    {
        provider->deferred_remove = TRUE;
        LeaveCriticalSection( &provider_cs );
        return STATUS_SUCCESS;
    }
    while (provider->notifying) SleepConditionVariableCS( &provider_changed, &provider_cs, INFINITE );
    LeaveCriticalSection( &provider_cs );
    if (provider->enabled) notify_provider( provider, 0 );
    free( provider );
    return STATUS_SUCCESS;
}

BOOLEAN WINAPI EtwProviderEnabled( REGHANDLE handle, UCHAR level, ULONGLONG keyword )
{
    struct provider *provider;
    BOOLEAN enabled;

    EnterCriticalSection( &provider_cs );
    provider = find_provider( handle );
    enabled = provider && provider->enabled;
    LeaveCriticalSection( &provider_cs );
    return enabled;
}

BOOLEAN WINAPI EtwEventEnabled( REGHANDLE handle, const EVENT_DESCRIPTOR *descriptor )
{
    return descriptor && EtwProviderEnabled( handle, descriptor->Level, descriptor->Keyword );
}

NTSTATUS WINAPI EtwActivityIdControl( ULONG control, GUID *activity )
{
    GUID *current = &NtCurrentTeb()->ActivityId;
    GUID previous = *current;
    NTSTATUS status;

    if (!activity) return STATUS_INVALID_PARAMETER;
    switch (control)
    {
        case 1: /* EVENT_ACTIVITY_CTRL_GET_ID */
            *activity = previous;
            break;
        case 2: /* EVENT_ACTIVITY_CTRL_SET_ID */
            *current = *activity;
            break;
        case 3: /* EVENT_ACTIVITY_CTRL_CREATE_ID */
            return ExUuidCreate( activity );
        case 4: /* EVENT_ACTIVITY_CTRL_GET_SET_ID */
            *current = *activity;
            *activity = previous;
            break;
        case 5: /* EVENT_ACTIVITY_CTRL_CREATE_SET_ID */
            if ((status = ExUuidCreate( current ))) return status;
            *activity = previous;
            break;
        default:
            return STATUS_INVALID_PARAMETER;
    }
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI EtwWriteEx( REGHANDLE handle, const EVENT_DESCRIPTOR *descriptor, ULONGLONG filter, ULONG flags,
                            const GUID *activity, const GUID *related, ULONG count, EVENT_DATA_DESCRIPTOR *data )
{
    struct provider *provider;
    ULONG i, size = 0;
    GUID id;
    BOOL enabled;

    if (!descriptor || count > 128 || (count && !data)) return STATUS_INVALID_PARAMETER;
    EnterCriticalSection( &provider_cs );
    if (!(provider = find_provider( handle )))
    {
        LeaveCriticalSection( &provider_cs );
        return STATUS_INVALID_HANDLE;
    }
    id = provider->id;
    enabled = provider->enabled;
    LeaveCriticalSection( &provider_cs );
    if (!enabled) return STATUS_SUCCESS;

    for (i = 0; i < count; ++i)
    {
        if (data[i].Size && !data[i].Ptr) return STATUS_INVALID_PARAMETER;
        if (data[i].Size > 65535 - size) return STATUS_BUFFER_OVERFLOW;
        size += data[i].Size;
    }
    if (!activity) activity = &NtCurrentTeb()->ActivityId;
    /* This diagnostic consumer records metadata only. Never dump arbitrary
     * application buffers, which can contain private data, to Wine logs. */
    TRACE( "provider %s id %u level %u keyword %I64x activity %s related %s filter %I64x flags %#lx "
           "descriptors %lu bytes %lu.\n", debugstr_guid(&id), descriptor->Id, descriptor->Level,
           descriptor->Keyword, debugstr_guid(activity), debugstr_guid(related), filter, flags, count, size );
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI EtwWriteTransfer( REGHANDLE handle, const EVENT_DESCRIPTOR *descriptor, const GUID *activity,
                                  const GUID *related, ULONG count, EVENT_DATA_DESCRIPTOR *data )
{
    return EtwWriteEx( handle, descriptor, 0, 0, activity, related, count, data );
}

NTSTATUS WINAPI EtwWrite( REGHANDLE handle, const EVENT_DESCRIPTOR *descriptor, const GUID *activity,
                          ULONG count, EVENT_DATA_DESCRIPTOR *data )
{
    return EtwWriteEx( handle, descriptor, 0, 0, activity, NULL, count, data );
}

NTSTATUS WINAPI EtwWriteString( REGHANDLE handle, UCHAR level, ULONGLONG keyword, const GUID *activity,
                                const WCHAR *string )
{
    EVENT_DESCRIPTOR descriptor = {0};
    EVENT_DATA_DESCRIPTOR data = {0};

    if (!string) return STATUS_INVALID_PARAMETER;
    descriptor.Level = level;
    descriptor.Keyword = keyword;
    data.Ptr = (ULONG_PTR)string;
    data.Size = (lstrlenW( string ) + 1) * sizeof(WCHAR);
    return EtwWrite( handle, &descriptor, activity, 1, &data );
}

void WINAPI IoTransferActivityId( const GUID *activity, const GUID *related )
{
    TRACE( "I/O transfer from %s to %s.\n", debugstr_guid(activity), debugstr_guid(related) );
}

const GUID *WINAPI IoGetActivityIdThread(void)
{
    return KeGetCurrentThread()->activity;
}

const GUID *WINAPI IoSetActivityIdThread( const GUID *activity )
{
    PKTHREAD thread = KeGetCurrentThread();
    const GUID *old = thread->activity;

    thread->activity = activity;
    return old;
}

void WINAPI IoClearActivityIdThread( const GUID *original )
{
    KeGetCurrentThread()->activity = original;
}

/* IRPs have a public ABI and may be embedded in a caller-owned allocation.
 * Keep optional data out of the visible IRP and remove it on reuse/free. */
struct irp_metadata
{
    struct list entry;
    IRP *irp;
    GUID activity;
    BOOL has_activity;
    IO_PRIORITY_HINT priority;
};

static struct list requests = LIST_INIT(requests);
DECLARE_CRITICAL_SECTION(metadata_cs);

static struct irp_metadata *get_metadata( IRP *irp, BOOL create )
{
    struct irp_metadata *info;

    LIST_FOR_EACH_ENTRY( info, &requests, struct irp_metadata, entry )
        if (info->irp == irp) return info;
    if (!create || !(info = calloc( 1, sizeof(*info) ))) return NULL;
    info->irp = irp;
    info->priority = IoPriorityNormal;
    list_add_head( &requests, &info->entry );
    return info;
}

void release_irp_metadata( IRP *irp )
{
    struct irp_metadata *info;

    EnterCriticalSection( &metadata_cs );
    if ((info = get_metadata( irp, FALSE )))
    {
        list_remove( &info->entry );
        free( info );
    }
    LeaveCriticalSection( &metadata_cs );
}

NTSTATUS WINAPI IoSetActivityIdIrp( IRP *irp, const GUID *id )
{
    static const GUID empty;
    struct irp_metadata *info;

    if (!irp) return STATUS_INVALID_PARAMETER;
    if (!id)
    {
        if (irp->Tail.Overlay.Thread && irp->Tail.Overlay.Thread != PsGetCurrentThread())
            return STATUS_NOT_SUPPORTED;
        if (!(id = IoGetActivityIdThread())) id = &NtCurrentTeb()->ActivityId;
        if (IsEqualGUID( id, &empty )) return STATUS_NOT_SUPPORTED;
    }
    EnterCriticalSection( &metadata_cs );
    if ((info = get_metadata( irp, TRUE )))
    {
        info->activity = *id;
        info->has_activity = TRUE;
    }
    LeaveCriticalSection( &metadata_cs );
    return info ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}

NTSTATUS WINAPI IoGetActivityIdIrp( IRP *irp, GUID *id )
{
    struct irp_metadata *info;
    NTSTATUS status = STATUS_NOT_FOUND;

    if (!irp || !id) return STATUS_INVALID_PARAMETER;
    EnterCriticalSection( &metadata_cs );
    if ((info = get_metadata( irp, FALSE )) && info->has_activity)
    {
        *id = info->activity;
        status = STATUS_SUCCESS;
    }
    LeaveCriticalSection( &metadata_cs );
    return status;
}

NTSTATUS WINAPI IoPropagateActivityIdToThread( IRP *irp, GUID *id, const GUID **original )
{
    NTSTATUS status;

    if (!original) return STATUS_INVALID_PARAMETER;
    if ((status = IoGetActivityIdIrp( irp, id ))) return status;
    *original = IoSetActivityIdThread( id );
    return STATUS_SUCCESS;
}

IO_PRIORITY_HINT WINAPI IoGetIoPriorityHint( IRP *irp )
{
    struct irp_metadata *info;
    IO_PRIORITY_HINT priority = IoPriorityNormal;

    EnterCriticalSection( &metadata_cs );
    if ((info = get_metadata( irp, FALSE ))) priority = info->priority;
    LeaveCriticalSection( &metadata_cs );
    return priority;
}

NTSTATUS WINAPI IoSetIoPriorityHint( IRP *irp, IO_PRIORITY_HINT priority )
{
    struct irp_metadata *info;

    if (!irp || (unsigned int)priority >= MaxIoPriorityTypes) return STATUS_INVALID_PARAMETER;
    EnterCriticalSection( &metadata_cs );
    if ((info = get_metadata( irp, TRUE ))) info->priority = priority;
    LeaveCriticalSection( &metadata_cs );
    return info ? STATUS_SUCCESS : STATUS_INSUFFICIENT_RESOURCES;
}
