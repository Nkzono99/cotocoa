/* See inputs.py. */
#include "cotocoa.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { FIRST = 7, LAST = 31 };
static cotocoa_context *ctx;
static cotocoa_error error;

static void require(int condition, const char *text)
{
    if (condition) return;
    cotocoa_error e = {.code = -1};
    snprintf(e.message, sizeof(e.message), "inputs in C: %s", text);
    cotocoa_abort(ctx, &e);
}
static void check(int rc) { if (rc < 0) cotocoa_abort(ctx, &error); }
static double wave(int64_t step, int x, int y, int z) { return (double)step + 100*x + 10*y + z; }
static int later(int a, int b) { return a > b ? a : b; }

static void simulation(void)
{
    static const char *const ports[] = {"now", "early", "slow", "unused"};
    int rank; MPI_Comm_rank(cotocoa_comm(ctx), &rank);
    cotocoa_grid rho = {.dtype = COTOCOA_FLOAT64, .ndim = 1, .shape = {6}, .offset = {2*rank}, .count = {2}, .axes = {"x"}};
    cotocoa_grid small = {.dtype = COTOCOA_FLOAT64, .ndim = 1, .shape = {4}, .count = {4}};
    int low = rank == 2 ? 2 : 0, planes = rank == 1 ? 0 : 4;
    cotocoa_grid part = {.dtype = COTOCOA_FLOAT32, .ndim = 3, .shape = {4, 3, 6}, .offset = {0, 0, low}, .count = {4, 3, planes},
                         .axes = {"x", "y", "z"}, .units = "V/m"};
    check(cotocoa_define_grid(ctx, "rho", &rho, &error));
    for (int i = 0; i < 4; ++i) check(cotocoa_define_input(ctx, ports[i], &small, &error));
    check(cotocoa_define_input(ctx, "wave", &part, &error)); check(cotocoa_define_input(ctx, "cut", &part, &error));
    int64_t offset[3], count[3], from[3] = {1, 0, 1}, points[3] = {3, 3, 1}, none[3] = {0};
    check(cotocoa_input_range(ctx, "cut", offset, count, &error));
    require(!memcmp(offset, from, sizeof(from)) && !memcmp(count, points, sizeof(points)), "the range of an input");
    check(cotocoa_input_range(ctx, "unused", offset, count, &error)); require(!memcmp(count, none, sizeof(none)), "the range of nothing");
    require(cotocoa_input_range(ctx, "other", offset, count, &error) == COTOCOA_INVALID, "the range of an unknown input");
    double values[4][4] = {{0}}; float field[4*3*4], cut[4*3*4];
    int64_t four = 4, two = 2, box[3] = {4, 3, 4};
    for (int step = FIRST; step <= LAST; ++step) {
        cotocoa_send_options o = {.step = step, .has_time = 1, .time = 0.5*step};
        int floor5 = step/5*5, given, asked_for[3] = {step, step, floor5}, asked_at[3] = {step, later(FIRST, step-3), later(FIRST, floor5-7)};
        for (int i = 0; i < 4; ++i) {
            cotocoa_array_view view = cotocoa_view_f64(values[i], 1, &four, COTOCOA_ORDER_F);
            check(cotocoa_input(ctx, ports[i], &o, 0.5, &view, &given, &error));
            require(given == (i < 2 || (i == 2 && (step == FIRST || step%5 == 0))), "whether there is a new value");
            if (i == 3) break;
            require(values[i][0] == asked_for[i] && values[i][1] == 0.5*asked_for[i], "step and time");
            require(values[i][2] == (asked_at[i] > FIRST ? 100*(asked_at[i]-1)+5 : -1) && values[i][3] == later(0, asked_at[i]-12), "what the model had seen");
        }
        cotocoa_array_view view = cotocoa_view_f32(field, 3, box, COTOCOA_ORDER_F);
        check(cotocoa_input(ctx, "wave", &o, 0.5, planes ? &view : NULL, &given, &error));
        require(given == (step == FIRST || step%2 == 0), "whether there is a new wave");
        for (int z = 0; z < planes; ++z) for (int y = 0; y < 3; ++y) for (int x = 0; x < 4; ++x)
            require(field[x+4*(y+3*z)] == (float)wave(step/2*2, x, y, low+z), "wave");
        for (int i = 0; i < 4*3*4; ++i) cut[i] = -1;
        view = cotocoa_view_f32(cut, 3, box, COTOCOA_ORDER_F);
        check(cotocoa_input(ctx, "cut", &o, 0.5, planes ? &view : NULL, &given, &error));
        require(given == (step == FIRST || step%2 == 0), "a new value is one for all ranks");
        for (int z = 0; z < planes; ++z) for (int y = 0; y < 3; ++y) for (int x = 0; x < 4; ++x)
            require(cut[x+4*(y+3*z)] == (float)(given && x && low+z == 1 ? wave(step/2*2, x, y, 1) : -1), "nothing else is written");
        double mine[2] = {100.0*step+2*rank, 100.0*step+2*rank+1};
        o.offset[0] = 2*rank; view = cotocoa_view_f64(mine, 1, &two, COTOCOA_ORDER_F);
        check(cotocoa_publish(ctx, "rho", &view, &o, &error));
    }
}

