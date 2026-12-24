/*
 * Processor topology and deferred procedure calls for Wine kernel clients.
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "ntoskrnl_private.h"

WINE_DEFAULT_DEBUG_CHANNEL(ntoskrnl);

struct dispatch_context
{
    ULONG index;
    BOOLEAN is_dpc;
    struct broadcast *broadcast;
};

ULONG WINAPI RtlNumberOfSetBitsUlongPtr( ULONG_PTR value )
{
    ULONG count = 0;

    while (value)
    {
        value &= value - 1;
        ++count;
    }
    return count;
}

KAFFINITY WINAPI KeQueryGroupAffinity( USHORT group )
{
    ULONG count;

    if (group >= GetActiveProcessorGroupCount()) return 0;
    count = GetActiveProcessorCount( group );
    /* Wine numbers active processors consecutively within a group. */
    if (count >= sizeof(KAFFINITY) * 8) return ~(KAFFINITY)0;
    return ((KAFFINITY)1 << count) - 1;
}

NTSTATUS WINAPI KeGetProcessorNumberFromIndex( ULONG index, PROCESSOR_NUMBER *number )
{
    USHORT group, groups = GetActiveProcessorGroupCount();

    if (!number) return STATUS_INVALID_PARAMETER;
    for (group = 0; group < groups; ++group)
    {
        ULONG count = GetActiveProcessorCount( group );

        if (index < count)
        {
            number->Group = group;
            number->Number = index;
            number->Reserved = 0;
            return STATUS_SUCCESS;
        }
        index -= count;
    }
    return STATUS_INVALID_PARAMETER;
}

ULONG WINAPI KeGetProcessorIndexFromNumber( PROCESSOR_NUMBER *number )
{
    ULONG index;
    USHORT group;

    if (!number || number->Group >= GetActiveProcessorGroupCount()
            || number->Number >= GetActiveProcessorCount( number->Group )) return ~0u;

    index = number->Number;
    for (group = 0; group < number->Group; ++group) index += GetActiveProcessorCount( group );
    return index;
}

ULONG WINAPI KeGetCurrentProcessorNumberEx( PROCESSOR_NUMBER *number )
{
    struct dispatch_context *current = TlsGetValue( dpc_call_tls_index );
    ULONG index = current ? current->index : NtGetCurrentProcessorNumber();

    if (number) KeGetProcessorNumberFromIndex( index, number );
    return index;
}

ULONG WINAPI KeGetCurrentProcessorNumber(void)
{
    PROCESSOR_NUMBER number = {0};

    KeGetCurrentProcessorNumberEx( &number );
    return number.Number;
}

USHORT WINAPI KeQueryHighestNodeNumber(void)
{
    ULONG highest = 0;

    GetNumaHighestNodeNumber( &highest );
    return highest;
}

void WINAPI KeQueryNodeActiveAffinity( USHORT node, GROUP_AFFINITY *affinity, USHORT *count )
{
    GROUP_AFFINITY active = {0};

    GetNumaNodeProcessorMaskEx( node, &active );
    if (affinity) *affinity = active;
    if (count) *count = RtlNumberOfSetBitsUlongPtr( active.Mask );
}

USHORT WINAPI KeQueryNodeMaximumProcessorCount( USHORT node )
{
    USHORT count;

    /* Wine does not reserve processor slots for hot-add. */
    KeQueryNodeActiveAffinity( node, NULL, &count );
    return count;
}

static BOOL contains_processor( GROUP_AFFINITY *mask, PROCESSOR_NUMBER *number )
{
    return mask->Group == number->Group && (mask->Mask & ((KAFFINITY)1 << number->Number));
}

USHORT WINAPI KeGetCurrentNodeNumber(void)
{
    PROCESSOR_NUMBER number = {0};
    GROUP_AFFINITY affinity;
    ULONG node, highest = KeQueryHighestNodeNumber();

    KeGetCurrentProcessorNumberEx( &number );
    for (node = 0; node <= highest; ++node)
    {
        KeQueryNodeActiveAffinity( node, &affinity, NULL );
        if (contains_processor( &affinity, &number )) return node;
    }
    return 0;
}

