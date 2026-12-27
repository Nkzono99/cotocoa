# リファレンス

[ドキュメント目次](README.md)

調べものをするためのページです。使い方の説明は、次のページにあります。

- 計算中のデータを取り出す → [Data Export](EXPORT.md)
- 考え方と用語 → [しくみと用語](CONCEPTS.md)
- 言語ごとの書き方と引数 → [Fortran](GUIDE-FORTRAN.md)・[C](GUIDE-C.md)・[Python](GUIDE-PYTHON.md)
- 設定ファイルの項目と上限 → [設定ファイル](CONFIGURATION.md)
- コマンド → [起動と実行状態の確認](RUNNING.md)

## 3言語のAPI対応表

Fortranは `use cotocoa`、Cは `cotocoa.h`、Pythonは `import cotocoa` で使えます。
Fortranの型名と手続き名は `ctca_` で始まりますが、従来APIの `ctca` モジュールとは別の、`cotocoa` モジュールのものです。

### Context

| 操作 | Fortran | C | Python |
| --- | --- | --- | --- |
| Contextの型 | `type(ctca_context)` | `cotocoa_context *` | `Context` |
| 開く | `ctx%open(name)` | `cotocoa_open(name, NULL, ...)` | `with Context(name) as ctx:` |
| [設定を渡して](RUNNING.md#プログラムが設定を持つ)開く | `ctx%open(name, plan=...)` | `cotocoa_open(name, plan, ...)` | `Context(name, config=...)` |
| 閉じる | `ctx%close()` | `cotocoa_close` | `with` を抜ける、または `ctx.close()` |
| コミュニケータ | `ctx%comm()` | `cotocoa_comm`・`cotocoa_comm_f` | `ctx.comm` |
| 相手を待った時間の合計（秒） | `ctx%waited()` | `cotocoa_waited` | `ctx.waited()` |
| エラーで中断する | `status` を省略する | `cotocoa_abort` | 例外を送出する |

### 渡す

| 操作 | Fortran | C | Python |
| --- | --- | --- | --- |
| 格子を登録する | `ctx%define` | `cotocoa_define_grid` | `ctx.define` |
| 行の表を登録する | `ctx%define_rows` | `cotocoa_define_rows` | `ctx.define_rows` |
| このステップに要るか | `ctx%wants` | `cotocoa_wants` | `ctx.wants` |
| 要る範囲 | `ctx%needed` | `cotocoa_needed` | `ctx.needed` |
| 格子を渡す | `ctx%publish` | `cotocoa_publish` | `ctx.publish` |
| その列が要るか | `ctx%rows_needs` | `cotocoa_rows_needs` | — |
| 行の表を渡す | `ctx%rows_begin`・`rows_scan`・`publish_rows` | `cotocoa_rows_begin`・`cotocoa_rows_scan`・`cotocoa_publish_rows` | `ctx.publish_rows` |
| 列を表す | `ctca_column_of(array [, scale])` | `cotocoa_column` | 1次元のNumPy配列 |
| 行を選ぶ条件 | `ctca_row_filter(column, low, high)` | `cotocoa_row_filter` | （渡す前に自分で選ぶ） |
| 各プロセスの配列を送る | `ctx%send` | `cotocoa_send` | `ctx.send` |
| [コピーせずに送る](BORROW.md) | `ctx%borrow` | `cotocoa_borrow` | `ctx.borrow` |
| [Task](TASKS.md)を依頼する | `ctx%submit` | `cotocoa_submit` | `ctx.submit` |
| コピーせずに依頼する | `ctx%submit_borrow` | `cotocoa_submit_borrow` | `ctx.submit(..., borrow=True)` |
| [受け手から値をもらう](INPUTS.md)準備 | `ctx%define_input` | `cotocoa_define_input` | `ctx.define_input` |
| 値が来る範囲 | `ctx%input_range` | `cotocoa_input_range` | `ctx.input_range` |
| 値をもらう | `ctx%input` | `cotocoa_input` | `ctx.input` |
| 渡したものの完了を待つ | `ctx%flush()` | `cotocoa_flush` | `ctx.flush()` |
| 配列の表し方 | 配列をそのまま渡す | `cotocoa_view_f64`・`cotocoa_view_f32`・`cotocoa_view_i32` | NumPy配列をそのまま渡す |
| 省略できる引数 | `time=`・`offset=` など | `cotocoa_send_defaults` で作る `cotocoa_send_options` | `time=`・`offset=` など |

### 受け取る

| 操作 | Fortran | C | Python |
| --- | --- | --- | --- |
| メッセージの型 | `type(ctca_message)` | `cotocoa_message *` | `Message` |
| 受け取る | `ctx%receive` | `cotocoa_receive` | `ctx.receive` |
| 全ポートから受け取る | `ctx%receive('*', ...)` | `cotocoa_receive(ctx, NULL, ...)` | `ctx.receive()` |
| プロセス0だけで受け取る | — | `cotocoa_receive_alone` | [`App`](APP.md) |
| [求められた値](INPUTS.md)を答える | `message%reply` | `cotocoa_reply` | `message.reply`、[`App`](APP.md)では `provide` |
| 届くポートの名前 | — | `cotocoa_incoming` | `ctx.ports()` |
| Taskを受け取る | `ctx%next_task` | `cotocoa_next_task` | `ctx.tasks` |
| 配列を取り出す | `message%copy_to` | `cotocoa_message_view` | `message.array` |
| 付随情報を取り出す | `message%step()` など | `cotocoa_message_metadata` | `message.step` など |
| 取り出した点の番号 | `message%positions(axis)` | `cotocoa_message_positions` | `message.coordinates` |
| 列の名前 | `message%columns()` | `cotocoa_message_column` | `message.columns` |
| 識別列（64ビット整数） | `message%ids()` | `cotocoa_message_ids` | `message.column(name)` |
| 完了を通知する | `message%complete()` | `cotocoa_complete` | `with message:`、または `message.complete()` |
| メモリを解放する | 自動。Frameは `frame%release()` | `cotocoa_message_release` | 自動 |

### TicketとAssembler

| 操作 | Fortran | C | Python |
| --- | --- | --- | --- |
| Ticketの型 | `type(ctca_ticket)` | `cotocoa_ticket *` | `Ticket` |
| 完了したか調べる | `ticket%test()` | `cotocoa_ticket_test` | `ticket.test()` |
| 完了を待つ | `ticket%wait()` | `cotocoa_ticket_wait` | `ticket.wait()` |
| 控えを手放す | `ticket%release()` | `cotocoa_ticket_release` | `ticket.release()` |
| 控えを共有する | 代入する | `cotocoa_ticket_retain` | 変数をコピーする |
| [Assembler](ASSEMBLY.md)を用意する | `assembler%open` | `cotocoa_assembler_create` | `Assembler(...)` |
| メッセージを取り込む | `assembler%push` | `cotocoa_assembler_push` | `assembler.push` |
| 残りがないか確認する | `assembler%finish` | `cotocoa_assembler_finish` | `assembler.finish`（`with` を抜けるときに自動） |
| Assemblerを解放する | `assembler%close` | `cotocoa_assembler_release` | `assembler.close`（`with` を抜けるときに自動） |

### 起動

MPIを初期化する前に使います（[1つの実行ファイルから起動する](RUNNING.md#1つの実行ファイルから起動する)）。

| 操作 | Fortran | C | Python |
| --- | --- | --- | --- |
| [入力ファイルの `[export]`](EXPORT-TABLE.md)を読む | `ctca_read_export`・`table%read` | `cotocoa_export_read` | なし |
| `[export]` の受け手を起動する | `ctca_export_launch(table)` | `cotocoa_export_launch(table, &error)` | なし |
| `[export]` のエラーを表示して終わる | `ctca_export_stop(status)` | `cotocoa_export_stop(&error)` | なし |
| 起動されたジョブの中での番号 | `ctca_launch_rank()` | `cotocoa_launch_rank()` | なし |
| 起動されたジョブのプロセス数 | `ctca_launch_size()` | `cotocoa_launch_size()` | なし |
| このプロセスの場所で別のコマンドを動かす | `ctca_launch(command)` | `cotocoa_launch(command, &error)` | なし |

## 渡せる配列

| 項目 | 対応 |
| --- | --- |
| 要素の型 | `int32`・`float32`・`float64`。行の表の列は `int64` も渡せる |
| 次元数 | 1〜3 |
| 形 | `publish`：登録した格子。`send`・`submit`：呼ぶたびに変わってよい |
| メモリ上の並び | 連続した配列のほか、部分配列・スライス・逆順など、とびとびの並びも渡せる |
| 軸の順序 | 全言語で共通（[軸の順序](CONCEPTS.md#軸の順序はどの言語でも同じ)） |

| 型 | 定数（Fortran・C） | Fortran | C | Python（NumPy） |
| --- | --- | --- | --- | --- |
| `float64` | `COTOCOA_FLOAT64` | `real(c_double)` | `double` | `np.float64` |
| `float32` | `COTOCOA_FLOAT32` | `real(c_float)` | `float` | `np.float32` |
| `int32` | `COTOCOA_INT32` | `integer(c_int32_t)` | `int32_t` | `np.int32` |
| `int64`（列のみ） | `COTOCOA_INT64`（C） | `integer(c_int64_t)` | `int64_t` | `np.int64` |

## メッセージに付く情報

受信したメッセージ（および[Assembler](ASSEMBLY.md)が返すFrame）から取り出せる情報です。

| 名前 | 内容 | 決まり方 |
| --- | --- | --- |
| `step` | ステップ番号（64ビット整数） | 渡すときの引数 |
| `time` | 物理時刻（倍精度）。付けないこともできる | 渡すときの引数 |
| `form` | 届いたものの種類。格子（`grid`）・行の表（`rows`）・`send` や `submit` の配列（`array`） | 渡し方 |
| `shape`・`ndim`・`dtype` | 届いた配列の形・次元数・要素の型 | 登録と設定、または渡した配列 |
| `axes` | 届いた配列の各軸の名前 | `publish`：登録と設定。`send`・`submit`：接続の `axes` |
| `units`・`time_unit` | 値の単位・時刻の単位。無ければ `1` | 接続の設定、または登録 |
| `grid_shape`・`grid_axes` | 取り出し元の、登録した格子の形と軸の名前 | 登録 |
| `coordinates`（`positions`） | 取り出した点の番号。格子の軸ごと。0始まり | 設定 |
| `columns` | 行の表の、列の名前 | 登録と設定 |
| `port` | 受信側のポート名 | 接続の `to` |
| `name` | 接続の名前 | 接続の `name` |
| `source`・`source_port` | 送信側のプログラム名と、そのポート名 | 接続の `from` |
| `reduce` | まとめ方（`min`・`max`・`sum`・`mean`）。まとめていなければ無し | 接続の `reduce` |
| `source_count` | 送信側プログラムのプロセス数 | `ranks` |
| `source_rank` | 送信側プログラムの中でのプロセス番号。0始まり。`publish` では−1 | 自動 |
| `offset` | 全体領域の中での開始位置。0始まり。`publish` では0 | `send`・`submit` の引数 |
| `global_shape` | 全体領域の形 | `send`・`submit` の引数。`publish` では `shape` と同じ |
| `sequence` | 通し番号。1から始まる。`publish` では接続ごと、`send`・`submit` では接続と送信プロセスごと | 自動 |
| `kind` | `stream` か `task` か `input` か。`input` は[値を求めるメッセージ](INPUTS.md)で、配列が無く、`shape`・`axes`・`units` は求められている値のもの | 接続の `kind` |
| `delivery` | `all` か `latest` か | 接続の `delivery` |

取り出し方は言語によって異なります。

| 言語 | 取り出し方 | 補足 |
| --- | --- | --- |
| Python | `message.step` のような属性 | `time`・`reduce` と、`send` の `global_shape` は、無ければ `None`。`form`・`kind`・`delivery` は文字列。`dtype` はNumPyのdtype。`ndim` は `message.array.ndim` |
| Fortran | `message%step()` のような関数 | 時刻の有無は `message%has_time()`。`reduce` は、無ければ空白。`form`・`kind`・`delivery`・`dtype` は整数で、下の定数と比べる |
| C | `cotocoa_message_metadata` で得る `cotocoa_metadata` 構造体のメンバー | 時刻の有無は `has_time`。`reduce` は、無ければ空文字列。格子の次元数は `grid_ndim`、列の数は `column_count`、接続の番号（設定に書いた順、0始まり）は `connection_id`。配列のメンバーは3要素で、使わない軸は `shape` が1、`offset` が0 |

| 項目 | 定数（Fortran・C） |
| --- | --- |
| `form` | `COTOCOA_ARRAY`・`COTOCOA_GRID`・`COTOCOA_ROWS` |
| `kind` | `COTOCOA_STREAM`・`COTOCOA_TASK`・`COTOCOA_INPUT` |
| `delivery` | `COTOCOA_ALL`・`COTOCOA_LATEST` |
| `dtype` | `COTOCOA_FLOAT64`・`COTOCOA_FLOAT32`・`COTOCOA_INT32` |

AssemblerのFrameでは、`shape` が `global_shape` と同じ、`offset` がすべて0、`source_rank` が−1、`sequence` が0になります。

## 保証されること

| 項目 | 内容 |
| --- | --- |
| 届く件数（`delivery: all`） | 正常に終了したジョブでは、設定で選ばれたものがすべて1回ずつ届く |
| 届く件数（`delivery: latest`） | 受信側が追いつかない間のものは捨てられる。`send` では最後に送ったものが届く。`publish` では最後のステップが届くとは限らない（[違い](DELIVERY.md#新しい値を優先するdelivery-latest)） |
| フレームのまとまり | `publish` で渡したものは、全プロセスの分が揃った形でだけ届く |
| 順序（Stream） | 同じ接続・同じ送信プロセスからのメッセージは、送った順に届く。`publish` では、同じ接続のフレームは渡した順に届く。異なる送信プロセス間、異なる接続間の順序は決まっていない |
| 順序（Task） | どのワーカーが受け取るか、どの順に完了するかは決まっていない |
| [`input`](INPUTS.md) の値 | ステップ s の値を決めるとき、受信側には、送信側がステップ s − `ahead` の `input` より前に `publish` したものがすべて届き、それより後のものは届いていない（`latest` の接続を除く）。`send` と `submit` で渡したものとの前後は決まっていない |
| 受信中の配列 | 受け取った配列の内容が、後から変わることはない（`latest`・borrowでも） |
| 終端 | すべての送信側プログラムが終了し、渡されたものがすべて受信された後に、受信側へ知らされる |

## 配列をいつまで使えるか

### 渡した配列

| 渡し方 | 書き換え・解放してよい時点 |
| --- | --- |
| `publish`・`publish_rows`・`send`・`submit` | 呼び出しが戻った直後から |
| `rows_begin` に渡した列（Fortran・C） | `publish_rows` が戻った後 |
| `borrow`・`submit_borrow` | 対応するTicketが完了した後。または `flush`・`close` が戻った後（[borrow](BORROW.md#いつ配列を書き換えてよいか)） |

### 受け取った配列

| 言語 | 使える期間 |
| --- | --- |
| Python | `message.array` はメッセージごとに作られるNumPy配列。参照を保存しておけば、完了通知やContextの終了の後も使える。読み取り専用 |
| Fortran | `copy_to` でコピーした配列は利用者のもの。完了通知やContextの終了の後も使える |
| C | `cotocoa_message_view`・`cotocoa_message_ids` で得た領域は、`cotocoa_message_release` を呼ぶまで有効。後で使う値はコピーしておく |

## 呼び出しの決まり

| 決まり | 理由 |
| --- | --- |
| Contextは、1プロセスにつき1つ。開いて閉じるのは1回だけ | 開く処理と閉じる処理は、ジョブ内の全プロセスが揃って行うため |
| `define`・`wants`・`publish`（行の表も同じ）と `define_input`・`input` は、プログラムの全プロセスが同じ順序で呼ぶ | 1つのフレームを、全プロセスで作るため |
| [`trigger`](EXPORT.md#条件が成り立ったときtrigger) の接続があれば、`flush` も全プロセスで呼び、`wants`・`publish`・`flush` を集団通信と同じに扱う | 判定に全プロセスの値が要り、判定の後に各プロセスが自分の分を送るまで、フレームが完了しないため |
| `define` は、最初の `wants`・`publish` より前に、すべて済ませる | 設定と格子が合っているかを、始めに確かめるため |
| 受信側は、メッセージを完了通知してから次を受信する | 1つのグループが同時に持てる未完了のメッセージは1件 |
| 受信側が複数プロセスのとき、グループ内の全プロセスが同じ順序で受信と完了通知を呼ぶ | 受信と完了通知は、グループ全体で揃って行う処理のため |
| 受信側は、終端まで受信してからContextを閉じる | 完了通知を待つ送信側が、止まらないようにするため |
| CoToCoAの手続きは、各プロセスの1つのスレッドから呼ぶ | 複数スレッドからの同時呼び出しには対応していない。例外は `rows_scan`（[スレッドで選ぶ](EXPORT.md#スレッドで選ぶ)） |
| 自分の計算のMPI通信には、Contextのコミュニケータを使う | `MPI_COMM_WORLD` には、相手のプログラムが含まれるため |

## 環境変数

| 環境変数 | 用途 |
| --- | --- |
| `COTOCOA_LIBRARY` | Python APIが読み込む `libcotocoa.so` のパス。設定しない場合は、`pip` が一緒に入れたもの、リポジトリの `build/`、標準のライブラリ検索先の順に探す |
| `COTOCOA_PLAN` | ライブラリが読む[plan](CONFIGURATION.md#planの書式)のファイルのパス。`cotocoa run` が自動で設定する。[自分で起動する場合](RUNNING.md#cotocoa-runを使わずに起動する)は利用者が設定する |
| `COTOCOA_RUN_DIR` | 実行状態の記録先。`cotocoa run` が自動で設定する |

## 対応していないこと

[しくみと用語の「できないこと」](CONCEPTS.md#できないこと)にまとめています。
