/*
 * Code integrity API for Wine-hosted drivers
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <stdarg.h>
#include "ntstatus.h"
#define WIN32_NO_STATUS
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "wincrypt.h"
#include "wintrust.h"
#include "softpub.h"
#include "ddk/ntifs.h"
#include "wine/debug.h"

WINE_DEFAULT_DEBUG_CHANNEL(ci);

extern DECLSPEC_IMPORT POBJECT_TYPE IoFileObjectType;

struct policy_info
{
    ULONG size;
    NTSTATUS status;
    ULONG bits;
    void *chain;
    LARGE_INTEGER revoked, valid_from, valid_to;
};

static void set_failure( struct policy_info *info, NTSTATUS status )
{
    if (!info || info->size != sizeof(*info)) return;
    memset( info, 0, sizeof(*info) );
    info->size = sizeof(*info);
    info->status = status;
}

void WINAPI CiFreePolicyInfo( struct policy_info *info )
{
    /* We never return a chain allocation. The caller owns the structure. */
    set_failure( info, STATUS_NOT_SUPPORTED );
}

static NTSTATUS check_file( FILE_OBJECT *object )
{
    GUID action = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    WINTRUST_FILE_INFO file = { sizeof(file) };
    WINTRUST_DATA data = { sizeof(data) };
    NTSTATUS status;
    WCHAR *path;
    DWORD len;
    LONG trust;

    if (!object || object->Type != IO_TYPE_FILE) return STATUS_INVALID_PARAMETER;
    status = ObOpenObjectByPointer( object, OBJ_KERNEL_HANDLE, NULL, GENERIC_READ | SYNCHRONIZE,
                                    IoFileObjectType, KernelMode, &file.hFile );
    if (status) return status;
    status = STATUS_UNSUCCESSFUL;
    if (!(len = GetFinalPathNameByHandleW( file.hFile, NULL, 0, 0 ))) goto done;
    if (!(path = malloc( (SIZE_T)len * sizeof(*path) )))
    {
        status = STATUS_NO_MEMORY;
        goto done;
    }
    if (GetFinalPathNameByHandleW( file.hFile, path, len, 0 ) == len - 1)
    {
        file.pcwszFilePath = path;
        data.dwUIChoice = WTD_UI_NONE;
        data.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
        data.dwUnionChoice = WTD_CHOICE_FILE;
        data.pFile = &file;
        data.dwStateAction = WTD_STATEACTION_VERIFY;
        data.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL | WTD_REVOCATION_CHECK_CHAIN;
        trust = WinVerifyTrust( INVALID_HANDLE_VALUE, &action, &data );
        data.dwStateAction = WTD_STATEACTION_CLOSE;
        WinVerifyTrust( INVALID_HANDLE_VALUE, &action, &data );
        TRACE( "Embedded signature verification returned %#lx.\n", trust );

        /* A bad digest is conclusive. No embedded signature may mean a
         * catalog-signed file. Even a valid Authenticode chain cannot grant
         * kernel trust: Wine has no Windows CI policy or signing levels. */
        if (trust == TRUST_E_BAD_DIGEST) status = STATUS_INVALID_IMAGE_HASH;
        else if (trust == CERT_E_REVOKED || trust == TRUST_E_EXPLICIT_DISTRUST) status = STATUS_TRUST_FAILURE;
        else status = STATUS_NOT_SUPPORTED;
    }
    free( path );
done:
    NtClose( file.hFile );
    return status;
}

NTSTATUS WINAPI CiValidateFileObject( FILE_OBJECT *file, ULONG flags, BYTE level, struct policy_info *signer,
                                      struct policy_info *timestamp, LARGE_INTEGER *time, BYTE *thumbprint,
                                      ULONG *size, ULONG *algorithm )
{
    NTSTATUS status;

    if (time) time->QuadPart = 0;
    if (size) *size = 0;
    if (algorithm) *algorithm = 0;
    if (!signer || signer->size != sizeof(*signer) || (timestamp && timestamp->size != sizeof(*timestamp)))
        status = STATUS_INVALID_PARAMETER;
    else status = check_file( file );
    set_failure( signer, status );
    set_failure( timestamp, status );
    TRACE( "Policy result %#lx.\n", status );
    return status;
}