static BOOL match_relationship( SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *info, PROCESSOR_NUMBER *number )
{
    GROUP_AFFINITY *masks;
    USHORT count, i;

    switch (info->Relationship)
    {
        case RelationProcessorCore:
        case RelationProcessorPackage:
        case RelationProcessorDie:
        case RelationProcessorModule:
            count = info->Processor.GroupCount;
            masks = info->Processor.GroupMask;
            break;
        case RelationNumaNode:
        case RelationNumaNodeEx:
            count = info->NumaNode.GroupCount;
            masks = info->NumaNode.GroupMasks;
            break;
        case RelationCache:
            count = info->Cache.GroupCount;
            masks = info->Cache.GroupMasks;
            break;
        case RelationGroup:
            return number->Group < info->Group.ActiveGroupCount;
        default:
            return FALSE;
    }
    /* Pre-Windows 11 cache and NUMA records have one mask and no count. */
    for (i = 0; i < max( 1, count ); ++i) if (contains_processor( masks + i, number )) return TRUE;
    return FALSE;
}

NTSTATUS WINAPI KeQueryLogicalProcessorRelationship( PROCESSOR_NUMBER *number,
        LOGICAL_PROCESSOR_RELATIONSHIP type, SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *output, ULONG *length )
{
    SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *info;
    ULONG size = 0, offset, required = 0;
    NTSTATUS status;
    char *buffer;

    if (!length || (number && KeGetProcessorIndexFromNumber( number ) == ~0u)
            || ((unsigned int)type > RelationProcessorModule && type != RelationAll))
        return STATUS_INVALID_PARAMETER;
    if (!number)
        return NtQuerySystemInformationEx( SystemLogicalProcessorInformationEx, &type, sizeof(type),
                                           output, output ? *length : 0, length );

    status = NtQuerySystemInformationEx( SystemLogicalProcessorInformationEx, &type, sizeof(type), NULL, 0, &size );
    if (status != STATUS_INFO_LENGTH_MISMATCH)
    {
        if (!status) *length = size;
        return status;
    }
    if (!(buffer = malloc( size ))) return STATUS_NO_MEMORY;
    status = NtQuerySystemInformationEx( SystemLogicalProcessorInformationEx, &type, sizeof(type), buffer, size, &size );
    if (!status)
    {
        for (offset = 0; offset < size; offset += info->Size)
        {
            info = (void *)(buffer + offset);
            if (!match_relationship( info, number )) continue;
            if (output && required + info->Size <= *length) memcpy( (char *)output + required, info, info->Size );
            required += info->Size;
        }
        if (required && (!output || required > *length)) status = STATUS_INFO_LENGTH_MISMATCH;
        *length = required;
    }
    free( buffer );
    return status;
}

void WINAPI KeSetSystemGroupAffinityThread( GROUP_AFFINITY *affinity, GROUP_AFFINITY *previous )
{
    PKTHREAD thread = KeGetCurrentThread();
    GROUP_AFFINITY next = *affinity, old = {0};
    KAFFINITY active = KeQueryGroupAffinity( next.Group );

    if (previous) memset( previous, 0, sizeof(*previous) );
    if (!next.Mask || (next.Mask & ~active) || next.Reserved[0] || next.Reserved[1] || next.Reserved[2]) return;
    if (!SetThreadGroupAffinity( GetCurrentThread(), &next, &old )) return;
    if (!thread->saved_group_affinity.Mask) thread->saved_group_affinity = old;
    else if (previous) *previous = old;
}

void WINAPI KeRevertToUserGroupAffinityThread( GROUP_AFFINITY *previous )
{
    PKTHREAD thread = KeGetCurrentThread();
    BOOL restore = !previous->Group && !previous->Mask;

    if (restore) previous = &thread->saved_group_affinity;
    if (previous->Mask && SetThreadGroupAffinity( GetCurrentThread(), previous, NULL ) && restore)
        memset( &thread->saved_group_affinity, 0, sizeof(thread->saved_group_affinity) );
}

void WINAPI KeQuerySystemTimePrecise( LARGE_INTEGER *time )
{
    FILETIME ft;

    GetSystemTimePreciseAsFileTime( &ft );
    time->LowPart = ft.dwLowDateTime;
    time->HighPart = ft.dwHighDateTime;
}

ULONGLONG WINAPI KeQueryUnbiasedInterruptTime(void)
{
    ULONGLONG time = 0;

    RtlQueryUnbiasedInterruptTime( &time );
    return time;
}

/* A logical processor has separate ordinary and threaded queues. Wine cannot
 * change hardware IRQL. Serialize callbacks on each queue, including when the
 * host scheduler cannot pin a worker to a physical core. */
