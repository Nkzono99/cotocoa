# Pythonから使う

[ドキュメント目次](README.md) ｜ ほかの言語：[Fortran](GUIDE-FORTRAN.md)・[C](GUIDE-C.md)

Pythonのプログラムで配列を受け取る方法と、渡す方法を説明します。
[チュートリアル](TUTORIAL.md)を済ませ、[計算中のデータを取り出す](EXPORT.md)に目を通していることを前提にします。

このページの例は、[Fortran](GUIDE-FORTRAN.md)・[C](GUIDE-C.md)のガイドと同じ構成です。
送信側と受信側を別の言語で書く場合は、それぞれの言語のページの該当部分を組み合わせてください。

## 例：simulationからanalysisへ電位を渡す

2プロセスで動く `simulation` が、領域をx方向に2分割した電位（1プロセスあたり16×8）を5ステップ計算し、
1プロセスの `analysis` が、全体（32×8）の電位と、最大値を受け取って表示します。

### 設定ファイル（cotocoa.yaml）

```yaml
programs:
  simulation:
    command: ["python", "simulation.py"]
    ranks: 2
  analysis:
    command: ["python", "analysis.py"]
    ranks: 1
connections:
  - from: simulation.potential
    to: analysis.potential
  - from: simulation.potential
    to: analysis.peak
    reduce: max
```

