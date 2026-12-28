#ifndef COTOCOA_INTERNAL_H
#define COTOCOA_INTERNAL_H
#include "cotocoa_plan.h"
#ifndef COTOCOA_WITHOUT_MPI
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
typedef struct { int32_t connection, slot; int64_t sequence; } ctco_done;     /* in front of the value, for an input */

/* What a model has to know to answer one question: plain memory that any process of its program can use. */
typedef struct {
    int32_t dtype, ndim, parts, grid_ndim;  /* parts: how many ranks get their own part of the array; 0: rank 0 gets all of it */
    int64_t shape[3];
    char axes[3][64], units[64], time_unit[64];
    int64_t grid_shape[3], low[3], count[3];    /* the points of the grid of define_input that the array is for */
    char grid_axes[3][64];
} ctco_wanted;
struct cotocoa_question {
    int64_t bytes;          /* of all this */
    ctco_done done;
    ctco_wanted wanted;
    int64_t boxes[][7];     /* rank, offset and shape of these parts; that of rank 0 comes first and may be empty */
};
typedef struct ctco_input ctco_input;
typedef struct ctco_reply ctco_reply;
typedef struct ctco_early ctco_early;

/* How the producer extracts the frames of a connection, as its consumer knows it. */
typedef struct ctco_origin ctco_origin;

struct cotocoa_message {
    cotocoa_context *context;
    cotocoa_metadata metadata;
    void *data;
    int64_t *ids;           /* of rows that have them */
    int completed, answered;    /* the sender knows that it may go on */
    ctco_notice notice;
    ctco_origin *origin;    /* frames only */
    cotocoa_question *question; int replied;    /* inputs only */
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
    ctco_origin *origin;            /* and whether all ranks of the consumer know it */
    int described;
    ctco_input *input;              /* producer */
    cotocoa_question *question;     /* consumer: of the first one */
    int64_t passed;                 /* the last look at the arrivals that found one that is not all here */
} ctco_route;

/* A frame whose notice rank 0 of the consumer has. It takes the shares as they come, and delivers other messages
 * in the meantime: a rank of the producer may wait for those before it gets to its share. */
typedef struct {
    ctco_notice notice;
    int begun, missing;             /* shares that have not come */
    int here, answered;             /* all have come, and the sender knows */
    void *data;
    int64_t *ids, rows;
    int *counts;                    /* rows: values from each rank, -1 if not known */
    MPI_Message *pending;
} ctco_arrival;

struct cotocoa_context {
    ctco_plan plan;
    ctco_route *routes;
    struct ctco_exports *exports;
    char *spare; size_t spare_bytes;        /* for the next value that comes */
    ctco_reply *replies;                    /* on their way */
    ctco_early *early;                      /* values for steps that this rank has not come to */
    int inputs_checked; char *input_ports;  /* names given to define_input: "a, b" */
    int role, program, rank, ranks, owns_mpi, ended, byes;
    int listeners;          /* ranks that receive: all, or only rank 0 */
    int alone;              /* receive_alone was called */
    MPI_Comm comm;          /* the program's own communicator, given to the user */
    MPI_Comm data_comm;     /* all ranks of the job */
    MPI_Comm agree_comm;    /* the program: agreement between its ranks */
    cotocoa_message *active;
    cotocoa_ticket *tickets;
    uint64_t serial;
    int held;
    ctco_arrival *arrivals; int arrival_count, arrival_capacity;    /* in the order of their notices */
    int64_t pass, passed[COTOCOA_MAX_PROGRAMS];                     /* looks at them, and the last that found one of a program */
    int64_t asked[COTOCOA_MAX_PROGRAMS];                            /* the last that left a question of a program */
    int *busy[COTOCOA_MAX_PROGRAMS];    /* groups that work on a task of this rank */
    char *near[COTOCOA_MAX_PROGRAMS];   /* groups whose first rank can read the memory of this one */
    int probe;                          /* file by which the others find that out */
    int world_rank, world_size, current_connection, status_due, status_waits;
    int64_t current_step;
    uint64_t sent, received, completed, dropped;
    double started, last_status, waited;
    unsigned looks;
    const char *status_directory; struct ctco_recorder *recorder;
    size_t status_bytes;
    char phase[64];
};

static inline int ctco_groups_of(const ctco_program *a) { return a->ranks/a->group_size; }

/* cotocoa_launch.c */
void ctco_tell_launcher(char event);

/* cotocoa.c */
void ctco_waited(double started);      /* add the time since then to cotocoa_waited */
void ctco_fatal(cotocoa_context *ctx, const char *format, ...);
void ctco_guard(const char *operation, double started);
void ctco_wait_request(MPI_Request *request, const char *operation);
MPI_Datatype ctco_mpi_type(int dtype);
cotocoa_array_view ctco_make_view(const void *data, int dtype, int ndim, const int64_t *shape, int order);

