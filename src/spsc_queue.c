#include "nexus/spsc_queue.h"

#include <stdlib.h>
#include <string.h>

int nexus_queue_init(nexus_spsc_queue_t *queue, size_t capacity) {
    if (queue == NULL || capacity < 2 || (capacity & (capacity - 1)) != 0) return -1;
    memset(queue, 0, sizeof(*queue));
    queue->buffer = malloc(capacity * sizeof(nexus_event_t));
    if (queue->buffer == NULL) return -1;
    queue->capacity = capacity;
    atomic_init(&queue->head, 0);
    atomic_init(&queue->tail, 0);
    pthread_mutex_init(&queue->push_mutex, NULL);
    return 0;
}

void nexus_queue_destroy(nexus_spsc_queue_t *queue) {
    if (queue == NULL) return;
    free(queue->buffer);
    queue->buffer = NULL;
    queue->capacity = 0;
    pthread_mutex_destroy(&queue->push_mutex);
}

bool nexus_queue_push(nexus_spsc_queue_t *queue, const nexus_event_t *item) {
    if (queue == NULL || queue->buffer == NULL || item == NULL) return false;
    pthread_mutex_lock(&queue->push_mutex);
    const size_t tail = atomic_load_explicit(&queue->tail, memory_order_relaxed);
    const size_t next_tail = (tail + 1) & (queue->capacity - 1);
    if (next_tail == atomic_load_explicit(&queue->head, memory_order_acquire)) {
        pthread_mutex_unlock(&queue->push_mutex);
        return false;
    }
    queue->buffer[tail] = *item;
    atomic_store_explicit(&queue->tail, next_tail, memory_order_release);
    pthread_mutex_unlock(&queue->push_mutex);
    return true;
}

bool nexus_queue_pop(nexus_spsc_queue_t *queue, nexus_event_t *out) {
    if (queue == NULL || queue->buffer == NULL || out == NULL) return false;
    const size_t head = atomic_load_explicit(&queue->head, memory_order_relaxed);
    if (head == atomic_load_explicit(&queue->tail, memory_order_acquire)) return false;
    *out = queue->buffer[head];
    atomic_store_explicit(&queue->head, (head + 1) & (queue->capacity - 1), memory_order_release);
    return true;
}

size_t nexus_queue_size(const nexus_spsc_queue_t *queue) {
    if (queue == NULL) return 0;
    const size_t head = atomic_load_explicit(&queue->head, memory_order_acquire);
    const size_t tail = atomic_load_explicit(&queue->tail, memory_order_acquire);
    return (tail - head) & (queue->capacity - 1);
}

size_t nexus_queue_capacity(const nexus_spsc_queue_t *queue) {
    return queue != NULL ? queue->capacity : 0;
}
