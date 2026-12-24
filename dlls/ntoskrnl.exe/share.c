/* File share checks. The caller serializes access to the shared counters.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "ntoskrnl_private.h"

static BOOL set_file_access( ACCESS_MASK access, ULONG sharing, FILE_OBJECT *file, const BOOLEAN *write_permission )
{
    file->ReadAccess = !!(access & (FILE_READ_DATA | FILE_EXECUTE));
    file->WriteAccess = !!(access & (FILE_WRITE_DATA | FILE_APPEND_DATA));
    file->DeleteAccess = !!(access & DELETE);

    if (write_permission && !*write_permission && file->ReadAccess && !file->WriteAccess)
        sharing |= FILE_SHARE_READ;

    file->SharedRead = !!(sharing & FILE_SHARE_READ);
    file->SharedWrite = !!(sharing & FILE_SHARE_WRITE);
    file->SharedDelete = !!(sharing & FILE_SHARE_DELETE);
    return file->ReadAccess || file->WriteAccess || file->DeleteAccess;
}

void WINAPI IoUpdateShareAccess( FILE_OBJECT *file, SHARE_ACCESS *share )
{
    if (!file->ReadAccess && !file->WriteAccess && !file->DeleteAccess) return;

    ++share->OpenCount;
    share->Readers += file->ReadAccess;
    share->Writers += file->WriteAccess;
    share->Deleters += file->DeleteAccess;
    share->SharedRead += file->SharedRead;
    share->SharedWrite += file->SharedWrite;
    share->SharedDelete += file->SharedDelete;
}

void WINAPI IoRemoveShareAccess( FILE_OBJECT *file, SHARE_ACCESS *share )
{
    if (!file->ReadAccess && !file->WriteAccess && !file->DeleteAccess) return;

    --share->OpenCount;
    share->Readers -= file->ReadAccess;
    share->Writers -= file->WriteAccess;
    share->Deleters -= file->DeleteAccess;
    share->SharedRead -= file->SharedRead;
    share->SharedWrite -= file->SharedWrite;
    share->SharedDelete -= file->SharedDelete;
}

void WINAPI IoSetShareAccessEx( ACCESS_MASK access, ULONG sharing, FILE_OBJECT *file, SHARE_ACCESS *share,
                                BOOLEAN *write_permission )
{
    memset( share, 0, sizeof(*share) );
    if (set_file_access( access, sharing, file, write_permission )) IoUpdateShareAccess( file, share );
}

void WINAPI IoSetShareAccess( ACCESS_MASK access, ULONG sharing, FILE_OBJECT *file, SHARE_ACCESS *share )
{
    IoSetShareAccessEx( access, sharing, file, share, NULL );
}

NTSTATUS WINAPI IoCheckShareAccessEx( ACCESS_MASK access, ULONG sharing, FILE_OBJECT *file, SHARE_ACCESS *share,
                                      BOOLEAN update, BOOLEAN *write_permission )
{
    if (!set_file_access( access, sharing, file, write_permission )) return STATUS_SUCCESS;

    /* Both sides must agree, even when the requested access is read-only. */
    if ((file->ReadAccess && share->SharedRead < share->OpenCount) ||
        (file->WriteAccess && share->SharedWrite < share->OpenCount) ||
        (file->DeleteAccess && share->SharedDelete < share->OpenCount) ||
        (!file->SharedRead && share->Readers) ||
        (!file->SharedWrite && share->Writers) ||
        (!file->SharedDelete && share->Deleters))
        return STATUS_SHARING_VIOLATION;

    if (update) IoUpdateShareAccess( file, share );
    return STATUS_SUCCESS;
}

NTSTATUS WINAPI IoCheckShareAccess( ACCESS_MASK access, ULONG sharing, FILE_OBJECT *file, SHARE_ACCESS *share,
                                    BOOLEAN update )
{
    return IoCheckShareAccessEx( access, sharing, file, share, update, NULL );
}
