#ifndef COTOCOA_INTERNAL_H
#define COTOCOA_INTERNAL_H
#include "cotocoa.h"
#include "cotocoa_plan.h"
#include <stdatomic.h>

/* All traffic between programs is point to point on data_comm. A producer sends a
 * notice and the payload; the consumer answers `done` when it has completed the
 * message, which frees the producer's slot. On the same node the consumer reads the
 * payload from the slot itself (cotocoa_shared.c). */
enum { TAG_NOTICE = 1, TAG_DONE = 2, TAG_PAYLOAD = 16 };   /* + connection */

typedef struct {
    int32_t connection;     /* -1: the sender has nothing more to send */
    int32_t form, dtype, ndim, has_time, source_rank, slot;
    int32_t pid, fd, reserved;      /* fd>=0: the payload is in the slot, which this process shares */
    int64_t sequence, step, elements;
    double time;
    int64_t offset[3], shape[3], global_shape[3];
} ctco_notice;
typedef struct { int32_t connection, slot; int64_t sequence; } ctco_done;

/* How the producer extracts the frames of a connection, as its consumer knows it. */
typedef struct ctco_origin ctco_origin;

struct cotocoa_message {
    cotocoa_context *context;
    cotocoa_metadata metadata;
    void *data;
    int64_t *ids;           /* of rows that have them */
    int completed, sender;  /* world rank that waits for `done` */
    ctco_done done;
    ctco_origin *origin;    /* frames only */
};

/* In front of the data of a slot in shared memory: the sequence of the share that is
 * there and of the last one taken, and the size of a share whose size varies. */
typedef struct { _Atomic int64_t written, taken; int64_t bytes, reserved[5]; } ctco_mark;
static inline ctco_mark *ctco_mark_of(char *data) { return (ctco_mark *)data-1; }
static inline void ctco_mark_written(char *data, int64_t sequence)
{ atomic_store_explicit(&ctco_mark_of(data)->written, sequence, memory_order_release); }
static inline void ctco_mark_taken(char *data, int64_t sequence)
{ atomic_store_explicit(&ctco_mark_of(data)->taken, sequence, memory_order_release); }
/* For the consumer: this share is there and not taken yet. */
static inline int ctco_mark_ready(char *data, int64_t sequence)
{
    ctco_mark *m=ctco_mark_of(data);
    return atomic_load_explicit(&m->written, memory_order_acquire)==sequence && atomic_load_explicit(&m->taken, memory_order_relaxed)!=sequence;
}
/* For the producer: nothing that it wrote is waiting. */
static inline int ctco_mark_gone(char *data)
{
    ctco_mark *m=ctco_mark_of(data);
    return atomic_load_explicit(&m->taken, memory_order_acquire)==atomic_load_explicit(&m->written, memory_order_relaxed);
}

/* HELD waits here: a task until a group of workers is free, the newest array of a
 * `latest` connection while enough older ones are with the consumer. DONE: the consumer has answered. */
enum { SLOT_FREE = 0, SLOT_HELD = 1, SLOT_SENT = 2, SLOT_DONE = 3 };
typedef struct {
    int state, borrowed, group;     /* group of workers that has the task */
    char *buffer;
    size_t capacity;
    uint64_t serial;        /* changes with every array put here; tickets compare it */
    cotocoa_array_view view;
    MPI_Request requests[2];
    ctco_notice notice;
} ctco_slot;

typedef struct {
    ctco_slot *slots;       /* producer */
    int next_slot, published;       /* published: frames, not send */
    int fd;                         /* of the slots in shared memory, or -1 */
    int64_t sequence, *received;    /* consumer: last sequence of each source rank */
    struct { char *data; size_t capacity; } *views;     /* consumer: the shared slots of each source rank */
    ctco_origin *origin;
} ctco_route;

struct cotocoa_context {
    ctco_plan plan;
    ctco_route *routes;
    struct ctco_exports *exports;
    int role, program, rank, ranks, owns_mpi, ended, byes;
    MPI_Comm comm;          /* the program's own communicator, given to the user */
    MPI_Comm data_comm;     /* all ranks of the job */
    MPI_Comm agree_comm;    /* the program: agreement between its ranks */
    cotocoa_message *active;
    cotocoa_ticket *tickets;
    uint64_t serial;
    int held;
    int *busy[COTOCOA_MAX_PROGRAMS];    /* groups that work on a task of this rank */
    char *near[COTOCOA_MAX_PROGRAMS];   /* groups whose first rank can read the memory of this one */
    int probe;                          /* file by which the others find that out */
    int world_rank, world_size, current_connection, status_failed, status_due, status_waits, status_fd;
    int64_t current_step;
    uint64_t sent, received, completed, dropped;
    double started, last_status, waited;
    unsigned looks;
    const char *status_directory;
    size_t status_bytes;
    char phase[64];
};

/* cotocoa.c */
int ctco_fail(cotocoa_error *error, int code, const char *format, ...);
void ctco_tell_launcher(char event);
void ctco_waited(double started);      /* add the time since then to cotocoa_waited */
void ctco_fatal(cotocoa_context *ctx, const char *format, ...);
void ctco_status(cotocoa_context *ctx, const char *phase, const char *detail, int force);
void ctco_guard(const char *operation, double started);
void ctco_wait_request(MPI_Request *request, const char *operation);
MPI_Datatype ctco_mpi_type(int dtype);
int ctco_check_view(const char *name, const cotocoa_array_view *array, int allow_empty, cotocoa_error *error);
/* The slot whose turn it is, after its previous content has been consumed. */
int ctco_next_slot(cotocoa_context *ctx, int connection);
int ctco_slot_free(cotocoa_context *ctx, ctco_slot *slot);
int ctco_reserve(cotocoa_context *ctx, int connection, int slot, size_t bytes);
/* The data of a source rank's shared slot, with room for this many bytes. */
char *ctco_view(cotocoa_context *ctx, int connection, int source, int slot, int pid, int fd, size_t bytes);
void ctco_send_notice(cotocoa_context *ctx, int connection, ctco_slot *slot, int target);
int ctco_consumer_rank(const cotocoa_context *ctx, int connection);

/* cotocoa_shared.c */
int ctco_shared_file(const char *name, int slots);          /* -1: not available */
void ctco_shared_close(int fd);
int ctco_shared_reaches(int pid, int fd, const char *name); /* can this process open that file? */
char *ctco_shared_map(int pid, int fd, int slot, size_t bytes);     /* pid 0: this process */
void ctco_shared_unmap(char *data, size_t bytes);

/* cotocoa_assembly.c: a box of the frame from consecutive elements, first axis first. */
void ctco_place(char *frame, const int64_t *whole, const int64_t *offset, const int64_t *shape, const char *part, size_t unit);

/* cotocoa_export.c */
/* n values from a strided line of an array to consecutive ones of type `wire`. */
void ctco_copy_line(char *to, int wire, const char *from, int dtype, int64_t stride, int64_t n);
void ctco_exports_finish(cotocoa_context *ctx);
void ctco_exports_check_unused(cotocoa_context *ctx);
void ctco_exports_free(cotocoa_context *ctx);
void ctco_receive_frame(cotocoa_context *ctx, const ctco_notice *notice, cotocoa_message *message);
void ctco_origin_release(ctco_origin *origin);
#endif
