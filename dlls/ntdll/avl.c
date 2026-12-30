/*
 * Generic AVL tables
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include <stdarg.h>
#include <limits.h>

#include "ntstatus.h"
#include "windef.h"
#include "winbase.h"
#include "winternl.h"
#include "ddk/ntifs.h"

/* Keep insertion order independent of rotations. Links and user data never
 * move, so lookup results remain valid when another entry is deleted. */
struct avl_entry
{
    struct avl_entry *next, *prev;
    ULONG height;
    RTL_BALANCED_LINKS links;
};

static struct avl_entry *entry_from_links( RTL_BALANCED_LINKS *links )
{
    return CONTAINING_RECORD( links, struct avl_entry, links );
}

static ULONG height( RTL_BALANCED_LINKS *node )
{
    return node ? entry_from_links( node )->height : 0;
}

static void update_height( RTL_BALANCED_LINKS *node )
{
    LONG left = height( node->LeftChild ), right = height( node->RightChild );

    entry_from_links( node )->height = 1 + max( left, right );
    node->Balance = right - left;
}

static void replace_node( RTL_BALANCED_LINKS *node, RTL_BALANCED_LINKS *replacement )
{
    RTL_BALANCED_LINKS *parent = node->Parent;

    if (parent->LeftChild == node) parent->LeftChild = replacement;
    else parent->RightChild = replacement;
    if (replacement) replacement->Parent = parent;
}

static RTL_BALANCED_LINKS *rotate( RTL_BALANCED_LINKS *node, BOOL left )
{
    RTL_BALANCED_LINKS *child = left ? node->RightChild : node->LeftChild;

    replace_node( node, child );
    if (left)
    {
        if ((node->RightChild = child->LeftChild)) node->RightChild->Parent = node;
        child->LeftChild = node;
    }
    else
    {
        if ((node->LeftChild = child->RightChild)) node->LeftChild->Parent = node;
        child->RightChild = node;
    }
    node->Parent = child;
    update_height( node );
    update_height( child );
    return child;
}

static void rebalance( RTL_AVL_TABLE *table, RTL_BALANCED_LINKS *node )
{
    for (; node != &table->BalancedRoot; node = node->Parent)
    {
        update_height( node );
        if ((signed char)node->Balance < -1)
        {
            if ((signed char)node->LeftChild->Balance > 0) rotate( node->LeftChild, TRUE );
            node = rotate( node, FALSE );
        }
        else if ((signed char)node->Balance > 1)
        {
            if ((signed char)node->RightChild->Balance < 0) rotate( node->RightChild, FALSE );
            node = rotate( node, TRUE );
        }
    }
    table->DepthOfTree = height( table->BalancedRoot.RightChild );
}

/* Return the next (or previous) element in comparison order. */
static RTL_BALANCED_LINKS *neighbour( RTL_BALANCED_LINKS *node, BOOL forward )
{
    RTL_BALANCED_LINKS *next = forward ? node->RightChild : node->LeftChild;

    if (next)
    {
        while ((node = forward ? next->LeftChild : next->RightChild)) next = node;
        return next;
    }
    while ((next = node->Parent) != node)
    {
        if ((forward ? next->LeftChild : next->RightChild) == node)
            return next->Parent == next ? NULL : next;
        node = next;
    }
    return NULL;
}

void WINAPI RtlInitializeGenericTableAvl( RTL_AVL_TABLE *table, PRTL_AVL_COMPARE_ROUTINE compare,
        PRTL_AVL_ALLOCATE_ROUTINE allocate, PRTL_AVL_FREE_ROUTINE release, void *context )
{
    memset( table, 0, sizeof(*table) );
    table->BalancedRoot.Parent = &table->BalancedRoot;
    table->CompareRoutine = compare;
    table->AllocateRoutine = allocate;
    table->FreeRoutine = release;
    table->TableContext = context;
}

BOOLEAN WINAPI RtlIsGenericTableEmptyAvl( RTL_AVL_TABLE *table )
{
    return !table->NumberGenericTableElements;
}

ULONG WINAPI RtlNumberGenericTableElementsAvl( RTL_AVL_TABLE *table )
{
    return table->NumberGenericTableElements;
}

void *WINAPI RtlLookupElementGenericTableFullAvl( RTL_AVL_TABLE *table, void *buffer, void **parent,
                                                TABLE_SEARCH_RESULT *result )
{
    RTL_BALANCED_LINKS *node = table->BalancedRoot.RightChild;

    *parent = NULL;
    *result = TableEmptyTree;
    while (node)
    {
        RTL_GENERIC_COMPARE_RESULTS cmp = table->CompareRoutine( table, buffer, node + 1 );

        *parent = node;
        if (cmp == GenericEqual)
        {
            *result = TableFoundNode;
            return node + 1;
        }
        *result = cmp == GenericLessThan ? TableInsertAsLeft : TableInsertAsRight;
        node = cmp == GenericLessThan ? node->LeftChild : node->RightChild;
    }
    return NULL;
}

void *WINAPI RtlLookupElementGenericTableAvl( RTL_AVL_TABLE *table, void *buffer )
{
    TABLE_SEARCH_RESULT result;
    void *parent;

    return RtlLookupElementGenericTableFullAvl( table, buffer, &parent, &result );
}