static void model(void)
{
    double top = -1; int spikes = 0, rank;
    MPI_Comm_rank(cotocoa_comm(ctx), &rank);
    for (cotocoa_message *message;;) {
        int rc = cotocoa_receive(ctx, NULL, &message, &error);
        if (rc == COTOCOA_END) break;
        check(rc);
        cotocoa_metadata m; cotocoa_array_view view;
        check(cotocoa_message_metadata(message, &m, &error)); check(cotocoa_message_view(message, &view, &error));
        if (!strcmp(m.port, "top")) top = *(const double *)view.data;
        else if (!strcmp(m.port, "spike")) ++spikes;
        else if (!strcmp(m.port, "wave")) {
            double all[6][3][4]; int64_t shape[3] = {4, 3, 6};
            require(m.kind == COTOCOA_INPUT && m.ndim == 3 && !memcmp(m.shape, shape, sizeof(shape)) && !strcmp(m.axes[2], "z") && !strcmp(m.units, "V/m"), "what is asked for");
            for (int z = 0; z < 6; ++z) for (int y = 0; y < 3; ++y) for (int x = 0; x < 4; ++x) all[z][y][x] = wave(m.step, x, y, z);
            view = cotocoa_view_f64(all[0][0], 3, shape, COTOCOA_ORDER_F);
            check(cotocoa_reply(message, &view, &error));
        } else if (!strcmp(m.port, "cut")) {
            double all[3][3], at[3][3]; int64_t shape[3] = {3, 3, 1}, grid[3] = {4, 3, 6}, count[3];
            require(m.ndim == 2 && !memcmp(m.shape, shape, sizeof(shape)) && !strcmp(m.axes[1], "y"), "the part that is asked for");
            require(m.grid_ndim == 3 && !memcmp(m.grid_shape, grid, sizeof(grid)) && !strcmp(m.grid_axes[2], "z"), "its grid");
            for (int d = 0; d < 3; ++d) check(cotocoa_message_positions(message, d, 3, at[d], &count[d], &error));
            require(count[0] == 3 && count[1] == 3 && count[2] == 1 && at[2][0] == 1, "its positions");
            for (int y = 0; y < 3; ++y) for (int x = 0; x < 3; ++x) all[y][x] = wave(m.step, (int)at[0][x], (int)at[1][y], 1);
            view = cotocoa_view_f64(all[0], 2, shape, COTOCOA_ORDER_F);
            check(cotocoa_reply(message, &view, &error));
        } else {
            double value[4] = {(double)m.step, m.time, top, spikes}; int64_t four = 4;
            view = cotocoa_view_f64(value, 1, &four, COTOCOA_ORDER_C);
            check(cotocoa_reply(message, &view, &error));
        }
        check(cotocoa_complete(message, &error)); cotocoa_message_release(message);
    }
    if (rank == 0) printf("PASS inputs in C\n");
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
    check(cotocoa_open(argv[1], NULL, &ctx, &error));
    if (!strcmp(argv[1], "sim")) simulation(); else model();
    check(cotocoa_close(ctx, &error)); return 0;
}
