#ifndef COTOCOA_EXPORT_INTERNAL_H
#define COTOCOA_EXPORT_INTERNAL_H
/* What the files of the data export share: cotocoa_define.c, cotocoa_export.c, cotocoa_publish.c and cotocoa_rows.c on
 * the side of the producer, cotocoa_frames.c on that of the consumer. */
#include "cotocoa_internal.h"
#ifndef COTOCOA_WITHOUT_MPI
#include <math.h>
#include <string.h>

#define BLOCK 512       /* rows, or elements of a line, examined at a time */

/* Numbers looked at as the words they are made of. */
#if defined(__GNUC__)
#define ANY_TYPE __attribute__((may_alias))
#else
#define ANY_TYPE
#endif
typedef int64_t ANY_TYPE bits_in_place;

/* The selected points that this rank owns: first <= k < first+count. */
typedef struct { int64_t first[3], count[3]; } share;
/* One grid point's contribution to an interpolated point. */
typedef struct { int64_t node[3], point; double weight; } term;

typedef struct {
    char *values;       /* columns one after the other, each with room for `capacity` rows, in the wire type */
    size_t used, capacity;
} lane;

typedef struct {
    char name[64];
    int form, used;
    cotocoa_grid grid;
    int column_count, id_column;
    char columns[COTOCOA_MAX_COLUMNS][64], time_unit[64];
    /* the rows of the current step */
    cotocoa_column now[COTOCOA_MAX_COLUMNS];
    cotocoa_row_filter filters[COTOCOA_MAX_COLUMNS];
    int filter_count, lane_count, open;     /* open: rows_begin was called for the step */
    int64_t step;
} port;

/* A quantity that a trigger compares. */
typedef struct {
    int port, evaluated;        /* port: -1 until defined; evaluated: this rank's part of the current step */
    ctco_selection chosen; share mine; double points;
    double local[2], global[2];
} watch;

typedef struct {
    int connection, port;                   /* port: -1 until defined */
    /* what this rank contributes */
    int dtype, wire, combine;               /* combine: shares overlap in the result */
    int contributes;
    ctco_selection chosen;
    share mine;
    int reduced[3];
    int64_t part_offset[3], part_shape[3];  /* place in the result */
    int64_t part_elements;
    term *terms; int64_t term_count;
    int64_t needed_low[3], needed_high[3];  /* box of grid points; empty if high < low */
    /* rows */
    int column_count, columns[COTOCOA_MAX_COLUMNS], id_output;      /* id_output: which of them is the id, or -1 */
    int range_column[COTOCOA_MAX_COLUMNS];
    lane *lanes; int lane_count;
    /* result */
    int out_ndim; int64_t out_shape[3], out_elements;
    int64_t *definition; int definition_words; MPI_Request definition_request;  /* rank 0 */
    /* the current step */
    int64_t step; int have_step, active, packed, slot;
    cotocoa_send_options options;
    int64_t row_elements;
    /* room for the next frame of a `latest` connection */
    int deciding, decision, spare; int64_t decision_step; MPI_Request decision_request;
    /* trigger */
    watch *watches; int watch_count, undecided; MPI_Request trigger_requests[COTOCOA_MAX_QUANTITIES];
} export;

struct ctco_exports {
    port *ports; int port_count;
    export *list; int count;
    int checked, undecided;
};

static inline ctco_connection *connection_of(cotocoa_context *ctx,const export *e)
{ return &ctx->plan.connections[e->connection]; }
static inline int watches_port(const export *e,int number)
{ for(int k=0;k<e->watch_count;++k) if(e->watches[k].port==number) return 1; return 0; }

/* Negative for a NaN, by its bits: a compiler may take v!=v for false. Loops over this become vector instructions,
 * with some compilers only if the element is read as an integer in place. */
#if defined(__GNUC__)
static inline int64_t nan_sign(const double *v) { return INT64_C(0x7ff0000000000000)-(*(const bits_in_place *)v&INT64_MAX); }
#else
static inline int64_t nan_sign(const double *v) { int64_t b; memcpy(&b,v,8); return INT64_C(0x7ff0000000000000)-(b&INT64_MAX); }
#endif
static inline int is_nan(double v) { return nan_sign(&v)<0; }
static inline double neutral(int op) { return op==CTCO_SUM ? 0 : (op==CTCO_MIN ? INFINITY : -INFINITY); }
static inline int combined(int op) { return op==CTCO_MEAN ? CTCO_SUM : op; }

/* The definition a consumer needs to put frames together, as 64-bit words. */
enum { D_FORM, D_DTYPE, D_WIRE, D_COMBINE, D_REDUCE, D_NDIM, D_SHAPE, D_AXES=D_SHAPE+3, D_UNITS=D_AXES+24, D_TIME_UNIT=D_UNITS+8,
       D_GRID_NDIM=D_TIME_UNIT+8, D_GRID_SHAPE, D_GRID_AXES=D_GRID_SHAPE+3, D_LOW=D_GRID_AXES+24, D_STRIDE=D_LOW+3, D_COUNT=D_STRIDE+3,
       D_REDUCED=D_COUNT+3, D_REDUCED_POINTS=D_REDUCED+3, D_POINTS, D_COLUMN_COUNT, D_ID, D_PARTS, D_HEAD };
enum { PART_WORDS=9 };  /* rank, offset, shape, process and file of the shared slots (-1: it sends messages) */

/* Rows travel by column. Values of the wire type per row: an id takes 64 bits, and keeps
 * all of them. column_at: the first byte of a column among those of a number of rows. */
static inline size_t row_width(int64_t columns,int64_t id,int wire) { return (size_t)columns+(id>=0 && wire==COTOCOA_FLOAT32); }
static inline size_t column_at(int64_t j,int64_t id,int wire,size_t rows) { return row_width(j,id<j ? id : -1,wire)*rows*ctco_itemsize(wire); }
static inline size_t column_size(int64_t j,int64_t id,int wire) { return j==id ? 8 : ctco_itemsize(wire); }

/* These are no part of the library's interface, and calls of them cost no more than those of a static function. */
#if defined(__GNUC__)
#pragma GCC visibility push(hidden)
#endif
/* cotocoa_define.c */
struct ctco_exports *ctco_exports_of(cotocoa_context *ctx);
int ctco_find_port(const struct ctco_exports *x, const char *name);     /* -1: there is none */
int ctco_check_ports(cotocoa_context *ctx, struct ctco_exports *x, cotocoa_error *error);

/* cotocoa_export.c: the steps of a frame, in this order */
int ctco_ready(cotocoa_context *ctx, const char *name, int *number, cotocoa_error *error);     /* the number of a port */
int ctco_activate(cotocoa_context *ctx, export *e, int64_t step);
ctco_slot *ctco_frame_slot(cotocoa_context *ctx, export *e);
void ctco_frame_done(cotocoa_context *ctx, export *e, const cotocoa_send_options *o);
void ctco_start_trigger(cotocoa_context *ctx, export *e);       /* once all that it needs is there */

/* cotocoa_publish.c */
void ctco_fold_line(double *to, int into, int op, const char *from, int dtype, int64_t stride, int64_t n);
#if defined(__GNUC__)
#pragma GCC visibility pop
#endif
#endif
#endif