#define DPC_OBJECT 19
#define THREADED_DPC_OBJECT 26
#define DPC_TARGET_BASE (sizeof(KAFFINITY) * 8)

struct dpc_queue
{
    struct list entry;
    struct list pending;
    struct dispatch_context cpu;
    ULONGLONG running;
};

struct dpc_item
{
    struct list entry;
    KDPC *dpc;
    ULONGLONG sequence;
};

static struct list queues = LIST_INIT(queues);
static ULONGLONG sequence;
static CONDITION_VARIABLE dpc_changed = CONDITION_VARIABLE_INIT;
DECLARE_CRITICAL_SECTION(dpc_cs);

BOOLEAN WINAPI KeIsExecutingDpc(void)
{
    struct dispatch_context *current = TlsGetValue( dpc_call_tls_index );

    return current && current->is_dpc;
}

void WINAPI KeInitializeDpc( KDPC *dpc, PKDEFERRED_ROUTINE routine, void *context )
{
    memset( dpc, 0, sizeof(*dpc) );
    dpc->Type = DPC_OBJECT;
    dpc->Importance = MediumImportance;
    dpc->DeferredRoutine = routine;
    dpc->DeferredContext = context;
}

void WINAPI KeInitializeThreadedDpc( KDPC *dpc, PKDEFERRED_ROUTINE routine, void *context )
{
    KeInitializeDpc( dpc, routine, context );
    dpc->Type = THREADED_DPC_OBJECT;
}

void WINAPI KeSetImportanceDpc( KDPC *dpc, KDPC_IMPORTANCE importance )
{
    if ((unsigned int)importance <= MediumHighImportance) dpc->Importance = importance;
}

NTSTATUS WINAPI KeSetTargetProcessorDpcEx( KDPC *dpc, PROCESSOR_NUMBER *number )
{
    ULONG index = KeGetProcessorIndexFromNumber( number );

    if (index == ~0u) return STATUS_INVALID_PARAMETER;
    dpc->Number = DPC_TARGET_BASE + index;
    return STATUS_SUCCESS;
}

void WINAPI KeSetTargetProcessorDpc( KDPC *dpc, CCHAR number )
{
    PROCESSOR_NUMBER cpu = {0, number, 0};

    KeSetTargetProcessorDpcEx( dpc, &cpu );
}

static BOOL set_dispatch_affinity( ULONG index, GROUP_AFFINITY *old )
{
    GROUP_AFFINITY affinity = {0};
    PROCESSOR_NUMBER number;

    if (KeGetProcessorNumberFromIndex( index, &number )) return FALSE;
    affinity.Group = number.Group;
    affinity.Mask = (KAFFINITY)1 << number.Number;
    return SetThreadGroupAffinity( GetCurrentThread(), &affinity, old );
}

static void CALLBACK process_dpcs( TP_CALLBACK_INSTANCE *instance, void *context )
{
    struct dpc_queue *queue = context;
    void *previous = TlsGetValue( dpc_call_tls_index );
    GROUP_AFFINITY old;
    BOOL restore;

    TlsSetValue( dpc_call_tls_index, &queue->cpu );
    restore = set_dispatch_affinity( queue->cpu.index, &old );
    EnterCriticalSection( &dpc_cs );
    while (!list_empty( &queue->pending ))
    {
        struct dpc_item *item = LIST_ENTRY( list_head( &queue->pending ), struct dpc_item, entry );
        KDPC *dpc = item->dpc;
        void *arg1 = dpc->SystemArgument1, *arg2 = dpc->SystemArgument2;
        PKDEFERRED_ROUTINE routine = dpc->DeferredRoutine;
        void *param = dpc->DeferredContext;
        KIRQL level;

        list_remove( &item->entry );
        queue->running = item->sequence;
        dpc->DpcData = NULL;
        LeaveCriticalSection( &dpc_cs );
        free( item );

        /* From here the callback can free or requeue its own KDPC. */
        level = queue->cpu.is_dpc ? KeRaiseIrqlToDpcLevel() : KeGetCurrentIrql();
        routine( dpc, param, arg1, arg2 );
        KeLowerIrql( level );

        EnterCriticalSection( &dpc_cs );
        queue->running = 0;
        WakeAllConditionVariable( &dpc_changed );
    }
    list_remove( &queue->entry );
    LeaveCriticalSection( &dpc_cs );
    if (restore) SetThreadGroupAffinity( GetCurrentThread(), &old, NULL );
    TlsSetValue( dpc_call_tls_index, previous );
    free( queue );
}

