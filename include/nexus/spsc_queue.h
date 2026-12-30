/* Bounded event queue (port of nexus/include/spsc_queue.h).
 *
 * Capacity must be a power of two. The producer side is serialized with a
 * mutex (multi-producer safe); the single consumer side is lock-free. One
 * slot is kept free, so capacity - 1 events fit.
 */
#ifndef NEXUS_SPSC_QUEUE_H
#define NEXUS_SPSC_QUEUE_H

#include "limit_order_book.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct {
    nexus_event_t *buffer;
    size_t capacity;
    _Atomic size_t head;
    _Atomic size_t tail;
    pthread_mutex_t push_mutex;
} nexus_spsc_queue_t;

/* Returns 0 on success, -1 if capacity is not a power of two >= 2 or malloc fails. */
int nexus_queue_init(nexus_spsc_queue_t *queue, size_t capacity);
void nexus_queue_destroy(nexus_spsc_queue_t *queue);

bool nexus_queue_push(nexus_spsc_queue_t *queue, const nexus_event_t *item);
bool nexus_queue_pop(nexus_spsc_queue_t *queue, nexus_event_t *out);
size_t nexus_queue_size(const nexus_spsc_queue_t *queue);
size_t nexus_queue_capacity(const nexus_spsc_queue_t *queue);

#endif /* NEXUS_SPSC_QUEUE_H */
