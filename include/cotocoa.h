#ifndef COTOCOA_H
#define COTOCOA_H

#include <stddef.h>
#include <stdint.h>
#ifndef COTOCOA_WITHOUT_MPI     /* then only cotocoa_export_* (without launch) and cotocoa_launch_rank, _size */
#include <mpi.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

enum { COTOCOA_OK = 0, COTOCOA_END = 1,
       COTOCOA_INVALID = -1, COTOCOA_STATE = -2, COTOCOA_MEMORY = -3 };
enum { COTOCOA_FLOAT64 = 1, COTOCOA_FLOAT32 = 2, COTOCOA_INT32 = 3,
       COTOCOA_ORDER_C = 0, COTOCOA_ORDER_F = 1 };
enum { COTOCOA_STREAM = 0, COTOCOA_TASK = 1, COTOCOA_INPUT = 2 };
enum { COTOCOA_ALL = 0, COTOCOA_LATEST = 1 };
/* What a message holds: an array one rank sent, or a frame that every rank of the
 * producer published together, extracted from a grid or from a table of rows. */
enum { COTOCOA_ARRAY = 0, COTOCOA_GRID = 1, COTOCOA_ROWS = 2 };
enum { COTOCOA_MAX_COLUMNS = 32 };

typedef struct cotocoa_context cotocoa_context;
typedef struct cotocoa_message cotocoa_message;
typedef struct cotocoa_ticket cotocoa_ticket;
typedef struct cotocoa_assembler cotocoa_assembler;

typedef struct {
    int code;
    char message[512];
} cotocoa_error;

typedef struct {
    const void *data;
    int dtype, ndim;
    int64_t shape[3], strides[3];
} cotocoa_array_view;

/* global_shape is optional (all zero: not given). */
typedef struct {
    int64_t step;
    int has_time;
    double time;
    int64_t offset[3];
    int64_t global_shape[3];
} cotocoa_send_options;

typedef struct {
    int64_t step, sequence;
    int source_rank, has_time;
    double time;
    int64_t shape[3], global_shape[3], offset[3];
    char axes[3][64], units[64], time_unit[64];
    int dtype, ndim;
    int kind, connection_id, source_count;
    char name[64], port[64], source[64];
    int delivery;
    /* A frame has source_rank -1 and also describes where it was taken from: the
     * grid of the producer, or the columns of its rows (one per second index). */
    int form, grid_ndim, column_count;
    int64_t grid_shape[3];
    char grid_axes[3][64];
    char source_port[64], reduce[64];    /* reduce: min, max, sum, mean, or empty */
} cotocoa_metadata;

/* The part of a global grid that the calling rank owns. The parts of all ranks of
 * the program must cover the grid without overlap; ghost cells are not owned.
 * axes, units and time_unit may be empty. */
typedef struct {
    int dtype, ndim;
    int64_t shape[3];   /* the whole grid */
    int64_t offset[3];  /* first owned point */
    int64_t count[3];   /* owned points; 0 if this rank has none */
    char axes[3][64], units[64], time_unit[64];
} cotocoa_grid;

/* A column of a table that stays where the program keeps it: element i is at
 * data + i*stride bytes, and its value is multiplied by scale. */
enum { COTOCOA_INT64 = 4 };
typedef struct {
    const void *data;
    int dtype;
    int64_t stride;
    double scale;
} cotocoa_column;
/* Rows count only where low <= value <= high, before any selection. */
typedef struct {
    cotocoa_column column;
    double low, high;
} cotocoa_row_filter;

/* open and close are collective across all programs of the job. Every process gives
 * the name of its program; ranks of one program must be consecutive. The plan (which
 * programs exist and what connects them) comes from the file that `cotocoa run`
 * names in COTOCOA_PLAN, or as text from the ranks of a program that has it (see
 * src/cotocoa_plan.h); the others pass NULL and learn it from them.
 * One context per process, for one open/close lifetime. */
int cotocoa_open(const char *name, const char *plan,
                 cotocoa_context **out, cotocoa_error *error);
int cotocoa_close(cotocoa_context *ctx, cotocoa_error *error);
#ifndef COTOCOA_WITHOUT_MPI
MPI_Comm cotocoa_comm(const cotocoa_context *ctx);
MPI_Fint cotocoa_comm_f(const cotocoa_context *ctx);
#endif
/* Seconds that this process has waited for others in the calls of this context. */
double cotocoa_waited(const cotocoa_context *ctx);
void cotocoa_abort(cotocoa_context *ctx, const cotocoa_error *error);

