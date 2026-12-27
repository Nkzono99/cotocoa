# 入力ファイルに書く [export]

[ドキュメント目次](README.md) ｜ 前提：[計算中のデータを取り出す](EXPORT.md)

シミュレーションが、自分の入力ファイル（TOMLなど）の中で接続の設定を受け付けるときの、共通の書式と作り方です。
利用者は、シミュレーションが違っても同じ書き方をします。
シミュレーションは、`[export]` の表をそのままCoToCoAに渡します。設定の検査と、受け手の起動はCoToCoAが行います。

- [書式](#書式)
- [量をどう出すか](#量をどう出すか)
- [シミュレーションに書くこと](#シミュレーションに書くこと)
- [入力ファイルの検査（JSON Schema）](#入力ファイルの検査json-schema)

## 書式

```toml
[export]
timeout_seconds = 600              # 省略すると、いつまでも待つ

[export.programs.viewer]
command = "python viewer.py"       # ジョブの最後のプロセスが、このコマンドに変わる
ranks = 1

[[export.connections]]
from = "phi"                       # 送る量。"simulation.phi" と書いてもよい
to = "viewer.slice"
every = 10
selection = { z = 16 }

[[export.connections]]
from = "particles"
to = "viewer.fast"
selection = "vx > 2 and not z < 4"
sample = 100

[[export.inputs]]                  # 別のプログラムが計算した値を、計算に入れる
from = "viewer.wave"
to = "e0"                          # 受け取る値。"simulation.e0" と書いてもよい
ahead = 10
```

`[[export.connections]]` と `[[export.inputs]]` は、少なくとも1つ書きます。どちらか一方だけでもかまいません。

### programs

`[export.programs.名前]` に、受け手を1つずつ書きます。シミュレーションに値を与えるプログラムも、ここに書きます。
シミュレーション自身は書きません。

| 項目 | 既定値 | 説明 |
| --- | --- | --- |
| `command` | なし | `/bin/sh` に渡すコマンドライン。書くと、ジョブの最後の `ranks` 個のプロセスがこのコマンドに変わる。書かなければ、同じMPIジョブの中で自分で起動する |
| `ranks` | `command` があれば1、なければ起動した数 | プロセス数 |

`command` を書いた受け手が複数あるときは、**名前の順**（バイト順）に並びます。入力ファイルに書いた順は使いません。
ジョブは、シミュレーションの分に受け手の分を足したプロセス数で起動します。

### connections

[設定ファイルの接続](CONFIGURATION.md#connectionsプログラム間の接続)と同じ項目を、同じ意味で書きます。違いは次のとおりです。

- `from` には量の名前だけを書ける。
- `kind` と `axes` は無い。

### inputs

[受け手の値を計算に入れる](INPUTS.md)接続を、`[[export.inputs]]` に書きます。設定ファイルの `kind: input` の接続と同じ意味です。
受け取る値を持たないシミュレーションでは、エラーになります（`provides` を渡している場合）。

| 項目 | 既定値 | 書ける値 | 意味 |
| --- | --- | --- | --- |
| `from` | 必須 | `プログラム名.ポート名` | 値を与えるプログラムと、`provide` に書いた名前 |
| `to` | 必須 | 値の名前 | シミュレーションが受け取る値 |
| `every` | `1` | 1以上の整数 | 何ステップごとに新しい値にするか |
| `ahead` | `0` | 0〜4000 | 何ステップ前に値を尋ねるか |
| `selection` | 全体 | `{x = [10, 50], z = 16}` | 格子の値のうち、受け取る[範囲](INPUTS.md#一部の範囲だけを受け取るselection) |
| `name` | 値の名前 | 名前 | エラーメッセージに出る接続の名前。`connections` の名前とも重ねられない |

### シミュレーションに固有の項目

`[export]` の中にそのシミュレーションだけの項目を置くときは、シミュレーションの名前の副表（`[export.simulation]`、
接続の中なら `simulation = {...}`）に入れます。
共通の項目が後で増えても、名前がぶつかりません。CoToCoAは、知らない項目をエラーにします。

## 量をどう出すか

量の名前は、シミュレーションが決めます。出力ファイルにある量なら、同じ名前と同じ値にすると、利用者が迷いません。
次の点だけは、どのシミュレーションでもそろえます。

| もの | 決まり |
| --- | --- |
| 単位 | 出力ファイルと同じ値を渡し、単位を `units` と `time_unit` に入れる。行の表の列の単位は、シミュレーションの文書に書く |
| `step` | シミュレーションが数えるステップ（バッチごとに進むならバッチ）の番号。0は初期状態 |
| `time` | そのステップの時刻。単位は `time_unit` |
| 格子の軸 | 位置は格子点の番号。0から数える |
| 行の表の座標 | 列 `x`・`y`・`z`。長さの単位は出力ファイルと同じ |

再開した計算では、`step` を前の計算から続けて数え、前の計算が渡し終えた状態は渡しません。

格子でないデータは、[行の表](EXPORT.md#粒子のような行の表)にします。
三角形や四面体は、1つを1行にし、頂点の座標をその行に持たせます。
`selection` でどの行を選んでも、つながりを別に受け取らずに描けます。

| データ | 列 |
| --- | --- |
| 三角形 | `id`、重心 `x`・`y`・`z`、`area`、頂点 `x1`・`y1`・`z1`・`x2`・…・`z3`、値 |
| 四面体 | `id`、重心 `x`・`y`・`z`、`volume`、頂点 `x1`・`y1`・`z1`・`x2`・…・`z4`、値 |

`id` は要素の番号で、識別列にします。
行の表には `reduce` も `trigger` も使えません。要素の番号を軸にした1次元の格子としても登録しておくと、合計や最大値を取り出せます。

形の変わらないデータでは、頂点を1回だけ送り、毎ステップは値だけを送る設定も使われます。
形を持つ行の表を、値の格子より先に `publish` してください。
受け手が `ctx.receive()` を使うと、接続が違うものは送った順に届くとは限りません。送った順に受け取るには、[`App`](APP.md)で書きます。

## シミュレーションに書くこと

順序は次のとおりです。`[export]` が無い計算では、どれも呼びません。

1. 入力ファイルを読む。これはMPIを初期化する前に済ませる。
2. `[export]` の表を読ませる。間違いがあれば、メッセージを表示して止まる。
3. 受け手を起動する。受け手になるプロセスは、ここから戻らない。
4. Contextを開き、以後の通信には、返されたコミュニケータを使う。
5. 量を登録し、ステップごとに渡す（[シミュレーションに書くこと](EXPORT.md#シミュレーションに書くこと)）。
6. 別のプログラムから値を受け取るなら、`define_input` で登録し、毎ステップ `input` を呼ぶ（[受け手の値を計算に入れる](INPUTS.md#シミュレーションに書くこと)）。

### C・C++

表は、JSONの文にして渡します。TOMLを読むライブラリの多くは、表をJSONに書き出せます。

```c
const char *provides =
    "grid phi x y z\n"                  /* 格子：名前と軸 */
    "rows particles x y z vx id\n"      /* 行の表：名前と列 */
    "input e0\n"                        /* 別のプログラムから受け取れる値：名前 */
    "input rho_ext x y z\n";            /* 格子の値なら、軸も書ける */
cotocoa_export *table;

if (cotocoa_export_read("simulation", json, provides, &table, &error) ||
    cotocoa_export_launch(table, &error)) cotocoa_export_stop(&error);
MPI_Init(&argc, &argv);
if (cotocoa_open("simulation", cotocoa_export_plan(table), &ctx, &error)) cotocoa_abort(ctx, &error);
cotocoa_export_release(table);
```

| 関数 | 用途 |
| --- | --- |
| `cotocoa_export_read(program, settings, provides, &table, &error)` | 表を読んで検査する。MPIの関数は呼ばないので、入力を確かめるだけの起動でも使える |
| `cotocoa_export_launch(table, &error)` | `command` のある受け手を起動する。`MPI_Init` より前に、全プロセスで呼ぶ |
| `cotocoa_export_plan(table)` | `cotocoa_open` に渡すテキスト。`release` まで使える |
| `cotocoa_export_ranks(table)` | 起動する受け手が使うプロセス数の合計 |
| `cotocoa_export_release(table)` | 手放す |
| `cotocoa_export_stop(&error)` | 上の2つのエラーを表示して、プログラムを終える |

`read` と `launch` のエラーは、全プロセスに同じものが返ります。
先に終わったプロセスを見て、起動コマンドがジョブ全体を止めることがあるので、表示するプロセスを選ぶだけでは、メッセージが失われます。
`cotocoa_export_stop` は、rank 0が表示し終えるのを、ほかのプロセスが待ちます。

`provides` は、送れる量と、受け取れる値（`define_input` で登録するもの）の一覧です。
渡すと、量・軸・列・値の名前の間違いが、MPIを始める前に分かります。
`input` の行には、`define_input` に渡す軸の名前も書けます。書くと、`selection` の軸の名前の間違いも、ここで分かります。

`NULL` にすると、量の名前は登録するときに、受け取る値の名前は最初に `input` を呼ぶときに調べます。
`input` を呼ばないシミュレーションでは、`[[export.inputs]]` を書いても計算がそのまま進んでしまうので、受け取る値が無いときも `provides` を渡してください。

エラーメッセージは、どの接続のことかを含みます。

```text
[export] connection 2 (rho -> viewer.slice): the simulation has no quantity rho; it has phi, particles
```

### Fortran（toml-f）

[toml-f](https://github.com/toml-f/toml-f)で入力を読むシミュレーションは、`cotocoa_toml` モジュールを使えます。

```fortran
use cotocoa
use cotocoa_toml, only: ctca_read_export

type(ctca_export) :: table
type(ctca_status) :: status

call ctca_read_export(document, 'simulation', provides, table, status)   ! document は toml_table
if (status%code /= 0) call ctca_export_stop(status)
if (table%given()) then
  call ctca_export_launch(table)
  call MPI_Init(ierr)
  call ctx%open('simulation', plan=table%plan())
end if
```

`ctca_read_export` は、読んだ `[export]` を `document` から取り除きます。後で「知らない項目」を調べるときに、残っていません。

このモジュールは、fpmで使うと一緒にビルドされます。
CMakeでビルドするライブラリには入らないので、[src/cotocoa_toml_mod.f90](../src/cotocoa_toml_mod.f90)を自分のソースに加えてください。
別の方法で読むときは、JSONの文を作って `table%read(program, json, provides, status)` を呼びます。

### 計算に時間がかかる列

行の表の列のうち、求めるのに時間がかかるものは、要るときだけ計算できます。
`wants` の後に `cotocoa_rows_needs`（Fortranは `ctx%rows_needs`）を呼ぶと、そのステップでその列を読む接続があるかが分かります。
読む接続が無ければ、列の値は何でもよく、Cでは `data` を `NULL` にできます。

```fortran
if (ctx%wants('surface', step)) then
  if (ctx%rows_needs('surface', 5)) call compute_potential(potential)    ! 5番目の列
  call ctx%rows_begin('surface', step, columns)
  ...
```

### MPIを使わないビルド

MPIのないビルドも持つシミュレーションは、fpmの依存にCoToCoAを加えたままにできます。
`mpi.h` が見つからないコンパイラでは、設定を読む部分だけがコンパイルされます。
`cotocoa_table` モジュールと `cotocoa_toml` モジュールは、MPIなしでも使えます。
`cotocoa` モジュールを使う部分は、`#ifdef` などで外してください。

## 入力ファイルの検査（JSON Schema）

[schema/export.schema.json](../schema/export.schema.json)に、`[export]` の表のJSON Schemaがあります。
エディタの補完や、実行前の検査に使えます。

自分の入力ファイルのschema（draft 7、または2020-12）には、`$defs` を写して `#/$defs/export` を参照し、次のものを書き足します。

- `export_connection` の `from`：量の名前の候補
- `export_input` の `to`：受け取る値の名前の候補。受け取る値が無ければ、`export` から `inputs` を外し、`connections` を必須にする
- `export` の `properties`：固有の項目があれば、その副表

名前の食い違いや条件の文の誤りなど、schemaで表せないものは、`cotocoa_export_read` が見つけます。