void *WINAPI RtlLookupFirstMatchingElementGenericTableAvl( RTL_AVL_TABLE *table, void *buffer, void **restart )
{
    RTL_BALANCED_LINKS *node = table->BalancedRoot.RightChild, *first = NULL;

    /* Comparisons against a search key may match more than one stored key. */
    while (node)
    {
        RTL_GENERIC_COMPARE_RESULTS cmp = table->CompareRoutine( table, buffer, node + 1 );

        if (cmp == GenericEqual) first = node;
        node = cmp == GenericGreaterThan ? node->RightChild : node->LeftChild;
    }
    *restart = first;
    return first ? first + 1 : NULL;
}

void *WINAPI RtlInsertElementGenericTableFullAvl( RTL_AVL_TABLE *table, void *buffer, CLONG size, BOOLEAN *inserted,
                                                void *parent, TABLE_SEARCH_RESULT result )
{
    struct avl_entry *entry, *first = table->OrderedPointer;
    RTL_BALANCED_LINKS *node;

    if (inserted) *inserted = FALSE;
    if (result == TableFoundNode) return (RTL_BALANCED_LINKS *)parent + 1;
    if (size > INT_MAX - sizeof(*entry)) return NULL;
    if (!(entry = table->AllocateRoutine( table, sizeof(*entry) + size ))) return NULL;
    memset( entry, 0, sizeof(*entry) );
    entry->height = 1;
    node = &entry->links;
    memcpy( node + 1, buffer, size );
    node->Parent = result == TableEmptyTree ? &table->BalancedRoot : parent;
    if (result == TableInsertAsLeft) node->Parent->LeftChild = node;
    else node->Parent->RightChild = node;
    if (!first)
    {
        table->OrderedPointer = entry;
        entry->prev = entry->next = entry;
    }
    else
    {
        entry->next = first;
        entry->prev = first->prev;
        first->prev->next = entry;
        first->prev = entry;
    }
    ++table->NumberGenericTableElements;
    rebalance( table, node );
    if (inserted) *inserted = TRUE;
    return node + 1;
}

void *WINAPI RtlInsertElementGenericTableAvl( RTL_AVL_TABLE *table, void *buffer, CLONG size, BOOLEAN *inserted )
{
    TABLE_SEARCH_RESULT result;
    void *parent;

    RtlLookupElementGenericTableFullAvl( table, buffer, &parent, &result );
    return RtlInsertElementGenericTableFullAvl( table, buffer, size, inserted, parent, result );
}

void *WINAPI RtlGetElementGenericTableAvl( RTL_AVL_TABLE *table, ULONG index )
{
    struct avl_entry *entry = table->OrderedPointer;

    if (index >= table->NumberGenericTableElements) return NULL;
    if (index <= table->NumberGenericTableElements / 2)
        while (index--) entry = entry->next;
    else
        while (index++ < table->NumberGenericTableElements) entry = entry->prev;
    return &entry->links + 1;
}

void *WINAPI RtlEnumerateGenericTableWithoutSplayingAvl( RTL_AVL_TABLE *table, void **restart )
{
    RTL_BALANCED_LINKS *node = neighbour( *restart ? *restart : &table->BalancedRoot, TRUE );

    if (!node) return NULL;
    *restart = node;
    return node + 1;
}

void *WINAPI RtlEnumerateGenericTableAvl( RTL_AVL_TABLE *table, BOOLEAN restart )
{
    if (restart) table->RestartKey = NULL;
    return RtlEnumerateGenericTableWithoutSplayingAvl( table, (void **)&table->RestartKey );
}

BOOLEAN WINAPI RtlDeleteElementGenericTableAvl( RTL_AVL_TABLE *table, void *buffer )
{
    RTL_BALANCED_LINKS *node, *successor, *parent;
    struct avl_entry *entry;
    TABLE_SEARCH_RESULT result;
    void *found;

    if (!RtlLookupElementGenericTableFullAvl( table, buffer, &found, &result )) return FALSE;
    node = found;
    entry = entry_from_links( node );
    if (table->RestartKey == node) table->RestartKey = neighbour( node, FALSE );

    if (node->LeftChild && node->RightChild)
    {
        successor = neighbour( node, TRUE );
        if (successor->Parent == node) parent = successor;
        else
        {
            parent = successor->Parent;
            replace_node( successor, successor->RightChild );
            successor->RightChild = node->RightChild;
            successor->RightChild->Parent = successor;
        }
        replace_node( node, successor );
        successor->LeftChild = node->LeftChild;
        successor->LeftChild->Parent = successor;
    }
    else
    {
        parent = node->Parent;
        replace_node( node, node->LeftChild ? node->LeftChild : node->RightChild );
    }
    entry->next->prev = entry->prev;
    entry->prev->next = entry->next;
    if (entry == table->OrderedPointer) table->OrderedPointer = entry == entry->next ? NULL : entry->next;
    --table->NumberGenericTableElements;
    ++table->DeleteCount;
    rebalance( table, parent );
    table->FreeRoutine( table, entry );
    return TRUE;
}