static struct dpc_queue *get_queue( ULONG index, BOOLEAN ordinary )
{
    struct dpc_queue *queue;

    LIST_FOR_EACH_ENTRY( queue, &queues, struct dpc_queue, entry )
        if (queue->cpu.index == index && queue->cpu.is_dpc == ordinary) return queue;
    if (!(queue = calloc( 1, sizeof(*queue) ))) return NULL;
    queue->cpu.index = index;
    queue->cpu.is_dpc = ordinary;
    list_init( &queue->pending );
    if (!TrySubmitThreadpoolCallback( process_dpcs, queue, NULL ))
    {
        free( queue );
        return NULL;
    }
    list_add_tail( &queues, &queue->entry );
    return queue;
}

BOOLEAN WINAPI KeInsertQueueDpc( KDPC *dpc, void *arg1, void *arg2 )
{
    struct dpc_queue *queue;
    struct dpc_item *item;
    BOOLEAN inserted = FALSE;
    ULONG target;

    EnterCriticalSection( &dpc_cs );
    if (dpc->DpcData || !dpc->DeferredRoutine) goto done;
    target = dpc->Number;
    target = target >= DPC_TARGET_BASE ? target - DPC_TARGET_BASE : KeGetCurrentProcessorNumberEx( NULL );
    if (!(item = malloc( sizeof(*item) ))) goto done;
    if (!(queue = get_queue( target, dpc->Type != THREADED_DPC_OBJECT )))
    {
        free( item );
        goto done;
    }
    item->dpc = dpc;
    item->sequence = ++sequence;
    dpc->SystemArgument1 = arg1;
    dpc->SystemArgument2 = arg2;
    dpc->DpcData = item;
    if (dpc->Importance == HighImportance) list_add_head( &queue->pending, &item->entry );
    else list_add_tail( &queue->pending, &item->entry );
    inserted = TRUE;
done:
    LeaveCriticalSection( &dpc_cs );
    return inserted;
}

BOOLEAN WINAPI KeRemoveQueueDpc( KDPC *dpc )
{
    struct dpc_item *item;
    BOOLEAN removed = FALSE;

    EnterCriticalSection( &dpc_cs );
    if ((item = dpc->DpcData))
    {
        list_remove( &item->entry );
        dpc->DpcData = NULL;
        free( item );
        removed = TRUE;
        WakeAllConditionVariable( &dpc_changed );
    }
    LeaveCriticalSection( &dpc_cs );
    return removed;
}

static BOOL outstanding_dpcs( ULONGLONG snapshot )
{
    struct dpc_queue *queue;
    struct dpc_item *item;

    LIST_FOR_EACH_ENTRY( queue, &queues, struct dpc_queue, entry )
    {
        if (queue->running && queue->running <= snapshot) return TRUE;
        LIST_FOR_EACH_ENTRY( item, &queue->pending, struct dpc_item, entry )
            if (item->sequence <= snapshot) return TRUE;
    }
    return FALSE;
}

void WINAPI KeFlushQueuedDpcs(void)
{
    ULONGLONG snapshot;

    EnterCriticalSection( &dpc_cs );
    snapshot = sequence;
    while (outstanding_dpcs( snapshot )) SleepConditionVariableCS( &dpc_changed, &dpc_cs, INFINITE );
    LeaveCriticalSection( &dpc_cs );
}

/* Both broadcast APIs require all workers to arrive before entering any
 * callback. Keep the calling thread on its logical processor and join every
 * worker before returning, including on partial creation failure. */
struct broadcast
{
    PKIPI_BROADCAST_WORKER ipi;
    PKDEFERRED_ROUTINE dpc;
    void *context;
    DEFERRED_REVERSE_BARRIER barrier;
    LONG remaining;
    CRITICAL_SECTION lock;
    CONDITION_VARIABLE changed;
    ULONG arrived;
    ULONG phase;
    BOOL aborted;
};

struct participant
{
    struct dispatch_context cpu;
    HANDLE thread;
};

