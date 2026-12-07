#ifndef DIALOS_CRASH_CONTEXT_H
#define DIALOS_CRASH_CONTEXT_H

#include <signal.h>
#include <stdint.h>

#define CRASH_OPERATION_ID_MASK 0xFFFu /* binary 1111 1111 1111: extracts 12 operation bits */
#define CRASH_QUERY_ID_MASK 0x7FFFFu /* binary 111 1111 1111 1111 1111: extracts 19 query bits */
#define CRASH_QUERY_ID_SHIFT 12u

struct crash_context_marker {
    sig_atomic_t packed_identifier;
};

struct crash_context_marker crash_context_enter(uint32_t operation_id, uint32_t query_id);
void crash_context_restore(struct crash_context_marker marker);
struct crash_context_marker crash_context_current(void);
uint32_t crash_context_operation_id(struct crash_context_marker marker);
uint32_t crash_context_query_id(struct crash_context_marker marker);

#endif
