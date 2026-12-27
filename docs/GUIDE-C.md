# Cから使う

[ドキュメント目次](README.md) ｜ ほかの言語：[Fortran](GUIDE-FORTRAN.md)・[Python](GUIDE-PYTHON.md)

Cのプログラムから配列を渡す方法と、受け取る方法を説明します。
[チュートリアル](TUTORIAL.md)を済ませ、[計算中のデータを取り出す](EXPORT.md)に目を通していることを前提にします。

このページの例は、[Fortran](GUIDE-FORTRAN.md)・[Python](GUIDE-PYTHON.md)のガイドと同じ構成です。
送信側と受信側を別の言語で書く場合は、それぞれの言語のページの該当部分を組み合わせてください。

## 例：simulationからanalysisへ電位を渡す

2プロセスで動く `simulation` が、領域をx方向に2分割した電位（1プロセスあたり16×8）を5ステップ計算し、
1プロセスの `analysis` が、全体（32×8）の電位と、最大値を受け取って表示します。

### 設定ファイル（cotocoa.yaml）

```yaml
programs:
  simulation:
    command: ["./build/simulation"]
    ranks: 2
  analysis:
    command: ["./build/analysis"]
    ranks: 1
connections:
  - from: simulation.potential
    to: analysis.potential
  - from: simulation.potential
    to: analysis.peak
    reduce: max
```

各項目の意味は[設定ファイル](CONFIGURATION.md)にあります。

### 送信側（simulation.c）

```c
#include "cotocoa.h"

int main(void)
{
    cotocoa_context *ctx = NULL;
    cotocoa_error error = {0};
    if (cotocoa_open("simulation", NULL, &ctx, &error))
        cotocoa_abort(ctx, &error);

    int rank, ranks;
    MPI_Comm_rank(cotocoa_comm(ctx), &rank);
    MPI_Comm_size(cotocoa_comm(ctx), &ranks);

    cotocoa_grid grid = {
        .dtype = COTOCOA_FLOAT64, .ndim = 2,
        .shape = {16 * ranks, 8},      /* 全体の格子 */
        .offset = {16 * rank, 0},      /* このプロセスの担当分の先頭（0始まり） */
        .count = {16, 8},              /* 担当分の大きさ */
        .axes = {"x", "y"}, .units = "V", .time_unit = "s"};
    if (cotocoa_define_grid(ctx, "potential", &grid, &error))
        cotocoa_abort(ctx, &error);

    double potential[16][8];
    const int64_t shape[2] = {16, 8};
    cotocoa_array_view view =
        cotocoa_view_f64(&potential[0][0], 2, shape, COTOCOA_ORDER_C);

    for (int step = 1; step <= 5; ++step) {
        /* ここで本来の計算を行う。この例では step + 0.1*rank で埋める。 */
        for (int i = 0; i < 16; ++i)
            for (int j = 0; j < 8; ++j)
                potential[i][j] = step + 0.1 * rank;

        int wanted;
        if (cotocoa_wants(ctx, "potential", step, &wanted, &error))
            cotocoa_abort(ctx, &error);
        if (wanted) {
            cotocoa_send_options options = cotocoa_send_defaults();
            options.step = step;
            options.has_time = 1;
            options.time = 0.5 * step;
            options.offset[0] = grid.offset[0];
            if (cotocoa_publish(ctx, "potential", &view, &options, &error))
                cotocoa_abort(ctx, &error);
        }
    }

    if (cotocoa_close(ctx, &error))
        cotocoa_abort(NULL, &error);
    return 0;
}
```

### 受信側（analysis.c）

