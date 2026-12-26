#ifndef COTOCOA_INTERNAL_H
#define COTOCOA_INTERNAL_H
#include "cotocoa.h"
#include "cotocoa_plan.h"

/* All traffic between programs is point to point on data_comm. A producer sends a
 * notice and the payload; the consumer answers `done` when it has completed the
 * message, which frees the producer's slot. */
enum { TAG_NOTICE = 1, TAG_DONE = 2, TAG_PAYLOAD = 16 };   /* + connection */

typedef struct {
    int32_t connection;     /* -1: the sender has nothing more to send */
    int32_t form, dtype, ndim, has_time, source_rank, slot, reserved;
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
    int64_t sequence, *received;    /* consumer: last sequence of each source rank */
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
    int world_rank, world_size, current_connection, status_failed, status_fd;
    int64_t current_step;
    uint64_t sent, received, completed, dropped;
    double started, last_status;
    char phase[64];
};

/* cotocoa.c */
int ctco_fail(cotocoa_error *error, int code, const char *format, ...);
void ctco_tell_launcher(char event);
void ctco_fatal(cotocoa_context *ctx, const char *format, ...);
void ctco_status(cotocoa_context *ctx, const char *phase, const char *detail, int force);
void ctco_guard(const char *operation, double started);
void ctco_wait_request(MPI_Request *request, const char *operation);
MPI_Datatype ctco_mpi_type(int dtype);
int ctco_check_view(const char *name, const cotocoa_array_view *array, int allow_empty, cotocoa_error *error);
/* The slot whose turn it is, after its previous content has been consumed. */
int ctco_next_slot(cotocoa_context *ctx, int connection);
int ctco_slot_free(cotocoa_context *ctx, ctco_slot *slot);
int ctco_reserve(ctco_slot *slot, size_t bytes);
void ctco_send_notice(cotocoa_context *ctx, int connection, ctco_slot *slot, int target);
int ctco_consumer_rank(const cotocoa_context *ctx, int connection);

/* cotocoa_export.c */
void ctco_exports_finish(cotocoa_context *ctx);
void ctco_exports_check_unused(cotocoa_context *ctx);
void ctco_exports_free(cotocoa_context *ctx);
void ctco_receive_frame(cotocoa_context *ctx, const ctco_notice *notice, cotocoa_message *message);
void ctco_origin_release(ctco_origin *origin);
#endif
