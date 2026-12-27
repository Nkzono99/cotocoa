# 設定ファイル

[ドキュメント目次](README.md) ｜ 関連：[計算中のデータを取り出す](EXPORT.md)・[起動と実行状態の確認](RUNNING.md)

どのプログラムを、何プロセスで動かし、どうつなぎ、何を取り出すかを、1つのYAMLファイルに書きます。
ファイル名は自由です。このドキュメントでは `cotocoa.yaml` としています。

## 全体の形

```yaml
programs:
  simulation:
    command: ["./simulation"]
    ranks: 2
  viewer:
    command: ["python", "viewer.py"]
    ranks: 1

connections:
  - from: simulation.phi
    to: viewer.slice
    every: 10
    selection: {z: 16}

runtime:
  timeout_seconds: 600
```

| 部分 | 必須 | 書く内容 |
| --- | --- | --- |
| [`programs`](#programs動かすプログラム) | 必須 | 動かすプログラムと、それぞれのプロセス数 |
| [`connections`](#connectionsプログラム間の接続) | 必須 | プログラム間をつなぐ線と、取り出すもの |
| [`runtime`](#runtime待ち時間の上限) | 省略可 | 待ち時間の上限 |
| `schema` | 省略可 | 設定ファイルの書式の版。書くなら `2` |

どのプログラムが送信側で、どれが受信側かは、`connections` の `from` と `to` から決まります。
配列の型や形は、送信側のプログラムが渡す配列から決まるので、書きません。

書いた設定は、`cotocoa check 設定ファイル` で確認できます。
知らない項目名や、同じ項目の重複があると、エラーとして報告されます。

## programs：動かすプログラム

```yaml
programs:
  simulation:              # プログラム名
    command: ["./simulation", "input.dat"]
    ranks: 2
```

| 項目 | 必須 | 意味 |
| --- | --- | --- |
| プログラム名 | 必須 | プログラムに付ける名前。コードの中でContextを開くときに、この名前を渡す |
| `command` | `cotocoa run` では必須 | 起動するコマンド。実行ファイルと引数を、1つずつリストの要素として書く |
| `ranks` | `cotocoa run` では必須 | そのプログラムのMPIプロセス数 |
| `group_size` | 省略可 | [Task](TASKS.md)の受信側を、何プロセスずつのワーカーに分けるか。省略時は `ranks` と同じ（分けない） |

プログラムは2つ以上必要です。

`command` と `ranks` は、[`cotocoa run` を使わずに起動する](RUNNING.md#cotocoa-runを使わずに起動する)ときは省略できます。
`ranks` を省くと、実際に起動されたプロセス数が使われます。

### commandの書き方

- **各プログラムは、設定ファイルのあるディレクトリを作業ディレクトリとして起動されます。**
  プログラムが相対パスで入力ファイルを開く場合は、設定ファイルの場所が基準になります。
- 実行ファイルを `./simulation` や `../build/simulation` のように `/` を含む形で書くと、
  設定ファイルのあるディレクトリから見たパスとして扱われます。絶対パスも書けます。
- `python` のように `/` を含まない名前を書くと、環境変数 `PATH` から探します。
- シェルの機能は使えません。`$HOME`、`~`、`*`、`|`、`>` などは展開されず、そのままの文字として渡されます。
- 引数は1つずつ区切って書きます。`["./sim -n 10"]` ではなく `["./sim", "-n", "10"]` です。
  数値の引数も、`"10"` のように引用符を付けます。
- 環境変数（`OMP_NUM_THREADS` など）は、`cotocoa run` を実行した環境のものが全プログラムに引き継がれます。

入力ファイルを標準入力から読むプログラム（`./sim < input.inp`）や、プログラムごとに環境変数を変えたい場合は、
その処理を書いたシェルスクリプトを用意して、`command` にはそのスクリプトを書きます。

```sh
#!/bin/sh
# run_sim.sh（実行権限を付けておく）
exec ./sim < input.inp
```

```yaml
programs:
  simulation:
    command: ["./run_sim.sh"]
    ranks: 2
```

### 必要なプロセス数

ジョブ全体で必要なMPIプロセス数は、**全プログラムの `ranks` の合計**です。
`cotocoa check` の出力にも表示されます。

## connections：プログラム間の接続

```yaml
connections:
  - from: simulation.phi
    to: viewer.slice
```

必須なのは `from` と `to` だけです。

### つなぎ方の項目

| 項目 | 既定値 | 選べる値 | 説明 |
| --- | --- | --- | --- |
| `from` | 必須 | `プログラム名.ポート名` | 送信側。ポート名は、`define`・`send`・`submit` に渡す名前 |
| `to` | 必須 | `プログラム名.ポート名` | 受信側。ポート名は、`receive`・`tasks` に渡す名前で、`message.port` で分かる |
| `name` | `to` のポート名 | 名前 | 接続の名前。エラーメッセージと `message.name` に現れる。重複させない |
| `kind` | `stream` | `stream`・`task`・`input` | 接続の種類。`submit` で依頼する接続は `task`（[計算をワーカーへ依頼する](TASKS.md)）、受け手の値を計算に入れる接続は `input`（[下](#受け手の値を計算に入れる接続kind-input)） |
| `delivery` | `all` | `all`・`latest` | 全件を届けるか、新しい値を優先するか（[受信が追いつかないとき](DELIVERY.md)） |
| `buffer_slots` | `2` | 1〜4094 | 送信バッファのスロット数（[受信が追いつかないとき](DELIVERY.md#buffer_slotsを増やす)） |
| `axes` | （下） | 名前のリスト | `send`・`submit` で送る配列の、各軸の名前 |
| `units` | （下） | 文字列 | 値の単位。例：`V` |
| `time_unit` | （下） | 文字列 | 時刻の単位。例：`s` |

`name` を省いた接続のポート名が重なるときは、2つ目から `slice_2` のように番号が付きます。

`axes`・`units`・`time_unit` は、受信側へ伝える注記です。

- `publish` では、`define` で登録したものが届きます。`units` と `time_unit` は、接続に書けばそちらが優先されます。
  `axes` は接続に書いても使われません。
- `send`・`submit` では、接続に書いたものが届きます。
- どちらにも無ければ、単位は `"1"`、`send`・`submit` の軸の名前は `axis_0`・`axis_1`・`axis_2` になります。

無次元を明示するときは、数値の `1` ではなく、引用符を付けた文字列の `"1"` と書きます。

### 取り出しの項目

送信側が `define` と `publish` で渡す量から、何を取り出すかを決めます。
使い方と例は[設定で選べること](EXPORT.md#設定で選べること)にあります。

| 項目 | 既定値 | 書ける値 | 意味 |
| --- | --- | --- | --- |
| `every` | `1` | 1以上の整数 | 何ステップごとか。`start` から数える |
| `start` | `0` | 整数 | 最初のステップ |
| `stop` | なし | `start` 以上の整数 | 最後のステップ（含む） |
| `selection` | 全体 | `{名前: 値}`、行の表では `vz > 0 and not x < 10` のような条件も | 格子では軸の範囲、行の表では列の値の範囲（下の表）か[条件](EXPORT.md#条件の書き方) |
| `reduce` | なし | `min`・`max`・`sum`・`mean`、または `{op: 演算, over: [軸, ...]}` | 1つの値、または残りの軸の配列にまとめる |
| `points` | なし | `[[x, y, z], ...]` | 点の座標（格子点の番号、小数も可）。1〜65,536点 |
| `line` | なし | `{from: [...], to: [...], count: N}` | 2点を結ぶ線の上の、両端を含む等間隔のN点。Nは2〜65,536 |
| `columns` | すべての列 | 列の名前のリスト | 行の表の、届ける列と順序 |
| `sample` | `1` | 1以上の整数 | 行の表を、およそN行に1行へ間引く |
| `dtype` | 登録した型 | `float64`・`float32` | 届ける型。行の表の既定は `float64` |
| `trigger` | なし | `max(rho, z=[0, 4]) > 3.0` のような[条件](EXPORT.md#条件の書き方) | 条件が成り立つときだけ取り出す |

`selection` の `{名前: 値}` に書ける値は次のとおりです。`trigger` の `max(rho, z=[0, 4])` の範囲にも、格子の軸と同じ値を書きます。

| 値 | 格子の軸 | 行の表の列 |
| --- | --- | --- |
| `v` | その1点。軸は無くなる | 値が `v` に等しい行 |
| `[low, high]` | `low` から `high` まで（両端を含む） | 値が `low` 以上 `high` 以下の行 |
| `[low, high, stride]` | `low` から `stride` 点おきに、`high` まで | 使えない |
| 負の数 | 末尾から数える（`-1` が末尾の点） | そのままの値 |

格子の軸の値は整数で、登録した格子の範囲に収まっている必要があります。

数値を指数で書くときは、`1.0e+30` のように小数点と符号を付けてください。
`1e30` は、YAMLでは文字列として読まれるので、エラーになります。

次の組み合わせは、エラーになります。

- `points` と `line` を両方書く。どちらかを、`selection`・`reduce`・`columns` と一緒に書く。
- `kind: task` の接続に、この表の項目を書く。
- `send`・`borrow` で送るポートの接続に、この表の項目を書く（`dtype` も含む）。
- 格子に `columns`・`sample` を、行の表に `reduce`・`points`・`line` を書く。

最初の2つは `cotocoa check` で、あとの2つは実行したときに分かります。

### 受け手の値を計算に入れる接続（kind: input）

```yaml
connections:
  - from: model.e0         # 値を与えるプログラムと、provide に書いた名前
    to: simulation.e0      # 値を使うプログラムと、define_input で登録した名前
    kind: input
    every: 10
    ahead: 20
```

| 項目 | 既定値 | 書ける値 | 意味 |
| --- | --- | --- | --- |
| `every` | `1` | 1以上の整数 | 何ステップごとに新しい値にするか。値が変わるのは、`every` の倍数のステップ |
| `ahead` | `0` | 0〜4000 | 何ステップ前に値を尋ねるか |
| `selection` | 全体 | `{軸: 点か [下限, 上限]}` | 格子の値のうち、受け取る[範囲](INPUTS.md#一部の範囲だけを受け取るselection)。間隔と条件の文は書けない |

この3つと、`from`・`to`・`name`・`kind` のほかは書けません。使い方は[受け手の値を計算に入れる](INPUTS.md)にあります。

### 接続を複数書くとき

接続は、いくつでも並べて書けます。組み合わせ方と例は、
[複数の配列・複数の相手とつなぐ](CONNECTIONS.md)で説明しています。決まりは次のとおりです。

- 1つのプログラムは、送信側か受信側のどちらか一方にする。`kind: input` の接続では、`to` のプログラムが送信側、`from` が受信側になる。
- `kind: input` の接続は、1つの `to` につき1本にする。
- `programs` に書いたプログラムは、すべてどれかの接続に含める。
- Taskの接続は、1つの送信ポートにつき宛先を1つにし、`delivery` を `all` にする。
- `delivery: latest` の接続と `trigger` のある接続は、`buffer_slots` を2以上にする。
- `group_size` で複数のワーカーに分けた受信側プログラムには、Taskの接続だけをつなぐ。

## runtime：待ち時間の上限

```yaml
runtime:
  timeout_seconds: 600
```

`timeout_seconds` に正の秒数を書くと、`cotocoa run` はその時間を過ぎたジョブを中断します。
プログラムの書き間違いで「止まったまま進まない」状態になったときに、計算資源を使い続けるのを防げます。
省略した場合と `0` の場合は、時間制限なしです。ただし、全プログラムがContextを開くまでの待ちだけは、600秒で打ち切ります。

詳しい動作は[時間制限を設ける](RUNNING.md#時間制限を設ける)で説明しています。
Slurmのジョブ時間制限とは別のものなので、そちらも設定してください。

## 名前と大きさの上限

| 項目 | 範囲 |
| --- | --- |
| プログラム名・ポート名・接続名・軸名・列名 | 63文字以内。使える文字は英数字・`_`・`-`。先頭は英字か `_` |
| `units`・`time_unit` | 空でない文字列。UTF-8で63バイト以内 |
| プログラムの数 | 2〜64 |
| 接続の数 | 1〜256 |
| 1プログラムの `ranks` | 1〜1,000,000 |
| `buffer_slots` | 1〜4094 |
| 1回に送る配列、1つのフレームの要素数 | 2,147,483,647以下 |
| 行の表の列数、`filters` の数 | 1〜32（Cの定数 `COTOCOA_MAX_COLUMNS`）。`filters` は0でもよい |
| 設定ファイルの大きさ | 1 MiB以下 |

## planの書式

**plan** は、設定ファイルと同じ内容を1行に1項目で書いたテキストです。ライブラリは、この形で設定を読みます。
`cotocoa run` は、YAMLから自動でplanを作ります。

シミュレーションの入力ファイルに設定を持たせたいときは、プログラムがplanを組み立てて、Contextを開くときに渡せます
（[設定を渡す3つの方法](RUNNING.md#設定を渡す3つの方法)）。
YAMLから作られるplanは、`cotocoa plan 設定ファイル --output ファイル` で見られます。

```text
COTOCOA_PLAN 1
timeout 600
program simulation
program viewer
connection slice
from simulation phi
to viewer slice
every 10
select z 16
connection peak
from simulation phi
to viewer peak
reduce max
```

最初の行は必ず `COTOCOA_PLAN 1` です。続けて `program` の行を並べ、その後に接続を書きます。
`connection` の行から、次の `connection` の行の前までが、1つの接続の説明です。
項目の間は空白で区切り、空の行は読み飛ばされます。

| 行 | YAMLの項目 |
| --- | --- |
| `timeout 秒数` | `runtime` の `timeout_seconds` |
| `program 名前 [ranks [group_size]]` | `programs`。`command` は書かない |
| `connection 名前` | `name`。省略できない |
| `from プログラム ポート`・`to プログラム ポート` | `from`・`to`。`.` ではなく空白で区切る |
| `task` | `kind: task` |
| `input` | `kind: input`。続けて書けるのは `every N` と `ahead N`、間隔の無い `select` だけ。`from`・`to` の向きはYAMLと同じ |
| `latest` | `delivery: latest` |
| `slots N` | `buffer_slots` |
| `axes 名前 ...`・`units 文字列`・`time_unit 文字列` | 同じ名前の項目 |
| `every N`・`start N`・`stop N`・`sample N`・`ahead N` | 同じ名前の項目 |
| `dtype float64`・`dtype float32` | `dtype` |
| `select 名前 値` | `selection` の1点 |
| `select 名前 下限 上限 [間隔]` | `selection` の範囲。軸や列ごとに1行 |
| `where 条件` | 条件で書いた `selection`。YAMLと同じ文を1行で書く |
| `reduce 演算 [軸 ...]` | `reduce`。軸は `over` |
| `point x [y [z]]` | `points` の1点。点の数だけ並べる。`line` はこの形に直して書く |
| `columns 名前 ...` | `columns` |
| `trigger 条件` | `trigger`。YAMLと同じ文を1行で書く |