```c
#include "cotocoa.h"
#include <stdio.h>
#include <string.h>

int main(void)
{
    cotocoa_context *ctx = NULL;
    cotocoa_error error = {0};
    if (cotocoa_open("analysis", NULL, &ctx, &error))
        cotocoa_abort(ctx, &error);

    for (;;) {
        cotocoa_message *message = NULL;
        int rc = cotocoa_receive(ctx, NULL, &message, &error);
        if (rc == COTOCOA_END) break;
        if (rc != COTOCOA_OK) cotocoa_abort(ctx, &error);

        cotocoa_metadata meta;
        cotocoa_array_view view;
        if (cotocoa_message_metadata(message, &meta, &error) ||
            cotocoa_message_view(message, &view, &error))
            cotocoa_abort(ctx, &error);

        if (strcmp(meta.port, "potential") == 0) {
            double sum = 0.0;
            for (int64_t i = 0; i < view.shape[0]; ++i)
                for (int64_t j = 0; j < view.shape[1]; ++j) {
                    const char *element = (const char *)view.data
                                        + i * view.strides[0] + j * view.strides[1];
                    sum += *(const double *)element;
                }
            printf("step=%lld shape=%lldx%lld mean=%.3f\n",
                   (long long)meta.step, (long long)view.shape[0], (long long)view.shape[1],
                   sum / (double)(view.shape[0] * view.shape[1]));
        } else if (strcmp(meta.port, "peak") == 0) {
            printf("step=%lld peak=%.3f\n",
                   (long long)meta.step, *(const double *)view.data);
        }

        if (cotocoa_complete(message, &error))
            cotocoa_abort(ctx, &error);
        cotocoa_message_release(message);
    }

    if (cotocoa_close(ctx, &error))
        cotocoa_abort(NULL, &error);
    return 0;
}
```

### 実行する