/* Before MPI_Init: one executable can start the other programs of its job. A process
 * learns its rank and the number of ranks from the environment of the launcher
 * (-1: unknown) and hands its place to another program with cotocoa_launch.
 * command is a line for /bin/sh. The call returns only if nothing was started; a
 * command that fails ends the job. */
int cotocoa_launch_rank(void);
int cotocoa_launch_size(void);
int cotocoa_launch(const char *command, cotocoa_error *error);

/* The [export] table of a simulation's own input file: the programs that receive, what
 * each of them gets and which values they give, in the words of docs/EXPORT-TABLE.md. The simulation reads
 * its file, and passes the table on as JSON, without the entries that are its own.
 * read and the functions after it make no MPI call; launch comes before MPI_Init.
 *
 * program is the name of the simulation in the plan. provides lists what it can send,
 * one line each, `grid PORT AXIS ...` or `rows PORT COLUMN ...`, and what it can take
 * from other programs (define_input), `input PORT [AXIS ...]`; the table is
 * then checked against it, but for the axes of an input. NULL: a quantity is checked by
 * define_*, a value by the first cotocoa_input, and by nothing if there is none.
 * plan is the text for cotocoa_open, and lives as long as the object. ranks is the
 * number of ranks that the programs with a command take.
 * launch gives them the last ranks of the job, in the order of their names; there it
 * does not return. It returns COTOCOA_OK on the ranks of the simulation.
 * stop ends the program because of an error of read or launch, which every process of
 * the job gets: rank 0 writes the message, and is not ended by the others before. */
typedef struct cotocoa_export cotocoa_export;
int cotocoa_export_read(const char *program, const char *settings, const char *provides,
                        cotocoa_export **out, cotocoa_error *error);
const char *cotocoa_export_plan(const cotocoa_export *table);
int cotocoa_export_ranks(const cotocoa_export *table);
int cotocoa_export_launch(const cotocoa_export *table, cotocoa_error *error);
void cotocoa_export_release(cotocoa_export *table);
void cotocoa_export_stop(const cotocoa_error *error);

/* shape holds ndim entries, first axis first. */
cotocoa_array_view cotocoa_view_f64(const double *data, int ndim,
                                   const int64_t *shape, int order);
cotocoa_array_view cotocoa_view_f32(const float *data, int ndim,
                                   const int64_t *shape, int order);
cotocoa_array_view cotocoa_view_i32(const int32_t *data, int ndim,
                                   const int64_t *shape, int order);
cotocoa_send_options cotocoa_send_defaults(void);
/* Each rank sends its own array; type and shape are taken from the array and may
 * change from call to call. send returns once the array may be reused. */
int cotocoa_send(cotocoa_context *ctx, const char *name,
                 const cotocoa_array_view *array,
                 const cotocoa_send_options *options, cotocoa_error *error);
int cotocoa_flush(cotocoa_context *ctx, cotocoa_error *error);
/* A task goes to one free group of workers of the receiving program. The rank that
 * submits also hands out: a task that found no free group leaves at a later call of
 * submit, flush, close or a ticket's test or wait. */
int cotocoa_submit(cotocoa_context *ctx, const char *operation,
                   const cotocoa_array_view *array,
                   const cotocoa_send_options *options,
                   cotocoa_ticket **out, cotocoa_error *error);
/* Like send and submit without the copy: the array must remain allocated and
 * unchanged until the ticket completes (wait/test or flush). release(ticket) only
 * forgets the ticket. */
int cotocoa_borrow(cotocoa_context *ctx, const char *name,
                   const cotocoa_array_view *array,
                   const cotocoa_send_options *options,
                   cotocoa_ticket **out, cotocoa_error *error);
int cotocoa_submit_borrow(cotocoa_context *ctx, const char *operation,
                          const cotocoa_array_view *array,
                          const cotocoa_send_options *options,
                          cotocoa_ticket **out, cotocoa_error *error);
int cotocoa_ticket_test(cotocoa_ticket *ticket, int *done, cotocoa_error *error);
int cotocoa_ticket_wait(cotocoa_ticket *ticket, cotocoa_error *error);
void cotocoa_ticket_retain(cotocoa_ticket *ticket);
void cotocoa_ticket_release(cotocoa_ticket *ticket);

