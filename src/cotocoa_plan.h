#ifndef COTOCOA_PLAN_H
#define COTOCOA_PLAN_H
/* A simulation may also be built without MPI. It can still read its settings then; the other files are empty. */
#if !defined(COTOCOA_WITHOUT_MPI) && defined(__has_include)
#if !__has_include(<mpi.h>)
#define COTOCOA_WITHOUT_MPI
#endif
#endif
#include "cotocoa.h"
#include <stddef.h>

#define COTOCOA_MAX_PROGRAMS 64
#define COTOCOA_MAX_CONNECTIONS 256
#define COTOCOA_MAX_POINTS 65536
#define COTOCOA_MAX_COMPARISONS 64
#define COTOCOA_MAX_TERMS (4*COTOCOA_MAX_COMPARISONS)   /* n comparisons, n-1 and/or, one not for each of these */
#define COTOCOA_MAX_QUANTITIES 16
enum { CTCO_PRODUCER = 0, CTCO_CONSUMER = 1 };
enum { CTCO_STREAM = 0, CTCO_TASK = 1, CTCO_INPUT = 2, CTCO_ALL = 0, CTCO_LATEST = 1 };
#define COTOCOA_MAX_AHEAD 4000
enum { CTCO_NONE = 0, CTCO_MIN = 1, CTCO_MAX = 2, CTCO_SUM = 3, CTCO_MEAN = 4 };
enum { CTCO_EQUAL = 1, CTCO_DIFFERENT, CTCO_NOT_ABOVE, CTCO_NOT_BELOW, CTCO_BELOW, CTCO_ABOVE, CTCO_AND, CTCO_OR, CTCO_NOT };

typedef struct {
    char name[64];
    int role;
    int ranks, group_size;  /* 0 in the text: as many as the job was started with */
    int first;              /* world rank of its rank 0; known after the job has started */
} ctco_program;

/* A range on a named axis or column, both ends included. */
typedef struct {
    char name[64];
    double low, high;
    int64_t first, last;    /* the integers between them, without the rounding of a double */
    int64_t stride;
    int fixed;              /* a single plane: the axis disappears from the result */
} ctco_range;

/* What a trigger compares: max(rho, z=[0, 4]) */
typedef struct {
    char port[64];
    int reduce, range_count;
    ctco_range ranges[3];
} ctco_quantity;

typedef struct {
    int op;
    char name[64];
    int subject;            /* a column, known after define_rows, or a quantity */
    double value;           /* what it is compared with */
    int64_t first, last;    /* the integers for which the comparison holds (CTCO_DIFFERENT: does not hold) */
} ctco_term;

/* Comparisons joined by and, or, not: the terms are in the order in which a stack evaluates them. */
typedef struct {
    int comparison_count, term_count, quantity_count;
    ctco_term terms[COTOCOA_MAX_TERMS];
    ctco_quantity quantities[COTOCOA_MAX_QUANTITIES];
} ctco_condition;

/* What a connection extracts from what the program publishes. */
typedef struct {
    int given;              /* any option was set: only publish may serve the connection. 2: one that an input cannot have */
    int64_t every, start, stop, sample;
    int dtype;              /* 0: as published */
    int range_count;
    ctco_range ranges[COTOCOA_MAX_COLUMNS];
    ctco_condition *where, *trigger;        /* NULL: none */
    int reduce, over_count;
    char over[3][64];
    int point_count, point_ndim;
    double (*points)[3];
    int column_count;
    char columns[COTOCOA_MAX_COLUMNS][64];
} ctco_extract;

typedef struct {
    char name[64], source_port[64], target_port[64];
    char axes[3][64], units[64], time_unit[64];     /* empty: not given */
    int producer, consumer, slots, kind, delivery;  /* input: the consumer answers what the producer asks */
    int64_t ahead;
    ctco_extract extract;
} ctco_connection;

typedef struct {
    double timeout;
    int program_count, connection_count;
    ctco_program programs[COTOCOA_MAX_PROGRAMS];
    ctco_connection *connections;
    /* why ctco_plan_parse failed. connection: 1 for the first one, 0 for none; line: empty if it is not about one */
    struct { int connection; const char *reason; char line[160]; } failure;
} ctco_plan;

/* What cotocoa_export_read keeps. */
struct cotocoa_export {
    char *plan;
    int program_count;
    struct { char *command; int ranks; } programs[COTOCOA_MAX_PROGRAMS];    /* those with a command */
};

int ctco_fail(cotocoa_error *error, int code, const char *format, ...);
size_t ctco_itemsize(int dtype);
/* At most 63 letters, digits, _ and -, with a letter or _ first. */
int ctco_is_name(const char *text);
/* The plan is a text of lines `keyword value ...`, written by `cotocoa run` or by a
 * program that takes the connections from its own parameter file:
 *
 *   COTOCOA_PLAN 1
 *   timeout SECONDS                    longest wait; 0: no limit
 *   program NAME [RANKS [GROUP]]       before the connections
 *   connection NAME                    the lines below belong to it
 *   from PROGRAM PORT
 *   to PROGRAM PORT
 *   task | latest | input              default: a stream that delivers everything
 *   ahead N                            input: a value is asked for so many steps before it is used
 *   slots N
 *   axes NAME ... / units TEXT / time_unit TEXT
 *   every N / start STEP / stop STEP
 *   select NAME VALUE                  one plane
 *   select NAME LOW HIGH [STRIDE]      no stride for an input
 *   where CONDITION                    rows only: `vz > 0 and not (x < 10 or x > 50)`
 *   reduce min|max|sum|mean [AXIS ...]
 *   point X [Y [Z]]                    repeated
 *   columns NAME ... / sample N
 *   dtype float64|float32
 *   trigger CONDITION                  `max(rho, z=[0, 4]) > 3 and not min(phi) < -1`
 */
int ctco_plan_parse(const char *text, ctco_plan *plan, cotocoa_error *error);
void ctco_plan_free(ctco_plan *plan);
/* Whether a port with these axes (form COTOCOA_GRID) or columns (COTOCOA_ROWS) can serve the connection, or a quantity
 * of its trigger. Otherwise 0 and the reason. */
int ctco_check_source(const ctco_connection *c, int form, const char (*names)[64], int count, char *reason, size_t size);
int ctco_check_watched(const ctco_quantity *q, int form, const char (*names)[64], int count, char *reason, size_t size);
#endif
