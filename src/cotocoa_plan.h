#ifndef COTOCOA_PLAN_H
#define COTOCOA_PLAN_H
#include "cotocoa.h"
#include <stddef.h>

#define COTOCOA_MAX_PROGRAMS 64
#define COTOCOA_MAX_CONNECTIONS 256
#define COTOCOA_MAX_POINTS 65536
enum { CTCO_PRODUCER = 0, CTCO_CONSUMER = 1 };
enum { CTCO_STREAM = 0, CTCO_TASK = 1, CTCO_ALL = 0, CTCO_LATEST = 1 };
enum { CTCO_NONE = 0, CTCO_MIN = 1, CTCO_MAX = 2, CTCO_SUM = 3, CTCO_MEAN = 4 };
enum { CTCO_ABOVE = 1, CTCO_BELOW = 2 };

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

/* What a connection extracts from what the program publishes. */
typedef struct {
    int given;              /* any option was set: only publish may serve the connection */
    int64_t every, start, stop, sample;
    int dtype;              /* 0: as published */
    int range_count;
    ctco_range ranges[COTOCOA_MAX_COLUMNS];
    int reduce, over_count;
    char over[3][64];
    int point_count, point_ndim;
    double (*points)[3];
    int column_count;
    char columns[COTOCOA_MAX_COLUMNS][64];
    int trigger, trigger_reduce, trigger_range_count;
    double threshold;
    char trigger_port[64];
    ctco_range trigger_ranges[3];
} ctco_extract;

typedef struct {
    char name[64], source_port[64], target_port[64];
    char axes[3][64], units[64], time_unit[64];     /* empty: not given */
    int producer, consumer, slots, kind, delivery;
    ctco_extract extract;
} ctco_connection;

typedef struct {
    double timeout;
    int program_count, connection_count;
    ctco_program programs[COTOCOA_MAX_PROGRAMS];
    ctco_connection *connections;
} ctco_plan;

size_t ctco_itemsize(int dtype);
/* The plan is a text of lines `keyword value ...`, written by `cotocoa run` or by a
 * program that takes the connections from its own parameter file:
 *
 *   COTOCOA_PLAN 1
 *   timeout SECONDS                    longest wait; 0: no limit
 *   program NAME [RANKS [GROUP]]       before the connections
 *   connection NAME                    the lines below belong to it
 *   from PROGRAM PORT
 *   to PROGRAM PORT
 *   task | latest                      default: a stream that delivers everything
 *   slots N
 *   axes NAME ... / units TEXT / time_unit TEXT
 *   every N / start STEP / stop STEP
 *   select NAME VALUE                  one plane
 *   select NAME LOW HIGH [STRIDE]
 *   reduce min|max|sum|mean [AXIS ...]
 *   point X [Y [Z]]                    repeated
 *   columns NAME ... / sample N
 *   dtype float64|float32
 *   trigger PORT min|max|sum|mean above|below VALUE
 *   trigger_select NAME ...            as select
 */
int ctco_plan_parse(const char *text, ctco_plan *plan, cotocoa_error *error);
void ctco_plan_free(ctco_plan *plan);
#endif