/* Data export. The program registers what it can provide (define_*), asks at every
 * step what is wanted (wants), and publishes it. The configuration decides what is
 * extracted and when; a port that no connection uses costs nothing. Every rank of
 * the program calls these in the same order.
 *
 * define_* are collective and come before the first wants or publish.
 * wants sets *wanted when a connection takes this port, or bases its trigger on it,
 * at this step. It is optional: publish decides by itself, but the program can then
 * not avoid computing an array that nobody takes.
 * needed gives the box of the grid that publish will read on this rank at the step
 * of the last wants (count 0: nothing), for programs that evaluate only that part.
 * publish takes an array whose first element is point options->offset of the grid
 * and which covers that box. Ranks without a selected point return at once. */
int cotocoa_define_grid(cotocoa_context *ctx, const char *port,
                        const cotocoa_grid *grid, cotocoa_error *error);
int cotocoa_wants(cotocoa_context *ctx, const char *port, int64_t step,
                  int *wanted, cotocoa_error *error);
int cotocoa_needed(cotocoa_context *ctx, const char *port, int64_t offset[3],
                   int64_t count[3], cotocoa_error *error);
int cotocoa_publish(cotocoa_context *ctx, const char *port,
                    const cotocoa_array_view *array,
                    const cotocoa_send_options *options, cotocoa_error *error);

/* Tables with any number of rows per rank, such as particles. id_column is the
 * column that identifies a row over time, or -1: it travels as a 64-bit integer, and
 * `sample` N then follows the same rows, about one in N, chosen by a hash of the id.
 * rows_begin names the columns in the order of define_rows, rows_scan selects from
 * rows [first, first+count), publish_rows sends what was selected.
 * rows_scan makes no MPI call, and threads may call it at the same time with
 * different lanes (0 <= lane < lanes); rows keep the order of the lanes.
 * rows_needs tells, after wants, whether a connection reads this column at that step.
 * If not, the program need not evaluate it, and its data may be NULL. */
int cotocoa_define_rows(cotocoa_context *ctx, const char *port, int columns,
                        const char *const *names, int id_column,
                        const char *time_unit, cotocoa_error *error);
int cotocoa_rows_needs(cotocoa_context *ctx, const char *port, int column,
                       int *needed, cotocoa_error *error);
int cotocoa_rows_begin(cotocoa_context *ctx, const char *port, int64_t step,
                       const cotocoa_column *columns, int filters,
                       const cotocoa_row_filter *filter, int lanes,
                       cotocoa_error *error);
int cotocoa_rows_scan(cotocoa_context *ctx, const char *port, int lane,
                      int64_t first, int64_t count, cotocoa_error *error);
int cotocoa_publish_rows(cotocoa_context *ctx, const char *port,
                         const cotocoa_send_options *options, cotocoa_error *error);

/* Inputs: values that another program computes for this one, such as an external field.
 * The simulation names what it can take (define_input) and asks for it in every step
 * (input). The configuration decides whether a program gives the value, how often, and
 * how many steps in advance it is asked; an input that nothing gives costs nothing.
 * Every rank of the program calls these in the same order.
 *
 * grid is the array that the program wants, float64 or float32. offset and count are
 * the part that this rank needs: parts may overlap, and count is 0 if it needs none.
 * Of a small array such as a uniform field, every rank wants all. The connection may
 * select a range on some axes: only these points are asked for and sent.
 * input writes the value that holds at options->step to where `values` points, an array of
 * the type and shape of this rank's part, without gaps, first axis first. Elements that
 * the connection does not select stay as they are. *given is the same on all ranks: 0, and
 * values stay as they are, if nothing gives this input or if the value has not changed
 * since the last call. The value for step s is asked for at step s-ahead, after everything
 * published before that call: what the other program does with those frames comes first.
 * time_step is the time between two steps. It is needed with has_time if ahead or every
 * of the connection make this call ask for another step than the present one.
 * input_range, after define_input, gives the box of the whole grid that values come for:
 * count is 0 if nothing gives this input. A single call does; it is not collective. */
int cotocoa_define_input(cotocoa_context *ctx, const char *port,
                         const cotocoa_grid *grid, cotocoa_error *error);
int cotocoa_input_range(const cotocoa_context *ctx, const char *port, int64_t offset[3],
                        int64_t count[3], cotocoa_error *error);
