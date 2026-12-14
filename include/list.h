/*
 * SPDX-License-Identifier: MIT
 *
 * Doubly linked list, ported from Avatar OS include/list.h for task-lab.
 * All operations are header-only static inline functions; the list does not
 * allocate memory and is not internally synchronized.
 */
#ifndef TASK_LAB_LIST_H
#define TASK_LAB_LIST_H

#include "types.h"

typedef struct list_node {
    struct list_node *pre;
    struct list_node *next;
} list_node_t;

typedef struct list {
    list_node_t *first;
    list_node_t *last;
    int32_t count;
} list_t;

static inline void list_node_init(list_node_t *node)
{
    node->pre = NULL;
    node->next = NULL;
}

static inline list_node_t *list_node_pre(list_node_t *node)
{
    return node->pre;
}

static inline list_node_t *list_node_next(list_node_t *node)
{
    return node->next;
}

static inline int32_t list_is_empty(list_t *list)
{
    return list->count == 0;
}

static inline int32_t list_count(list_t *list)
{
    return list->count;
}

static inline list_node_t *list_first(list_t *list)
{
    return list->first;
}

static inline list_node_t *list_last(list_t *list)
{
    return list->last;
}

static inline void list_init(list_t *list)
{
    list->first = NULL;
    list->last = NULL;
    list->count = 0;
}

static inline void list_insert_first(list_t *list, list_node_t *node)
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

static inline void list_insert_last(list_t *list, list_node_t *node)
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

static inline void list_insert_before(list_t *list, list_node_t *pos,
                                      list_node_t *node)
{
    if (pos == NULL) {
        list_insert_last(list, node);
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

static inline list_node_t *list_delete_first(list_t *list)
{
    list_node_t *remove_node;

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

static inline list_node_t *list_delete(list_t *list, list_node_t *node)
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

static inline int32_t list_contains(list_t *list, list_node_t *node)
{
    list_node_t *cur = list->first;

    while (cur != NULL) {
        if (cur == node)
            return 1;
        cur = cur->next;
    }
    return 0;
}

#define offset_in_parent(parent_type, node_name) \
    offsetof(parent_type, node_name)

#define parent_addr(node, parent_type, node_name) \
    ((uintptr_t)(node) - offset_in_parent(parent_type, node_name))

#define list_node_parent(node, parent_type, node_name) \
    ((parent_type *)((node) != NULL ? \
        parent_addr((node), parent_type, node_name) : (uintptr_t)0))

#endif /* TASK_LAB_LIST_H */