次のようにファイルを置き、[ビルド](#ビルドする)してから実行します。

```text
my_coupling/
  CMakeLists.txt
  simulation.c
  analysis.c
  cotocoa.yaml
  build/            <- ビルドすると、ここに simulation と analysis ができる
```

必要なMPIプロセスは 2 + 1 = 3 です。`my_coupling/` で次を実行します。
`cotocoa` コマンドの場所は、[インストール](INSTALL.md#cotocoaコマンドとpythonを使えるようにする)を参照してください。

```sh
cotocoa run cotocoa.yaml --launcher mpiexec
```

Slurmでは、3プロセス以上を確保したジョブの中で `--launcher slurm` を指定します。
詳しくは[起動と実行状態の確認](RUNNING.md)を参照してください。

```text
step=1 shape=32x8 mean=1.050
step=1 peak=1.100
step=2 shape=32x8 mean=2.050
step=2 peak=2.100
...
step=5 peak=5.100
```

## 基本の書き方

`cotocoa.h` をインクルードします。このヘッダーは `mpi.h` を読み込みます。

ほとんどの関数は、戻り値で成否を返し、最後の引数 `cotocoa_error *` にエラーの説明を書き込みます。
戻り値は成功なら0（`COTOCOA_OK`）なので、例のように
`if (関数(...)) cotocoa_abort(ctx, &error);` と書けば、エラーのときにメッセージを表示してジョブ全体を中断できます。

Contextは `cotocoa_open` で開き、`cotocoa_close` で閉じます。
第1引数は、設定ファイルの `programs` に書いた自分の名前です。
第2引数には、通常は `NULL` を渡します。[プログラムが設定を持つ](RUNNING.md#プログラムが設定を持つ)ときだけ、設定のテキストを渡します。

## 渡す：define・wants・publish

### 登録する

`cotocoa_grid` に格子と担当分を書き、`cotocoa_define_grid` に渡します。

| メンバー | 必須 | 意味 |
| --- | --- | --- |
| `dtype` | 必須 | `COTOCOA_FLOAT64`・`COTOCOA_FLOAT32`・`COTOCOA_INT32` |
| `ndim` | 必須 | 次元数。1〜3 |
| `shape[3]` | 必須 | 全体の格子の大きさ |
| `offset[3]`・`count[3]` | 必須 | このプロセスの担当分の先頭（0始まり）と大きさ。袖領域は含めない |
| `axes[3][64]` | 省略可 | 軸の名前。空なら `x`・`y`・`z` |
| `units[64]`・`time_unit[64]` | 省略可 | 値の単位と時刻の単位 |

書かなかったメンバーが0や空文字列になるように、例のような初期化子か、`= {0}` で用意してください。

### viewを作る

Cでは、配列を **view**（`cotocoa_array_view`）という構造体にまとめて渡します。
viewは、配列の先頭アドレス、型、次元数、形、メモリ上の並び方を記録したものです。

```c
double potential[16][8];
const int64_t shape[2] = {16, 8};
cotocoa_array_view view =
    cotocoa_view_f64(&potential[0][0], 2, shape, COTOCOA_ORDER_C);
```

| 要素の型 | Cの型 | viewを作る関数 |
| --- | --- | --- |
| `float64` | `double` | `cotocoa_view_f64` |
| `float32` | `float` | `cotocoa_view_f32` |
| `int32` | `int32_t` | `cotocoa_view_i32` |

引数は `(先頭アドレス, 次元数, 形, 並び方)` です。

- 形には、渡す配列の大きさを、次元数と同じ個数だけ、第1軸から順に書きます。袖領域ごと渡すなら、袖も含めた大きさです。
- 並び方には、通常のCの配列（最後の添字が最も速く変わる）なら `COTOCOA_ORDER_C` を指定します。
  Fortranと同じ並び（最初の添字が最も速く変わる）の配列なら `COTOCOA_ORDER_F` を指定します。

`malloc` で確保した1次元の領域を `a[i*8 + j]` のように使っている場合も、
形を `{16, 8}`、並び方を `COTOCOA_ORDER_C` とすれば同じ配列として渡せます。

viewは配列の場所を記録しているだけなので、配列の内容を書き換えても作り直す必要はありません。

一部を飛ばした配列、構造体の1つのメンバー、逆順の配列を渡したい場合は、`cotocoa_array_view` の `strides` を直接設定します。
`strides[d]` は、第d軸の添字を1つ進めたときに動くアドレスの**バイト数**です。
逆順にたどる軸では負の値にし、`data` は添字がすべて0の要素を指すようにします。

### 渡す

`cotocoa_send_options` は、必ず `cotocoa_send_defaults()` で初期化してから必要な項目を設定します。

| メンバー | 既定値 | `cotocoa_publish` での意味 |
| --- | --- | --- |
| `step` | 0 | ステップ番号。設定の `every` などは、この番号で決まる |
| `has_time`・`time` | 0（時刻なし） | 時刻を付けるときは、`has_time = 1` と `time` の両方を設定する |
| `offset[3]` | すべて0 | **渡す配列の先頭の要素**が、全体の格子のどの点か（0始まり） |
| `global_shape[3]` | すべて0（指定なし） | 使わない |

`cotocoa_publish` は、設定で選ばれた部分をコピーしてから戻ります。戻った後は、配列を書き換えたり解放したりできます。

`cotocoa_needed`（必要な範囲だけを計算する）と、粒子を渡す
`cotocoa_define_rows`・`cotocoa_rows_begin`・`cotocoa_rows_scan`・`cotocoa_publish_rows` は、
[計算中のデータを取り出す](EXPORT.md)で説明しています。

## 送る：send

登録をせずに、各プロセスの配列をそのまま送ります。
受信側には、プロセスごとに別々のメッセージとして届きます（[届き方](CONCEPTS.md#sendで送った配列の届き方)）。

```c
cotocoa_send_options options = cotocoa_send_defaults();
options.step = step;
options.offset[0] = 16 * rank;
if (cotocoa_send(ctx, "samples", &view, &options, &error))
    cotocoa_abort(ctx, &error);
```

ポート名には、`define` していない名前を使います。型と形は、呼ぶたびに変わって構いません。要素が0個の配列は送れません。

`offset` は、全体領域の中での開始位置です。
`global_shape` は全体領域の大きさで、受信側へ伝える情報です。書くと、配列がはみ出していないか確かめられます。

`cotocoa_send` も、配列をコピーしてから戻ります。
送信バッファがいっぱいのときは、受信側の完了通知を待ちます（[しくみ](CONCEPTS.md#1回の受け渡しで起きること)）。

渡したものがすべて受信側で処理されるまで待ちたいときは、`cotocoa_flush(ctx, &error)` を呼びます。
`cotocoa_close` も、同じように待ってから終了します。
`publish` を使うときの注意は、[渡したものが処理されるまで待つ](DELIVERY.md#渡したものが処理されるまで待つ)にあります。

## 受信する

```c
cotocoa_message *message = NULL;
int rc = cotocoa_receive(ctx, NULL, &message, &error);
if (rc == COTOCOA_END) break;                     /* 終端 */
if (rc != COTOCOA_OK) cotocoa_abort(ctx, &error); /* エラー */
```

`cotocoa_receive` は、メッセージが届くか、終端になるまで待ちます。
戻り値が `COTOCOA_END` なら、すべての送信側が終了していて、もう届くものはありません。

第2引数は自分の受信ポート名です。入力ポートが複数ある場合は `NULL` を渡します
（[複数の配列を受け取る](CONNECTIONS.md)）。

### 配列を読む

```c
cotocoa_array_view view;
cotocoa_message_view(message, &view, &error);
```

受信した配列もviewとして得られます。
要素 (i, j, k) のアドレスは `view.data + i*strides[0] + j*strides[1] + k*strides[2]`（バイト単位）です。

受信した配列は、**Cの多次元配列と同じ並びとは限りません**。
`(const double (*)[8])view.data` のようにキャストして読むと、値の位置がずれます。
例のように、必ず `strides` を使ってアドレスを計算してください。

`view.data` が指す領域は、`cotocoa_message_release` を呼ぶまで有効です。
後で使う値は、自分の配列へコピーしておきます。

### 付随情報を読む

```c
cotocoa_metadata meta;
cotocoa_message_metadata(message, &meta, &error);
```

| メンバー | 内容 |
| --- | --- |
| `step` | ステップ番号 |
| `has_time`・`time` | 時刻が付いているか、その値 |
| `port`・`source`・`source_port` | 受信ポート名、送信側のプログラム名とポート名 |
| `reduce` | 設定の `reduce` のまとめ方（`max` など）。無ければ空文字列 |
| `ndim`・`shape[3]`・`axes[3]` | 届いた配列の次元数、形、各軸の名前 |
| `grid_ndim`・`grid_shape[3]`・`grid_axes[3]` | `publish` で届いた配列が取り出された、登録した格子 |
| `source_rank`・`offset[3]` | `send` で届いた配列の、送信元のプロセス番号と開始位置（0始まり） |

すべての項目は[リファレンス](REFERENCE.md#メッセージに付く情報)にあります。

`publish` で届いた配列が、格子のどの点の値かは、`cotocoa_message_positions` で調べます。
[値を求めるメッセージ](INPUTS.md)では、求められている点の番号になります。

```c
double x[64];
int64_t count;
/* 登録した格子の第1軸（0）の、取り出した点の番号。count に点の数が入る */
if (cotocoa_message_positions(message, 0, 64, x, &count, &error))
    cotocoa_abort(ctx, &error);
```

`values` に `NULL` を渡すと、点の数だけを調べられます。まとめた軸では0になります。

行の表では、`meta.column_count` が列の数、`cotocoa_message_column(message, 番号)` が列の名前です。
識別列の値は `cotocoa_message_ids(message, &column)` で得ます。

### 完了を通知し、解放する

```c
if (cotocoa_complete(message, &error))
    cotocoa_abort(ctx, &error);
cotocoa_message_release(message);
```

処理が終わったら、**2つ**の関数をこの順で呼びます。

| 関数 | すること |
| --- | --- |
| `cotocoa_complete` | 処理の完了を送信側へ知らせる。これを呼ぶまで、送信側の送信バッファは空かない |
| `cotocoa_message_release` | メッセージが使っていたメモリを解放する |

次の `cotocoa_receive` は、この2つを呼んだ後に呼んでください。
`cotocoa_complete` を呼ばずに `cotocoa_message_release` を呼ぶと、エラーとしてジョブが中断されます。

## 既存のMPIプログラムへ組み込む

すでにMPIで並列化されているプログラムに組み込むときは、次の4点を変更します。

1. **Contextを開く。**
   `MPI_Init` の直後で `cotocoa_open` を呼びます。
   `MPI_Init` を呼ばずに `cotocoa_open` だけでも構いません。その場合は `cotocoa_open` がMPIを初期化します。
2. **`MPI_COMM_WORLD` を `cotocoa_comm(ctx)` に置き換える。**
   `MPI_COMM_WORLD` には相手のプログラムも含まれるため、そのまま使うと通信が止まります
   （[理由](CONCEPTS.md#自分の計算には-ctxcomm-を使う)）。
3. **受け渡しを追加する。**
   送信側なら、初期化の後に `cotocoa_define_grid` を、時間ステップのループの中に `cotocoa_wants` と `cotocoa_publish` を追加します。
   受信側なら受信ループを追加します。
4. **Contextを閉じる。**
   最後に `cotocoa_close` を呼びます。
   自分で `MPI_Init` を呼んでいる場合は、その後でこれまでどおり `MPI_Finalize` を呼びます。
   `cotocoa_open` がMPIを初期化した場合は、`cotocoa_close` が `MPI_Finalize` まで行います。

`cotocoa_open` は、相手のプログラムと一緒に起動されたときだけ使えます。単独で起動すると、`cotocoa_open` がエラーになります。
同じプログラムを連携なしでも実行したい場合は、連携するときだけ `cotocoa_open` を呼び、
使うコミュニケータ（`cotocoa_comm(ctx)` か `MPI_COMM_WORLD`）を変数に入れておきます。
考え方は[Fortranの例](GUIDE-FORTRAN.md#連携しない実行も残す)と同じです。

## 戻り値とエラー

| 戻り値 | 値 | 意味 |
| --- | --- | --- |
| `COTOCOA_OK` | 0 | 成功 |
| `COTOCOA_END` | 1 | 受信の終端（エラーではない） |
| `COTOCOA_INVALID` | −1 | 引数や設定が正しくない |
| `COTOCOA_STATE` | −2 | 呼び出す順序や状態が正しくない |
| `COTOCOA_MEMORY` | −3 | メモリを確保できない |

エラーの説明は `error.message` に入ります。
`cotocoa_abort(ctx, &error)` は、その説明を標準エラー出力へ表示し、ジョブ全体を中断します。

続行できないエラー（ほかのプログラムと設定が合わない、完了通知を待つ時間の制限を超えた、など）では、
ライブラリが直接ジョブを中断します。

## 関数一覧

| 関数 | 用途 |
| --- | --- |
| `cotocoa_open`・`cotocoa_close` | Contextを開く・閉じる |
| `cotocoa_comm`・`cotocoa_comm_f` | 自分のプログラム（Taskの受信側では自分のグループ）のコミュニケータ。後者はFortranへ渡す整数 |
| `cotocoa_waited` | このContextの呼び出しの中で、相手を待った時間の合計（秒） |
| `cotocoa_abort` | エラーを表示してジョブ全体を中断する |
| `cotocoa_define_grid` | 格子の量を登録する |
| `cotocoa_wants` | このステップにその量が要るか |
| `cotocoa_needed` | `cotocoa_publish` が読む範囲。要る点が無ければ `count` が0 |
| `cotocoa_publish` | 登録した量を渡す |
| `cotocoa_define_rows` | [行の表](EXPORT.md#粒子のような行の表)を登録する。`id_column` は識別列の番号（0始まり）で、無ければ−1 |
| `cotocoa_rows_begin`・`cotocoa_rows_scan`・`cotocoa_publish_rows` | 列の場所を伝える・行を選ぶ・選んだ行を渡す |
| `cotocoa_rows_needs` | このステップでその列を読む接続があるか。求めるのに[時間がかかる列](EXPORT-TABLE.md#計算に時間がかかる列)のため |
| `cotocoa_view_f64`・`cotocoa_view_f32`・`cotocoa_view_i32` | 配列のviewを作る |
| `cotocoa_send_defaults` | 渡すときのオプションを既定値で初期化する |
| `cotocoa_send` | 各プロセスの配列を送る |
| `cotocoa_borrow` | [コピーせずに送る](BORROW.md) |
| `cotocoa_flush` | 渡したものがすべて完了するまで待つ |
| `cotocoa_define_input`・`cotocoa_input` | [受け手からもらう値](INPUTS.md)を登録する・受け取る |
| `cotocoa_input_range` | 値が来る[範囲](INPUTS.md#値が来る範囲を調べるinput_range)。与えるプログラムが無ければ `count` が0 |
| `cotocoa_reply` | 種類が `COTOCOA_INPUT` のメッセージに、[求められた値](INPUTS.md)を答える |
| `cotocoa_message_question`・`cotocoa_answer` | `cotocoa_receive_alone` の後に、ほかのプロセスから答える |
| `cotocoa_receive` | メッセージを受け取る |
| `cotocoa_receive_alone` | 最初の `cotocoa_receive` より前に全プロセスが呼ぶ。プロセス0だけが受け取り、ほかのプロセスには何も届かない |
| `cotocoa_incoming` | このプログラムへの接続のポート名と、`kind`（`COTOCOA_STREAM` など）、`buffer_slots`、届くステップを、0番から順に得る。最後の次は `NULL` |
| `cotocoa_message_view`・`cotocoa_message_metadata` | 受信した配列と付随情報を得る |
| `cotocoa_message_positions` | 届いた配列が、格子のどの点の値か |
| `cotocoa_message_column`・`cotocoa_message_ids` | 行の表の列の名前・識別列の値 |
| `cotocoa_complete`・`cotocoa_message_release` | 完了を通知する・メッセージを解放する |
| `cotocoa_submit`・`cotocoa_submit_borrow` | [Task](TASKS.md)を依頼する・コピーせずに依頼する |
| `cotocoa_next_task` | Taskを受け取る |
| `cotocoa_ticket_test`・`cotocoa_ticket_wait` | 完了したか調べる・完了を待つ |
| `cotocoa_ticket_retain`・`cotocoa_ticket_release` | 控えの持ち主を1つ増やす・控えを手放す |
| `cotocoa_assembler_create`・`cotocoa_assembler_push`・`cotocoa_assembler_finish`・`cotocoa_assembler_release` | [分割された配列をまとめる](ASSEMBLY.md) |
| `cotocoa_export_read`・`cotocoa_export_launch`・`cotocoa_export_plan`・`cotocoa_export_ranks`・`cotocoa_export_release`・`cotocoa_export_stop` | [入力ファイルの `[export]`](EXPORT-TABLE.md)を読み、受け手を起動する |
| `cotocoa_launch_rank`・`cotocoa_launch_size`・`cotocoa_launch` | [相手のプログラムを自分で起動する](RUNNING.md#1つの実行ファイルから起動する) |

宣言は[cotocoa.h](../include/cotocoa.h)にあります。

## ビルドする

[インストール](INSTALL.md#自分のプロジェクトから使う)したCoToCoAを使う `CMakeLists.txt` の例です。

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_coupling LANGUAGES C)
find_package(cotocoa 0.4 REQUIRED)

add_executable(simulation simulation.c)
target_link_libraries(simulation PRIVATE cotocoa::cotocoa)

add_executable(analysis analysis.c)
target_link_libraries(analysis PRIVATE cotocoa::cotocoa)
```

```sh
cmake -S . -B build \
  -DCMAKE_C_COMPILER=mpicc \
  -DCMAKE_PREFIX_PATH="$HOME/.local/cotocoa"
cmake --build build
```

CMakeを使わない場合（Makefileなど）のオプションは、[インストール](INSTALL.md#cやfortranのプログラムをビルドできるようにする)にあります。

## 次に読むもの

- 断面、範囲、粒子などを取り出す → [計算中のデータを取り出す](EXPORT.md)
- 複数の相手とつなぐ → [複数の配列・複数の相手とつなぐ](CONNECTIONS.md)
- 独立した計算をワーカーへ割り振る → [計算をワーカーへ依頼する](TASKS.md)
- 止まった・エラーが出た → [困ったとき](TROUBLESHOOTING.md)
