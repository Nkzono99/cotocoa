# 困ったとき

[ドキュメント目次](README.md) ｜ 関連：[起動と実行状態の確認](RUNNING.md)

症状から原因と対処を探すためのページです。

| 症状 | 見る節 |
| --- | --- |
| `cotocoa check` や起動の直後にエラーが出る | [起動できない](#起動できない) |
| エラーは出ないが、止まったまま進まない | [止まったまま進まない](#止まったまま進まない) |
| 実行中にエラーメッセージが出て中断される | [実行中のエラーメッセージ](#実行中のエラーメッセージ) |
| エラーは出ずに終わるが、何も届かない | [何も届かない](#何も届かない) |
| 動くが、届くのが遅い | [届くのが遅い](#届くのが遅い) |
| 動くが、届いた値がおかしい | [届いた値がおかしい](#届いた値がおかしい) |

CoToCoAが出すメッセージは、`cotocoa:` で始まります。
プログラムの実行中に出るものは、次のように、どのプロセスで起きたかが付いています。

```text
cotocoa: rank=2 program=analysis: receive: complete the previous message first
```

`rank` はジョブ全体でのプロセス番号、`program` は設定ファイルのプログラム名です。
プログラムの全プロセスで同じエラーが起きたときは、そのプログラムのrank 0が先に表示します。
ジョブが止まるまでの間に、ほかのプロセスが同じ内容を続けて表示することもあります。

## 起動できない

### 設定ファイルのエラー（cotocoa check）

| メッセージ | 原因と対処 |
| --- | --- |
| `unknown=[...], missing=[...]` | 知らない項目名（`unknown`）や、足りない必須項目（`missing`）がある。綴りを[設定ファイル](CONFIGURATION.md)と照らし合わせる |
| `duplicate or non-string setting` | 同じ項目を2回書いている |
| `connection.shape no longer exists`・`unsupported schema` など | 0.3までの書き方。[0.3から移行する](INSTALL.md#03から移行する) |
| `connection.from must be program.port` | `from`・`to` は `プログラム名.ポート名` の形で書く |
| `unknown program ...` | `from`・`to` のプログラム名が `programs` にない |
| `a connection joins two different programs` | `from` と `to` が同じプログラムになっている |
| `a program cannot both send and receive` | 同じプログラムが `from` と `to` の両方に現れている。1つのプログラムは送信側か受信側のどちらか |
| `programs without a connection` | どの接続にも現れないプログラムが `programs` にある |
| `duplicate connection name` | 接続の `name` が重なっている |
| `points cannot be combined with selection, reduce or columns`・`give either points or line` | `points`・`line` と一緒に使えない項目を書いている |
| `YAML reads 1e30 as a text` | 指数で書く数に、小数点と符号を付ける（`1.0e+30`） |
| `stop is before start` | `stop` を `start` 以上にする。`start` の既定値は0 |
| `is not a condition such as ...`・`not a selection such as ...` | 条件の文を読み取れない。[条件の書き方](EXPORT.md#条件の書き方)に合わせる。`trigger` で比べるのは `max(rho)` のような値で、`rho > 3` とは書けない |
| `trigger must be a condition such as ...` | `trigger: {field: rho, reduce: max, above: 3}` は、`trigger: max(rho) > 3` と書く |
| `latest requires at least two buffer_slots`・`trigger requires …` | `delivery: latest` や `trigger` の接続で `buffer_slots: 1` にしている |
| `tasks deliver every array as it was submitted` | Taskの接続に、`delivery: latest` や取り出しの項目を書いている |
| `a task port has one destination` | Taskの送信ポートに宛先が2つある |
| `several groups are for programs that only receive tasks` | `group_size` で分けた受信側プログラムに、Streamの接続をつないでいる |

### cotocoa runのエラー

| メッセージ | 原因と対処 |
| --- | --- |
| `command is not executable` | `command` の実行ファイルが見つからない、または実行権限がない。相対パスは設定ファイルのあるディレクトリが基準 |
| `cotocoa run needs command and ranks` | プログラムの `command` か `ranks` を省いている。省けるのは[自分で起動する場合](RUNNING.md#cotocoa-runを使わずに起動する)だけ |
| `--launcher slurm requires an existing Slurm allocation` | Slurmのジョブの外で実行している。ジョブスクリプトの中か、対話ジョブの中で実行する |
| `run/probe must execute on compute resources, not a KUDPC login/transfer node` | KUDPCのログインノードで実行している。計算ノードで実行する |
| `cotocoa-probe is not executable; build/install it or pass its explicit path` | `probe` で使うプログラムが見つからない。`pip install -e .` で入れた場合は、[ビルド](INSTALL.md#ソースからビルドする)したか確認する。別の場所にある場合は `PATH` に加えるか、`--probe` で指定する |
| `... is a libcotocoa of another version than the Python package` | 環境変数 `COTOCOA_LIBRARY` が古いライブラリを指している。`unset COTOCOA_LIBRARY` で消す |
| `cannot load libcotocoa; install cotocoa with pip, build it with CMake or set COTOCOA_LIBRARY` | Pythonからライブラリを読み込めない。メッセージの後半に理由が出る。`libmpi` が見つからないときは、インストールしたときと同じMPIの環境（モジュール）にする。`pip install -e .` で入れた場合は、`build/libcotocoa.so` があるか確認する |

### 入力ファイルの [export] のエラー

`[export]` で始まるメッセージは、シミュレーションの入力ファイルに書いた設定についてのものです
（[入力ファイルに書く [export]](EXPORT-TABLE.md)）。接続の番号は、書いた順に1から数えます。
`connection` は `[[export.connections]]`、`input` は `[[export.inputs]]` の番号です。

| メッセージ | 原因と対処 |
| --- | --- |
| `unknown key ... (known: ...)` | 知らない項目名。綴りを確かめる |
| `the simulation has no quantity ...; it has ...` | `from` か `trigger` の量の名前が、シミュレーションの送れる量にない |
| `the simulation takes no value ... from another program; it takes ...` | `[[export.inputs]]` の `to` の名前が、シミュレーションの受け取れる値にない。`it takes none` なら、受け取る機能が無い |
| `not valid: every 0` など | 後ろに示された項目の値が正しくない |
| `the programs take the last N ranks, and none of the M ranks of the job is left` | ジョブのプロセス数が足りない。受け手の分を足して起動する |
| `this MPI launcher does not tell a process its rank before MPI_Init` | `command` による起動が使えない環境。`command` を消し、受け手を自分で並べて起動する |
| `the job already has a CoToCoA configuration (COTOCOA_PLAN)` | `cotocoa run` で起動した計算の入力に `[export]` がある。どちらかだけにする |

### リンクのエラー

**`undefined reference to 'cotocoa_open'`**（fpmでビルドしたとき）

Cのコンパイラから `mpi.h` が見えず、[設定を読む部分だけ](EXPORT-TABLE.md#mpiを使わないビルド)がコンパイルされています。
`FPM_CC` に、MPIのCコンパイラ（`mpicc`・`mpiicx` など）を指定してください。

### 起動直後のエラー

**`no program brought a plan: start the job with ...`**

プログラムを、`cotocoa run` を使わずに単独で起動しています（`mpiexec -n 4 ./simulation` など）。
Contextを開くプログラムは、相手のプログラムと一緒に `cotocoa run` から起動するか、
[設定を渡して](RUNNING.md#設定を渡す3つの方法)起動してください。
連携しない実行も同じプログラムで行いたい場合は、[連携しない実行も残す](GUIDE-FORTRAN.md#連携しない実行も残す)を参照してください。

**`program ... is not in the plan`・`no rank opened as program ...`**

コードでContextを開くときの名前と、設定ファイルのプログラム名が一致していません。
`command` に書いたプログラムが、本当にそのプログラム名でContextを開くものか確認してください。

**`program ... has N ranks; the plan says M`**

起動されたプロセス数が、設定ファイルの `ranks` と違います。
確保した資源が足りているか、自分で起動している場合は `-n` の数を確認してください。

**`the ranks of program ... are not consecutive`**

自分で起動していて、1つのプログラムのプロセスが離れて並んでいます。続けて並べてください。

**`the programs of this job use different versions of CoToCoA or different data formats`**

古い版のCoToCoAにリンクされたままのプログラムが混ざっています。
CoToCoAを更新したら、`cmake --install` をやり直し、自分のプログラムもビルドし直してください
（[インストール](INSTALL.md#cotocoaを更新したとき)）。

**`cannot read the plan`・`plan line N, "...": ...`**

環境変数 `COTOCOA_PLAN` のファイルが読めないか、プログラムが渡したplanのN行目に誤りがあります（[planの書式](CONFIGURATION.md#planの書式)）。

**`the programs of this job brought different plans`**

プログラムが渡したplanが、プロセスによって違います。全プロセスで同じテキストにしてください。

**どのプログラムのせいか分からないとき**

`cotocoa probe 設定ファイル --launcher ...` を実行します（[probe](RUNNING.md#mpi環境を確かめるprobe)）。
`probe` が成功するなら、MPI環境とプロセスの確保は正常で、原因は利用者のプログラムの側にあります。
使っているMPIが、CoToCoAのライブラリ、各プログラム、Pythonのmpi4pyですべて同じかも確認してください。

## 止まったまま進まない

まず、`cotocoa status` で各プロセスの状態を見ます（[実行状態を調べる](RUNNING.md#実行状態を調べる)）。
ジョブの実行中に、ログインノードなど別の端末から実行できます。

```sh
cotocoa status /path/to/.cotocoa/runs
```

見るのは、各プロセスの「段階」です。

| 段階の表示 | そのプロセスの状態 |
| --- | --- |
| `consumer`・`worker`・`flush`・`ticket-completion` | 送信側が、受信側の完了通知を待っている |
| `receive` | 受信側が、次のメッセージを待っている |
| `sent`・`processing`・`completed` | CoToCoAの中では待っていない。**利用者のコードを実行している** |
| `publish` | （送信側）フレームを送り終えて、利用者のコードを実行している |
| `open` | Contextを開いた後、まだ何も送受信していない |
| 記録がない | まだContextを開いていない |

送信側と受信側の段階の組み合わせから、原因の見当がつきます。

| 送信側 | 受信側 | 考えられる原因 |
| --- | --- | --- |
| `consumer`・`flush` | `processing` | 受信側がメッセージを処理している。処理が長いか、完了通知（`complete`）を呼んでいない |
| `consumer`・`flush` | `completed`・`open` | 受信側が次の受信を呼んでいない。複数プロセスの受信側で、一部のプロセスしか受信を呼んでいない場合もこうなる |
| `sent`・`publish`・`open` | `receive` | 送信側が利用者のコードの中にいる。計算が長いか、`MPI_COMM_WORLD` を使った通信で止まっている |
| 一部が `trigger`・`room for a frame` | `receive` | ほかのプロセスが、まだ前のステップの `publish` を呼んでいない。先へ進んだプロセスからの通信を待っていないか確かめる（[trigger](EXPORT.md#条件が成り立ったときtrigger)） |
| rank 0だけが `flush` | `parts of a frame` | `trigger` の接続があるのに、`flush` をrank 0だけで呼んでいる。[全プロセスで呼ぶ](EXPORT.md#条件が成り立ったときtrigger) |
| `publish`・`open` | `parts of a frame` | 送信側の一部のプロセスが `publish` を呼んでいない。または、[届くのが遅い](#届くのが遅い) |
| 一部が `closed` | `receive` | 別の送信側プログラムがまだ動いている。受信の終端は、すべての送信側が終了したときに届く |
| 記録がない | 記録がない | どれかのプログラムがContextを開いていない。全プログラムが開くまで、ほかのプログラムは待つ |

よくある原因を、順に説明します。

### 受信側が完了通知をしていない

受信したメッセージを完了通知しないと、送信側の送信バッファが空かず、送信側が `publish`・`send`・`close` で待ち続けます。

- Python：`with message:` を使っているか。使わない場合は `message.complete()` を呼んでいるか。
- Fortran：`call message%complete()` を呼んでいるか。
- C：`cotocoa_complete` と `cotocoa_message_release` の両方を呼んでいるか。

### 一部のプロセスしか呼んでいない

`define`・`wants`・`publish` は、送信側プログラムの**全プロセス**が、同じ順序で呼びます。
「断面を持つプロセスだけが `publish` する」「rank 0だけが `wants` を呼ぶ」という書き方をすると、止まります。

受信側を複数プロセスで動かす場合も、グループ内の**全プロセス**が、同じ順序で受信と完了通知を呼びます。
「rank 0だけが受信する」という書き方をすると、全プロセスが揃うのを待って止まります
（[受信側を複数プロセスで動かす](CONCEPTS.md#受信側を複数プロセスで動かす)）。

### MPI_COMM_WORLDを使っている

`MPI_COMM_WORLD` には、相手のプログラムのプロセスも含まれています。
自分のプログラムの中で `MPI_COMM_WORLD` を使って `MPI_Barrier`、`MPI_Bcast`、`MPI_Allreduce` などを呼ぶと、
相手が応じないため、そこで止まります。
Contextから得られるコミュニケータに置き換えてください
（[自分の計算には ctx.comm を使う](CONCEPTS.md#自分の計算には-ctxcomm-を使う)）。

利用しているライブラリが内部で `MPI_COMM_WORLD` を使っている場合も、同じことが起きます。
コミュニケータを指定できるライブラリでは、Contextのコミュニケータを渡してください。

### Contextを開かないプログラムがある

Contextを開く処理は、ジョブ内の全プロセスが揃って行います。
設定ファイルに書いたプログラムのうち1つでもContextを開かないと、ほかの全プログラムが開く処理の中で待ち続けます。
Contextを開く前に長い初期化処理をしている場合も、その間ほかのプログラムは待つことになります。
600秒（`timeout_seconds` を書いたときはその秒数）待っても揃わなければ、
`timeout waiting for the other programs of the job to open a context` と表示して、ジョブを中断します。

### 送信側がエラーで終わったのに、ジョブが終わらない

Contextを開いたまま終わったプログラムがあると、CoToCoAがジョブ全体を止め、`the program ended before it closed its context` と表示します。
Fortranの `error stop`、`stop`、Cの `exit` で終わった場合が当てはまります。その前に、プログラム自身のエラーが表示されています。
自分で `MPI_Abort` を呼んだときも、MPIによっては同じメッセージが続けて出ます。

次の場合は、CoToCoAは止められません。

- シグナル（セグメンテーション違反など）で終わった場合は、起動コマンドが止めます。`srun` では `--kill-on-bad-exit=1` を付けてください。
- Pythonのプログラムが、Contextを `with` で開かずに例外で終わった場合は、残りのプログラムが待ち続けることがあります。`with` を使ってください。

### 原因が分からないとき

止まったジョブを手で止める代わりに、設定ファイルに[時間制限](RUNNING.md#時間制限を設ける)を書いておく方法があります。

```yaml
runtime:
  timeout_seconds: 60
```

制限時間を過ぎると、`cotocoa run` は、その時点の各プロセスの状態を表示してからジョブを中断します。
表示された段階を、上の表と照らし合わせてください。
短いテスト用の設定で試すときは、時間制限を常に書いておくと、計算資源を無駄にせずに済みます。

## 実行中のエラーメッセージ

### 登録と publish

| メッセージ | 原因と対処 |
| --- | --- |
| `program ... does not provide '...'; it provides ...` | 接続の `from` のポート名が、送信側が `define` した名前にない。綴りを確認する |
| `the trigger watches '...'` を含むもの | `trigger` に書いた量の名前が、送信側が `define` した格子にない |
| `a selection with and, or, not is for rows` | 格子の `selection` に条件の文を書いている。`{z: 16}` のように、軸ごとの範囲を書く |
| `port ... is not defined` | `define` していない名前で `wants` や `publish` を呼んだ |
| `port ... is defined twice` | 同じ名前を2回登録した |
| `define every port before the first wants or publish` | 最初の `wants`・`publish` の後に登録した。すべて先に登録する |
| `the parts of the ranks hold N points, the grid M; give owned points only, without ghost cells` | 担当分の点の数の合計が、格子全体と合わない。担当分に袖領域を含めていないか、`offset` と大きさを確認する |
| `the owned part does not lie in the grid`・`another rank gave a part outside the grid` | 担当分が格子からはみ出している。`offset` は0始まり |
| `the grid has no axis '...'; it has ...` | `selection`・`over` などの軸の名前が、`define` の `axes` にない |
| `selection x [...] is not within the grid points 0 to N` | 選んだ範囲が格子からはみ出している。格子点の番号は0始まり |
| `has no column '...'; it has ...` | `columns`・`selection` の列の名前が、登録した列にない |
| `the array does not cover the part of the grid this rank owns` | `publish` に渡した配列が、送る範囲を含んでいない。`offset` が「渡す配列の先頭の要素の位置」になっているか確認する。省略時は0 |
| `the array differs in type or dimensions from its definition` | 配列の型か次元数が、`define` と違う |
| `step N was published before` | 同じ量を、同じステップで2回渡した |
| `a frame has ... elements, more than ...; select a region or a stride` | 1つのフレームが大きすぎる。範囲を絞るか、間隔を空ける |
| `define ...: this program has already used send for it` | `send` で送った名前を、後から `define` した。1つの名前は、`send` か `define`・`publish` のどちらかで使う |
| `two axes have the name ...` | `define` の `axes` に同じ名前が2回ある |
| `publish_rows ...: call rows_begin for step N first` | （C・Fortran）行の表は、ステップごとに `rows_begin`・`rows_scan`・`publish_rows` の順に、同じ `step` で呼ぶ |
| `port ... was defined; use publish for it` | `define` した名前で `send` を呼んだ。登録した量は `publish` で渡す |

### send・submit

| メッセージ | 原因と対処 |
| --- | --- |
| `no stream connection takes port '...'`・`no task connection takes port '...'` | そのポート名の接続がない。設定ファイルの `from` のポート名と一致しているか。Streamの接続に `submit`、Taskの接続に `send` を使っていないか |
| `connection ... extracts data (every, selection, ...), which only publish does` | 取り出しの項目を書いた接続へ、`send` で送った。項目を消すか、`define` と `publish` に替える。以前の設定の `dtype` が残っている場合もこうなる |
| `the array does not fit into the global shape on dimension N` | 第N軸（1始まり）で、`offset` と配列の大きさの和が `global_shape` を超えている。または `offset` が負。`offset` は0始まり |
| `the array is empty on dimension N` | 要素が0個の配列を送ろうとした |
| `needs a native int32/float32/float64 NumPy array with one to three dimensions` | （Python）渡したものがNumPy配列でない、または型が対応外。`int64` の配列やリストは、`np.asarray(x, dtype=...)` で変換する |
| `send/submit requires the Context of a sending program and a port` | 受信側のプログラムで送信しようとした |

### 値をやりとりする（input）

[別のプログラムが計算した値を使う](INPUTS.md)ときのメッセージです。

| メッセージ | 原因と対処 |
| --- | --- |
| `program ... does not take '...'; it takes ...` | 接続の `to` のポート名が、シミュレーションが `define_input` した名前にない。綴りを確認する |
| `input ...: call define_input for it first` | `define_input` していない名前で `input` を呼んだ |
| `define_input ...: needs one to three axes and float64 or float32` | 登録した次元か型が対応外 |
| `input ...: the values need a float64 array of (...) without gaps` | `input` に渡した配列の形か型が、登録した部分と違う。または、要素が続いていない |
| `input ...: at step N it asks for step M, whose time needs time_step` | `time` を渡して、別のステップの値も尋ねている（`ahead` か、`every` の倍数でない始まり）。1ステップの長さを `time_step` に渡す |
| `input ...: step N does not come after step M` | `step` が前の呼び出しより大きくない |
| `reply ...: an array of (...) is wanted, not of (...)` | モデルが返した配列の形が違う。`shape` と同じ形にする |
| `copy_to: the message asks for a value and has no data` | （Fortran）値を尋ねるメッセージから、データを取り出そうとした。`message%kind()` を調べて `reply` で答える |

### 受信側

| メッセージ | 原因と対処 |
| --- | --- |
| `receive: complete the previous message first` | 前のメッセージを完了通知する前に、次を受信した |
| `receive ...: this program also gets ...; receive any port and look at message.port` | 入力ポートが複数あるのに、ポート名を指定して受信した。ポート名を指定しない受信を使う（[複数の配列を受け取る](CONNECTIONS.md#a-複数の配列を同じ相手へ送る)）。Streamの入力がある受信側で `tasks`・`next_task` を使った場合も、このエラーになる |
| `a receiving program must receive to the end of the stream before close` | 受信側が、終端まで受信せずにContextを閉じた。受信ループを途中で抜けていないか確認する（[終了のしかた](CONCEPTS.md#終了のしかた)） |
| `cannot release an incomplete message` | （C）`cotocoa_complete` を呼ばずに `cotocoa_message_release` を呼んだ |
| `message already completed` | 同じメッセージを2回完了通知した |
| `receive requires the Context of a receiving program` | 送信側のプログラムで受信しようとした |
| `copy_to: destination type or rank differs from the message` | （Fortran）`copy_to` に渡した配列の型か次元数が、届いた配列と違う。`selection` で断面にすると次元が1つ減る |

### input

[受け手の値を計算に入れる](INPUTS.md)接続（`kind: input`）のメッセージです。

| メッセージ | 原因と対処 |
| --- | --- |
| `program ... does not take '...'; it takes ...` | 接続の `to` のポート名が、値を使う側が `define_input` した名前にない |
| `define_input ...: it is already defined` | 同じ名前を2回登録した |
| `define_input ...: a part is not inside the array` | `offset` と `shape` が、登録した全体の形からはみ出している。`offset` は0始まり |
| `define_input ...: the ranks define different arrays` | 全体の形か型、または `selection` に書いた軸の名前が、プロセスによって違う。違ってよいのは、要る部分（`offset`・`shape`）だけ |
| `connection ...: the grid has no axis '...'; it has ...` | `selection` の軸の名前が、登録した値の軸にない。軸の名前を渡さずに登録した値では、`axis_0`・`axis_1`・`axis_2` |
| `the selection of an input takes a grid point or [low, high] ...`、`selection.x is a grid point or [low, high] ...` | `kind: input` の接続の `selection` に、間隔（3つ目の数）や小数、条件の文がある。整数の点か `[下限, 上限]` にする |
| `input ...: the values need a float64 array of (...) without gaps` | `input` に渡した配列の型か形が、登録した部分と違う。または、とびとびの部分配列を渡した |
| `input ...: step N does not come after step M` | 前の呼び出しと同じか、小さいステップで呼んだ |
| `... asks for a value; reply first` | 値を求めるメッセージに、`reply` で答えずに `complete` を呼んだ |
| `reply ...: step N was answered before` | 同じメッセージに2回答えた |
| `reply ...: an array of (...) is wanted, not of (...)`・`the value for ... needs the shape ..., not ...` | 答えた配列の形が、求められている形と違う。`message.shape` に合わせる |
| `the value for ... is not finite`・`must be numbers, not ...` | （Python）答えに `NaN` や無限大がある、または `return` を忘れて `None` になっている |
| `warning: connection ...: program ... has never asked for '...'` | 登録はしたが、`input` を一度も呼ばずに終わった |

### App

| メッセージ | 原因と対処 |
| --- | --- |
| `nothing is connected to ...` | `app.each` や `app.on` に書いたポート名が、設定の `to` にない |
| `... is an input, whose value comes from a function or method marked with provide` | 値を求める接続のポートを、`each` か `on` で受け取ろうとした。`provide` にする |
| `... is no input: use each or on for what the simulation sends` | データが届くポートに `provide` を付けた。`each` か `on` にするか、接続に `kind: input` を書く |
| `several functions or methods provide ...` | 1つの値を、2つ以上の関数やメソッドが答えようとしている |
| `... provides a value, but is not registered` | `provide` を付けたメソッドのクラスを、`app.register` で登録していない |
| `no function or method takes ...` | 設定で届くことになっているポートを、どの関数もメソッドも受け取らない。受け取るものを登録するか、接続を消す |
| `... waits for ..., which is not registered with each` | `app.on(関数)` の関数に `@app.each(...)` が付いていない |
| `... on needs parentheses with what the method takes` | `@app.on` の後ろに `("ポート名")` がない |
| `its processes did not register the same functions and classes in the same order` | 登録の順がプロセスごとに違う。集合（`set`）を回しながら登録していないか、プロセス番号で分けていないかを確かめる |
| `frames of several ports can only be joined if each has one per step` | そろえて受け取るポートに、1ステップで2件以上届いた。1つのポートに2本以上つなぎ、その一部だけに `trigger` を付けたときも、届く順が前後してこのエラーになる |
| `... come from different programs, whose steps cannot be joined` | 別々のプログラムから届くポートを、そろえて受け取ろうとした。1つのクラスで別々に受け取り、ステップ番号で組にする |
| `port ... got step ... when 20 steps of ... had come after it` | そろえて受け取るポートの片方が、もう片方より大きく遅れて届いた。両方の接続に同じ `trigger` を付けるか、遅れるほうの接続の `buffer_slots` を増やす |
| `cannot pickle ...`、`Can't get local object ...` | 関数や `finish` の戻り値が、pickleできないもの（開いたファイル、関数の中で定義した関数など）になっている。配列や数値にして返す |
| `receive_alone: ... gets tasks` | `App` はTaskを受け取れない。[`ctx.tasks`](TASKS.md) を使う |

### Assembler

| メッセージ | 原因と対処 |
| --- | --- |
| `requires a stream that delivers everything` | Taskや `delivery: latest` の接続のメッセージを渡した |
| `a published frame is already whole` | `publish` で渡した配列は、すでに1つにまとまっている。Assemblerは要らない |
| `pending step capacity exceeded; finish older frames first` | 送信プロセス間で送信済みステップのずれが大きい（[max_pending_steps](ASSEMBLY.md#max_pending_steps)） |
| `the frame exceeds max_frame_bytes` | 全体配列が `max_frame_bytes` より大きい |
| `duplicate or decreasing step from source rank` | 同じ送信プロセスが、同じ `step` を2回送った。または `step` が増えていない |
| `overlapping shards`・`all sources arrived but the global frame has holes` | 同じステップの配列の `offset` が重なっている、またはすき間がある。送信側の `offset` を確認する |
| `shards of a step have different times`・`different global shapes` | 同じステップなのに、プロセスによって `time` や `global_shape` が違う |
| `N unfinished step(s); step S has A/B sources` | 終了時に、揃わないステップが残った。全送信プロセスが同じ回数だけ送っているか確認する |

### その他

| メッセージ | 原因と対処 |
| --- | --- |
| `run exceeded timeout_seconds=...`・`timeout waiting for ...` | [時間制限](RUNNING.md#時間制限を設ける)を超えた。止まっている場合は[止まったまま進まない](#止まったまま進まない)を参照。正常に動いているのに出る場合は、`timeout_seconds` を大きくする |
| `only one Context lifetime is supported per process`・`Context supports one open/close lifetime` | 1つのプロセスでContextを2回開こうとした |
| `launch: MPI has already been initialized` | `ctca_launch`・`cotocoa_launch` は、MPIの初期化より前に呼ぶ |
| `program ... failed: ...`・`processing ... failed: ...` | （Python）`with` ブロックの中で例外が発生した。続くメッセージが元の例外の内容。発生した行は、その前に表示されるトレースバックで分かる |

## 何も届かない

受信側の `receive` が、1件も返さずに終わる場合です。

- **ポート名の綴り。** 接続の `from` のポート名が、送信側が `define` した名前と違うと、何も届きません。
  `every` などの取り出しの項目を書いた接続では、始めに `does not provide` のエラーになります。
  `from` と `to` だけの接続は `send` にも使えるため、エラーにはならず、送信側が終わるときに
  `warning: connection ...: program ... has never sent '...'` と表示されます。
- **ステップの範囲。** `start`・`stop`・`every` に当てはまるステップを、`wants`・`publish` に渡しているか。
  `start` の既定値は0なので、負のステップは取り出されません。
- **`trigger` の条件。** 一度も成り立っていないかもしれません。判定に使う量も、同じステップで `publish` しているか確認してください。

## 届くのが遅い

別のノードへの大きな配列の転送は、送信側のプロセスがMPIを呼んでいる間にだけ進むことがあります
（[届くまでの時間](CONCEPTS.md#届くまでの時間)）。
送信側が、MPIを呼ばない長い計算をしていると、その間は受信側に届きません。エラーではなく、値も失われません。

- 次のどれかで早く届くようになります：取り出す範囲を絞る、`dtype: float32` にする、計算の途中でMPIの関数
  （自分のコミュニケータでの `MPI_Iprobe` など）をときどき呼ぶ。
- 境目の大きさは、MPIの実装の設定で変えられることがあります。

`trigger` を使った接続では、条件が成り立ったフレームも、送信側が次にCoToCoAの関数を呼ぶまでは送られません。

## 届いた値がおかしい

| 症状 | 確認すること |
| --- | --- |
| 軸が入れ替わったように見える | 形を言語に合わせて逆順にしていないか。軸の順序は全言語で共通（[軸の順序](CONCEPTS.md#軸の順序はどの言語でも同じ)）。画像にするときは転置が要ることが多い |
| 1点ずつずれている | `define` と `publish` の `offset` は、Fortranでも0始まり。袖ごと渡すときは、担当分の先頭から袖の幅を引く |
| （Cの受信側）値の位置がずれる | 受信した配列を、Cの多次元配列にキャストして読んでいないか。`strides` を使って読む（[配列を読む](GUIDE-C.md#配列を読む)） |
| 全体領域の一部しか届かない | `send` で送った配列は、プロセスごとに別々に届く。まとめて受け取るには `publish` を使うか、[Assembler](ASSEMBLY.md)でまとめる |
| ステップが飛ぶ | 接続に `every` や `delivery: latest` を書いていないか（[受信が追いつかないとき](DELIVERY.md)） |
| 粒子の番号が、大きい値だけ違う | `message.array` の中の識別列は丸められている。`message.column("id")`（Fortranは `ids()`、Cは `cotocoa_message_ids`）で取り出す |
| （borrow）途中で書き換わったような値が届く | 完了を待たずに、送った配列を書き換えていないか（[いつ配列を書き換えてよいか](BORROW.md#いつ配列を書き換えてよいか)） |
| （Python）`message.array` に書き込めない | 受信した配列は読み取り専用。`message.array.copy()` でコピーする |

## それでも解決しないとき

次の情報があると、原因を調べやすくなります。

- 設定ファイルと、`cotocoa plan 設定ファイル` の出力
- `cotocoa status --json 記録ディレクトリ` の出力
- プログラムの標準エラー出力（`cotocoa:` で始まる行）
- 使っているMPIとコンパイラの種類・バージョン
