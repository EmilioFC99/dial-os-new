#include "crash_context.h"

static _Thread_local volatile sig_atomic_t active_packed_identifier;

struct crash_context_marker crash_context_enter(uint32_t operation_id, uint32_t query_id) {
    struct crash_context_marker previous_marker = crash_context_current();
    active_packed_identifier =
        (sig_atomic_t)(((query_id & CRASH_QUERY_ID_MASK) << CRASH_QUERY_ID_SHIFT) |
                       (operation_id & CRASH_OPERATION_ID_MASK));
    return previous_marker;
}

void crash_context_restore(struct crash_context_marker marker) {
    active_packed_identifier = marker.packed_identifier;
}

struct crash_context_marker crash_context_current(void) {
    struct crash_context_marker active_marker = {
        .packed_identifier = active_packed_identifier,
    };
    return active_marker;
}

uint32_t crash_context_operation_id(struct crash_context_marker marker) {
    return (uint32_t)marker.packed_identifier & CRASH_OPERATION_ID_MASK;
}

uint32_t crash_context_query_id(struct crash_context_marker marker) {
    return ((uint32_t)marker.packed_identifier >> CRASH_QUERY_ID_SHIFT) & CRASH_QUERY_ID_MASK;
}
