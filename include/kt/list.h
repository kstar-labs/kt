/*
 * SPDX-License-Identifier: MIT
 *
 * 双向链表，从 Avatar OS 的 list.h 移植到 task-lab。
 * 所有操作都是头文件内的 static inline 函数；链表不分配内存，
 * 内部也不做同步。
 */
#ifndef KT_LIST_H
#define KT_LIST_H

#include "kt/types.h"

typedef struct kt_list_node {
    struct kt_list_node *pre;
    struct kt_list_node *next;
} kt_list_node_t;

typedef struct kt_list {
    kt_list_node_t *first;
    kt_list_node_t *last;
    int32_t count;
} kt_list_t;

static inline void kt_list_node_init(kt_list_node_t *node)
{
    node->pre = NULL;
    node->next = NULL;
}

static inline kt_list_node_t *kt_list_node_pre(kt_list_node_t *node)
{
    return node->pre;
}

static inline kt_list_node_t *kt_list_node_next(kt_list_node_t *node)
{
    return node->next;
}

static inline int32_t kt_list_is_empty(kt_list_t *list)
{
    return list->count == 0;
}

static inline int32_t kt_list_count(kt_list_t *list)
{
    return list->count;
}

static inline kt_list_node_t *kt_list_first(kt_list_t *list)
{
    return list->first;
}

static inline kt_list_node_t *kt_list_last(kt_list_t *list)
{
    return list->last;
}

static inline void kt_list_init(kt_list_t *list)
{
    list->first = NULL;
    list->last = NULL;
    list->count = 0;
}

static inline void kt_list_insert_first(kt_list_t *list, kt_list_node_t *node)
{
    node->next = list->first;
    node->pre = NULL;

    if (list->count == 0) {
        list->last = node;
        list->first = node;
    } else {
        list->first->pre = node;
        list->first = node;
    }

    list->count++;
}

static inline void kt_list_insert_last(kt_list_t *list, kt_list_node_t *node)
{
    node->pre = list->last;
    node->next = NULL;

    if (list->count == 0) {
        list->first = node;
        list->last = node;
    } else {
        list->last->next = node;
        list->last = node;
    }

    list->count++;
}

static inline void kt_list_insert_before(kt_list_t *list, kt_list_node_t *pos,
                                      kt_list_node_t *node)
{
    if (pos == NULL) {
        kt_list_insert_last(list, node);
        return;
    }

    node->next = pos;
    node->pre = pos->pre;
    if (pos->pre != NULL)
        pos->pre->next = node;
    else
        list->first = node;
    pos->pre = node;
    list->count++;
}

static inline kt_list_node_t *kt_list_delete_first(kt_list_t *list)
{
    kt_list_node_t *remove_node;

    if (list->count == 0)
        return NULL;

    remove_node = list->first;
    list->first = remove_node->next;

    if (list->first == NULL) {
        list->last = NULL;
    } else {
        list->first->pre = NULL;
    }

    remove_node->pre = NULL;
    remove_node->next = NULL;
    list->count--;
    return remove_node;
}

static inline kt_list_node_t *kt_list_delete(kt_list_t *list, kt_list_node_t *node)
{
    if (node->pre != NULL)
        node->pre->next = node->next;
    else
        list->first = node->next;

    if (node->next != NULL)
        node->next->pre = node->pre;
    else
        list->last = node->pre;

    node->pre = NULL;
    node->next = NULL;
    list->count--;
    return node;
}

static inline int32_t kt_list_contains(kt_list_t *list, kt_list_node_t *node)
{
    kt_list_node_t *cur = list->first;

    while (cur != NULL) {
        if (cur == node)
            return 1;
        cur = cur->next;
    }
    return 0;
}

#define kt_offset_in_parent(parent_type, node_name) \
    offsetof(parent_type, node_name)

#define kt_parent_addr(node, parent_type, node_name) \
    ((uintptr_t)(node) - kt_offset_in_parent(parent_type, node_name))

#define kt_list_node_parent(node, parent_type, node_name) \
    ((parent_type *)((node) != NULL ? \
        kt_parent_addr((node), parent_type, node_name) : (uintptr_t)0))

#endif /* KT_LIST_H */