int cotocoa_input(cotocoa_context *ctx, const char *port,
                  const cotocoa_send_options *options, double time_step,
                  const cotocoa_array_view *values, int *given, cotocoa_error *error);

/* The program that gives the value receives a message of the kind COTOCOA_INPUT, whose
 * shape and dtype are those of the array that is wanted, without data. grid_shape is that
 * of define_input, and positions gives the points of it that are wanted. reply gives the
 * value, and comes before complete; if all ranks of a group receive, that of rank 0 counts.
 * After receive_alone, any process of the program may give it with answer, also later: the
 * question is plain memory of `bytes` bytes, which can be sent there. */
int cotocoa_reply(cotocoa_message *message, const cotocoa_array_view *values,
                  cotocoa_error *error);
typedef struct cotocoa_question cotocoa_question;
const cotocoa_question *cotocoa_message_question(const cotocoa_message *message, size_t *bytes);
int cotocoa_answer(cotocoa_context *ctx, const cotocoa_question *question,
                   const cotocoa_array_view *values, cotocoa_error *error);

/* receive and complete are collective within the consumer group. Successful
 * receive transfers ownership of a local snapshot to the caller. Complete
 * acknowledges processing; release frees the local message, after complete. */
int cotocoa_receive(cotocoa_context *ctx, const char *name,
                    cotocoa_message **out, cotocoa_error *error);
/* The port of the index-th connection to this program, or NULL after the last one.
 * It gets nothing but the steps start, start+every, ... up to stop. The outputs may be NULL. */
const char *cotocoa_incoming(const cotocoa_context *ctx, int index, int *kind, int *buffer_slots,
                             int64_t *start, int64_t *stop, int64_t *every);
/* Every rank calls this before the first receive if only rank 0 is to receive and
 * complete. The others get nothing, and only close. What one program publishes then
 * comes in the order in which it was sent; a frame that is there before an earlier
 * one waits in memory, and counts as done for flush and close of the sender. Not
 * for tasks. */
int cotocoa_receive_alone(cotocoa_context *ctx, cotocoa_error *error);
/* NULL or "*" receives any incoming port. Named receive requires all incoming
 * connections to use that port; it never silently skips queued messages. */
int cotocoa_next_task(cotocoa_context *ctx, const char *operation,
                      cotocoa_message **out, cotocoa_error *error);
int cotocoa_message_view(const cotocoa_message *message,
                         cotocoa_array_view *out, cotocoa_error *error);
int cotocoa_message_metadata(const cotocoa_message *message,
                             cotocoa_metadata *out, cotocoa_error *error);
/* Positions of a frame, or of a value that is asked for, on axis `axis` of the producer's grid, in grid points: one
 * per element along that axis, one per point of a point list, or the single plane
 * a slice was taken at. *count is 0 for an axis that was reduced. values may be
 * NULL to ask for the count. */
int cotocoa_message_positions(const cotocoa_message *message, int axis,
                              int64_t capacity, double *values, int64_t *count,
                              cotocoa_error *error);
/* Name of a column of a rows frame; NULL if there is none. */
const char *cotocoa_message_column(const cotocoa_message *message, int column);
/* The ids of the rows with all 64 bits, and which column they are (column may be NULL);
 * NULL if the frame has none. The view holds them rounded to its type. */
const int64_t *cotocoa_message_ids(const cotocoa_message *message, int *column);
int cotocoa_complete(cotocoa_message *message, cotocoa_error *error);
void cotocoa_message_release(cotocoa_message *message);

/* Local assembly of the arrays that the ranks of one stream connection sent for the
 * same step; their shapes may differ, and the global shape follows from them.
 * push copies a shard and never acknowledges it; the caller still completes the
 * input message.
 * A ready frame is already complete: release it after use, without complete().
 * Source steps must strictly increase. Pending frames and their bytes are bounded.
 * finish reports missing shards; release discards local storage without MPI. */
int cotocoa_assembler_create(int max_pending_steps, uint64_t max_frame_bytes,
                            cotocoa_assembler **out, cotocoa_error *error);
int cotocoa_assembler_push(cotocoa_assembler *assembler, const cotocoa_message *shard,
                          cotocoa_message **frame, cotocoa_error *error);
int cotocoa_assembler_finish(cotocoa_assembler *assembler, cotocoa_error *error);
void cotocoa_assembler_release(cotocoa_assembler *assembler);

#ifdef __cplusplus
}
#endif
#endif