static BOOL rendezvous( struct broadcast *call, BOOL toggle )
{
    BOOL last;
    ULONG phase;

    EnterCriticalSection( &call->lock );
    phase = call->phase;
    if ((last = ++call->arrived == call->barrier.TotalProcessors))
    {
        call->arrived = 0;
        ++call->phase;
        if (toggle) call->barrier.Barrier ^= 0x80000000;
        WakeAllConditionVariable( &call->changed );
    }
    else while (phase == call->phase && !call->aborted)
        SleepConditionVariableCS( &call->changed, &call->lock, INFINITE );
    LeaveCriticalSection( &call->lock );
    return last;
}

static ULONG_PTR run_participant( struct participant *participant )
{
    struct broadcast *call = participant->cpu.broadcast;
    void *previous = TlsGetValue( dpc_call_tls_index );
    ULONG_PTR result = 0;
    GROUP_AFFINITY old;
    BOOL restore;
    KIRQL level;
    KDPC dpc;

    restore = set_dispatch_affinity( participant->cpu.index, &old );
    TlsSetValue( dpc_call_tls_index, &participant->cpu );
    level = KfRaiseIrql( call->ipi ? IPI_LEVEL : DISPATCH_LEVEL );
    rendezvous( call, FALSE );
    if (!call->aborted)
    {
        if (call->ipi) result = call->ipi( (ULONG_PTR)call->context );
        else
        {
            KeInitializeDpc( &dpc, call->dpc, call->context );
            dpc.SystemArgument1 = &call->remaining;
            dpc.SystemArgument2 = &call->barrier;
            call->dpc( &dpc, call->context, dpc.SystemArgument1, dpc.SystemArgument2 );
        }
    }
    KeLowerIrql( level );
    TlsSetValue( dpc_call_tls_index, previous );
    if (restore) SetThreadGroupAffinity( GetCurrentThread(), &old, NULL );
    return result;
}

static DWORD WINAPI broadcast_worker( void *arg )
{
    run_participant( arg );
    return 0;
}

static ULONG_PTR broadcast_call( PKIPI_BROADCAST_WORKER ipi, PKDEFERRED_ROUTINE dpc, void *context )
{
    ULONG count = GetActiveProcessorCount( ALL_PROCESSOR_GROUPS ), current = KeGetCurrentProcessorNumberEx( NULL ), i;
    struct broadcast call = {0};
    struct participant *workers;
    ULONG_PTR result = 0;

    if (current >= count || !(workers = calloc( count, sizeof(*workers) ))) return 0;
    call.ipi = ipi;
    call.dpc = dpc;
    call.context = context;
    call.barrier.Barrier = call.barrier.TotalProcessors = call.remaining = count;
    InitializeCriticalSection( &call.lock );
    InitializeConditionVariable( &call.changed );
    for (i = 0; i < count; ++i)
    {
        workers[i].cpu.index = i;
        workers[i].cpu.is_dpc = !!dpc;
        workers[i].cpu.broadcast = &call;
        if (i == current) continue;
        if (!(workers[i].thread = CreateThread( NULL, 0, broadcast_worker, workers + i, 0, NULL )))
        {
            ERR( "Could not start processor %lu for broadcast.\n", i );
            EnterCriticalSection( &call.lock );
            call.aborted = TRUE;
            WakeAllConditionVariable( &call.changed );
            LeaveCriticalSection( &call.lock );
            break;
        }
    }
    if (!call.aborted) result = run_participant( workers + current );
    for (i = 0; i < count; ++i)
    {
        if (!workers[i].thread) continue;
        WaitForSingleObject( workers[i].thread, INFINITE );
        CloseHandle( workers[i].thread );
    }
    DeleteCriticalSection( &call.lock );
    free( workers );
    return result;
}

ULONG_PTR WINAPI KeIpiGenericCall( PKIPI_BROADCAST_WORKER worker, ULONG_PTR context )
{
    return broadcast_call( worker, NULL, (void *)context );
}

void WINAPI KeGenericCallDpc( PKDEFERRED_ROUTINE routine, void *context )
{
    broadcast_call( NULL, routine, context );
}

BOOLEAN WINAPI KeSignalCallDpcSynchronize( void *barrier )
{
    struct dispatch_context *cpu = TlsGetValue( dpc_call_tls_index );

    if (!cpu || !cpu->is_dpc || !cpu->broadcast
            || &cpu->broadcast->barrier != barrier) return FALSE;
    return rendezvous( cpu->broadcast, TRUE );
}

void WINAPI KeSignalCallDpcDone( void *barrier )
{
    InterlockedDecrement( (LONG *)barrier );
}