/* cotocoa_status.c */
void ctco_status(cotocoa_context *ctx, const char *phase, const char *detail, int force);
/* Wait until the last status is on the disk, but not longer than this. */
void ctco_status_end(cotocoa_context *ctx, double seconds);

/* cotocoa_send.c */
int ctco_check_view(const char *name, const cotocoa_array_view *array, int any_size, cotocoa_error *error);
/* The slot whose turn it is, after its previous content has been consumed. */
int ctco_next_slot(cotocoa_context *ctx, int connection);
/* Send what is held here and whose turn has come. */
void ctco_pump(cotocoa_context *ctx);
int ctco_slot_free(cotocoa_context *ctx, ctco_slot *slot);
int ctco_reserve(cotocoa_context *ctx, int connection, int slot, size_t bytes);
void ctco_release_slot(ctco_route *route, ctco_slot *slot);
void ctco_send_notice(cotocoa_context *ctx, int connection, ctco_slot *slot, int target);
int ctco_consumer_rank(const cotocoa_context *ctx, int connection);
void ctco_tickets_end(cotocoa_context *ctx);

/* cotocoa_receive.c */
/* The data of a source rank's shared slot, with room for this many bytes. */
char *ctco_view(cotocoa_context *ctx, int connection, int source, int slot, int pid, int fd, size_t bytes);
void ctco_drop_views(cotocoa_context *ctx, int connection);
void ctco_answer(cotocoa_context *ctx, const ctco_notice *notice);

/* cotocoa_shared.c */
int ctco_shared_file(const char *name, int slots);          /* -1: not available */
void ctco_shared_close(int fd);
int ctco_shared_reaches(int pid, int fd, const char *name); /* can this process open that file? */
char *ctco_shared_map(int pid, int fd, int slot, size_t bytes);     /* pid 0: this process */
void ctco_shared_unmap(char *data, size_t bytes);

/* cotocoa_assembly.c: a box of the frame from consecutive elements, first axis first. */
void ctco_place(char *frame, const int64_t *whole, const int64_t *offset, const int64_t *shape, const char *part, size_t unit);

/* cotocoa_define.c */
/* The selected points of a grid: point k of an axis is at low + k*stride. */
typedef struct { int64_t low[3], stride[3], count[3]; int fixed[3]; } ctco_selection;
/* Turn the configured ranges, whose axes exist, into grid points. Negative positions count from the end. */
int ctco_choose(const char *connection, const cotocoa_grid *g, const ctco_range *ranges, int count, ctco_selection *s, cotocoa_error *error);
void ctco_exports_check_unused(cotocoa_context *ctx);
void ctco_exports_free(cotocoa_context *ctx);

/* cotocoa_publish.c */
/* n[0] x n[1] x n[2] elements of an array to those of type `wire` that are 1, into[1] and into[2] elements apart. */
void ctco_copy_box(char *to, int wire, const char *from, int dtype, const int64_t *n, const int64_t *strides, const int64_t *into);

/* cotocoa_export.c */
/* Send the frames whose triggers are known by now. Every wait of a producer does this: others may wait for its share. */
void ctco_exports_progress(cotocoa_context *ctx);
void ctco_exports_settle(cotocoa_context *ctx);     /* waits for all of them */
void ctco_exports_finish(cotocoa_context *ctx);

/* cotocoa_frames.c */
/* Rank 0 of a consumer: a notice, and the first frame of which every share is there. news: something came. */
void ctco_expect_frame(cotocoa_context *ctx, const ctco_notice *notice);
int ctco_next_frame(cotocoa_context *ctx, ctco_arrival *frame, int *news);
/* On all its ranks; `frame` counts on rank 0. */
void ctco_deliver_frame(cotocoa_context *ctx, const ctco_notice *notice, const ctco_arrival *frame, cotocoa_message *message);
void ctco_origin_release(ctco_origin *origin);

/* cotocoa_input.c */
void ctco_receive_question(cotocoa_context *ctx, const ctco_notice *notice, cotocoa_message *message);
int ctco_question_positions(const cotocoa_message *m, int axis, int64_t capacity, double *values, int64_t *count, cotocoa_error *error);
void ctco_inputs_check_unused(cotocoa_context *ctx);
void ctco_inputs_free(cotocoa_context *ctx);
void ctco_replies_finish(cotocoa_context *ctx);
void ctco_inputs_finish(cotocoa_context *ctx);
/* Keep the value in `spare` for a step that this rank has not come to. */
void ctco_keep_early(cotocoa_context *ctx, size_t bytes);
#endif
#endif