`command` の `python` には、`cotocoa` パッケージを入れたPythonを指定します。
[インストール](INSTALL.md#cotocoaコマンドとpythonを使えるようにする)で作った仮想環境を有効にしていれば、`python` のままで構いません。
有効にしていない場合は、`/path/to/cotocoa/.venv/bin/python` のようにパスで書いてください。
各項目の意味は[設定ファイル](CONFIGURATION.md)にあります。

### 送信側（simulation.py）

```python
import numpy as np
from cotocoa import Context

with Context("simulation") as ctx:
    rank, ranks = ctx.comm.Get_rank(), ctx.comm.Get_size()

    # 全体の格子と、このプロセスの担当分（先頭と大きさ）
    ctx.define("potential", (16 * ranks, 8), offset=(16 * rank, 0), shape=(16, 8),
               axes=("x", "y"), units="V", time_unit="s")

    for step in range(1, 6):
        # ここで本来の計算を行う。この例では step + 0.1*rank で埋める。
        potential = np.full((16, 8), step + 0.1 * rank)

        if ctx.wants("potential", step):
            ctx.publish("potential", potential, step=step, time=0.5 * step, offset=(16 * rank, 0))
```

### 受信側（analysis.py）

CやFortranのガイドと同じ流れで、届いたものを自分のループで受け取ります。
チュートリアルのように、処理を関数に書いて登録する方法は、[App](APP.md) で説明しています。

```python
from cotocoa import Context

with Context("analysis") as ctx:
    for message in ctx.receive():
        with message:
            if message.port == "potential":
                nx, ny = message.array.shape
                print(f"step={message.step} shape={nx}x{ny} mean={message.array.mean():.3f}")
            elif message.port == "peak":
                print(f"step={message.step} peak={message.array[0]:.3f}")
```

### 実行する

2つのスクリプトと `cotocoa.yaml` を同じディレクトリに置いて実行します。
必要なMPIプロセスは 2 + 1 = 3 です。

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

スクリプトは、`python simulation.py` のように単独では実行できません。
相手のプログラムと一緒に、`cotocoa run` から起動してください。

## Context

```python
from cotocoa import Context

with Context("simulation") as ctx:
    ...
```

`Context` の引数は、設定ファイルの `programs` に書いた自分の名前です。
`with` ブロックに入るとContextが開き、抜けると閉じます。

`with` ブロックの中で例外が発生すると、トレースバックを表示してから、**ジョブ全体を中断**します。
1つのプログラムだけが黙って終了すると、相手のプログラムが待ち続けてしまうためです。

`ctx.comm` は、自分のプログラムのプロセスだけを含むmpi4pyのコミュニケータです。
`ctx.comm.Get_rank()` で自分の番号が、`ctx.comm.Get_size()` で自分のプログラムのプロセス数が得られます。
mpi4pyで並列計算をする場合は、`MPI.COMM_WORLD` ではなく `ctx.comm` を使ってください
（[理由](CONCEPTS.md#自分の計算には-ctxcomm-を使う)）。

`Context("simulation", config=...)` の `config` は、[`cotocoa run` を使わずに起動する](RUNNING.md#プログラムが設定を持つ)ときに使います。
設定ファイルのパス、または同じ内容の辞書を渡します。`cotocoa run` で起動したときは、`cotocoa run` に渡した設定が使われます。

## 受信する

```python
for message in ctx.receive("potential"):
    with message:
        ...   # message.array を処理する
```

`ctx.receive` は、メッセージを1件ずつ返すイテレータです。
すべての送信側が終了して、もう届くものがなくなると、`for` ループが終わります。

引数は自分の受信ポート名です。入力ポートが複数ある場合は、引数を省略して `ctx.receive()` とします
（[複数の配列を受け取る](CONNECTIONS.md)）。

受信側の `ranks` が2以上のときは、全プロセスに同じメッセージが届きます。全プロセスで同じループを回してください。
ステップごとに別のプロセスで処理したいときは、[App](APP.md) を使うと、割り振りを書かずに済みます。

### 完了を通知する

`with message:` のブロックを抜けるときに、完了通知が自動で行われます。
ブロックの中で例外が発生した場合は、ジョブ全体を中断します。

`with` を使わない場合は、処理の後で `message.complete()` を1回呼びます。
完了通知をするまで、次のメッセージは受け取れません。また、送信側の送信バッファも空きません。

`for` ループは、`break` で途中で抜けずに最後まで回してください。
途中でやめると、Contextを閉じるときにエラーになります（[終了のしかた](CONCEPTS.md#終了のしかた)）。

### 配列と付随情報

| 属性 | 内容 |
| --- | --- |
| `message.array` | 届いた配列（NumPy配列、読み取り専用） |
| `message.step`・`message.time` | ステップ番号と時刻。時刻が付いていなければ `None` |
| `message.port`・`message.source`・`message.source_port` | 受信ポート名、送信側のプログラム名とポート名 |
| `message.reduce` | 設定の `reduce` のまとめ方（`"max"` など）。無ければ `None` |
| `message.axes`・`message.units` | 配列の各軸の名前、値の単位 |
| `message.coordinates` | `publish` で届いた配列が、登録した格子のどの点の値か。軸の名前から番号の配列への辞書。[値を求めるメッセージ](INPUTS.md)では、求められている点 |
| `message.grid_shape`・`message.grid_axes` | 登録した格子の大きさと、軸の名前 |
| `message.columns`・`message.column(名前)` | 行の表の列の名前、1つの列の配列 |
| `message.source_rank`・`message.offset` | `send` で届いた配列の、送信元のプロセス番号と、全体領域の中での開始位置（0始まり） |
| `message.form` | 届いたものの種類。`"grid"`・`"rows"`（`publish`）、`"array"`（`send`・`submit`） |

すべての属性は[リファレンス](REFERENCE.md#メッセージに付く情報)にあります。

`message.array` は、メッセージごとに新しく作られるNumPy配列です。
変数やリストに保存しておけば、完了通知の後も、Contextを閉じた後も使えます。
受信した値を誤って書き換えないよう、書き込みはできなくしてあります。値を変更したい場合は `message.array.copy()` でコピーを作ってください。

## 渡す：define・wants・publish

```text
ctx.define(port, global_shape, *, offset=None, shape=None, dtype="float64", axes=(), units="", time_unit="")
ctx.wants(port, step)
ctx.publish(port, array, *, step, time=None, offset=None)
```

`define` の引数：

| 引数 | 必須 | 意味 |
| --- | --- | --- |
| `port` | 必須 | 量の名前（送信ポート名） |
| `global_shape` | 必須 | 全体の格子の大きさ。1〜3要素のタプル |
| `offset`・`shape` | 省略可 | このプロセスの担当分の先頭（0始まり）と大きさ。袖領域は含めない。省略時は全体 |
| `dtype` | 省略可 | `"float64"`・`"float32"`・`"int32"` |
| `axes` | 省略可 | 軸の名前。省略時は `x`・`y`・`z` |
| `units`・`time_unit` | 省略可 | 値の単位と時刻の単位 |

`publish` の引数：

| 引数 | 必須 | 意味 |
| --- | --- | --- |
| `port` | 必須 | `define` に渡した名前 |
| `array` | 必須 | 担当分を含むNumPy配列。型と次元数は `define` と同じにする |
| `step` | 必須 | ステップ番号。設定の `every` などは、この番号で決まる |
| `time` | 省略可 | 物理時刻。省略すると「時刻なし」として届く |
| `offset` | 省略可 | `array[0, 0, ...]` が、全体の格子のどの点か（0始まり）。省略時はすべて0 |

`needed`（必要な範囲だけを計算する）と、粒子を渡す `define_rows`・`publish_rows` は、
[計算中のデータを取り出す](EXPORT.md)で説明しています。

## 送る：send

登録をせずに、各プロセスの配列をそのまま送ります。
受信側には、プロセスごとに別々のメッセージとして届きます（[届き方](CONCEPTS.md#sendで送った配列の届き方)）。

```text
ctx.send(name, array, *, step, time=None, offset=None, global_shape=None)
```

| 引数 | 必須 | 意味 |
| --- | --- | --- |
| `name` | 必須 | 自分の送信ポート名。`define` していない名前にする |
| `array` | 必須 | 送るNumPy配列（1〜3次元）。型と形は、呼ぶたびに変わってよい。要素が0個の配列は送れない |
| `step` | 必須 | この配列に付ける整数の番号。受信側へそのまま伝わる |
| `time` | 省略可 | 物理時刻 |
| `offset` | 省略可 | 全体領域の中での開始位置（0始まり）。省略時はすべて0 |
| `global_shape` | 省略可 | 全体領域の大きさ。受信側へ伝える情報で、渡すと配列がはみ出していないか確かめられる |

### 配列の型に注意する

渡す配列は、`dtype` が `float64`・`float32`・`int32` のいずれかのNumPy配列でなければなりません。
**型は自動では変換されません。** 次のような場合はエラーになります。

| 渡したもの | 理由 |
| --- | --- |
| Pythonのリスト | NumPy配列ではない |
| `np.arange(10)` | 整数の既定の型は `int64` |
| `dtype="float32"` で登録した量に `np.zeros(...)` | `np.zeros` の既定の型は `float64` |

型が合わないときは、渡す前に変換します。

```python
field = np.asarray(values, dtype=np.float64)
ctx.send("samples", field, step=10)
```

スライス（`field[::2]` など）や転置した配列も、そのまま渡せます。

`publish` も `send` も、必要な部分をコピーしてから戻ります。戻った後は、配列を書き換えて構いません。
送信バッファがいっぱいのときは、受信側の完了通知を待ちます（[しくみ](CONCEPTS.md#1回の受け渡しで起きること)）。

渡したものがすべて受信側で処理されるまで待ちたいときは、`ctx.flush()` を呼びます。
`with` ブロックを抜けるときも、同じように待ってから終了します。
`publish` を使うときの注意は、[渡したものが処理されるまで待つ](DELIVERY.md#渡したものが処理されるまで待つ)にあります。

## エラー

| 状況 | 起きること |
| --- | --- |
| 引数の型や値が正しくない（対応していない型の配列、など） | `ValueError` |
| ライブラリが検出したエラー（ポート名が違う、軸の名前が無い、など） | `RuntimeError` |
| `config` に渡した設定の誤り | `ValueError`（`cotocoa.config.ConfigError`） |
| `with Context(...)`・`with message:` のブロック内で例外が発生した | トレースバックを表示し、ジョブ全体を中断する |
| 続行できないエラー（ほかのプログラムと設定が合わない、など） | ジョブ全体を中断する |

一度閉じたContextを開き直すことはできません。

## クラスとメソッドの一覧

| メソッド・属性 | 用途 |
| --- | --- |
| `Context(name, *, config=None)` | Contextを作る。`with` で開閉する |
| `ctx.open()`・`ctx.close()` | `with` を使わずに開閉する |
| `ctx.comm` | 自分のプログラム（Taskの受信側では自分のグループ）のコミュニケータ |
| `ctx.waited()` | このContextの呼び出しの中で、相手を待った時間の合計（秒） |
| `ctx.ports()` | 自分の受信ポートのうち、接続のあるものの名前のリスト |
| `ctx.receive(name=None)` | メッセージを受け取るイテレータ |
| `ctx.tasks(operation=None)` | [Task](TASKS.md)を受け取るイテレータ。引数は自分の受信ポート名 |
| `ctx.define(port, global_shape, *, offset, shape, dtype, axes, units, time_unit)` | 格子の量を登録する |
| `ctx.wants(port, step)` | このステップにその量が要るか |
| `ctx.needed(port)` | `publish` が読む範囲 `(先頭, 大きさ)`。どちらも要素数は格子の次元数。要る点が無ければ `None` |
| `ctx.publish(port, array, *, step, time=None, offset=None)` | 登録した量を渡す |
| `ctx.define_rows(port, columns, *, id=None, time_unit="")` | 行の表を登録する |
| `ctx.publish_rows(port, columns, *, step, time=None)` | 行の表を渡す。`columns` は、列の名前から1次元配列への辞書 |
| `ctx.define_input(port, global_shape, *, offset, shape, dtype, axes, units, time_unit)` | [受け手からもらう値](INPUTS.md)を登録する |
| `ctx.input_range(port)` | 値が来る[範囲](INPUTS.md#値が来る範囲を調べるinput_range) `(先頭, 大きさ)`。与えるプログラムが無ければ `None` |
| `ctx.input(port, *, step, time=None, time_step=0.0)` | このステップの値。与えるプログラムが無ければ `None` |
| `ctx.send(name, array, *, step, time=None, offset=None, global_shape=None)` | 各プロセスの配列を送る |
| `ctx.borrow(name, array, *, step=0, time=None, offset=None, global_shape=None)` | [コピーせずに送り](BORROW.md)、Ticketを返す |
| `ctx.submit(name, array, *, step=0, time=None, offset=None, global_shape=None, borrow=False)` | [Task](TASKS.md)を依頼し、Ticketを返す |
| `ctx.flush()` | 渡したものがすべて完了するまで待つ |
| `message.complete()` | 完了を通知する（`with message:` を使えば不要） |
| `message.reply(values)` | `kind` が `"input"` のメッセージに、[求められた値](INPUTS.md)を答える |
| `message.column(name)` | 行の表の1つの列。識別列は `int64` |
| `ticket.test()`・`ticket.wait()`・`ticket.release()` | 完了したか調べる・完了を待つ・控えを手放す |
| `App`・`on`・`provide` | [受け手を1つのプロセスのように書く](APP.md) |
| `Assembler`・`Frame` | [分割された配列をまとめる](ASSEMBLY.md) |

## 次に読むもの

- 断面、範囲、粒子などを取り出す → [計算中のデータを取り出す](EXPORT.md)
- 受け手を複数のプロセスで動かす → [受け手を1つのプロセスのように書く](APP.md)
- 複数の相手とつなぐ → [複数の配列・複数の相手とつなぐ](CONNECTIONS.md)
- 独立した計算をワーカーへ割り振る → [計算をワーカーへ依頼する](TASKS.md)
- 止まった・エラーが出た → [困ったとき](TROUBLESHOOTING.md)
