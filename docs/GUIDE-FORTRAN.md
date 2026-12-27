# Fortranから使う

[ドキュメント目次](README.md) ｜ ほかの言語：[C](GUIDE-C.md)・[Python](GUIDE-PYTHON.md)

Fortranのプログラムから配列を渡す方法と、受け取る方法を説明します。
[チュートリアル](TUTORIAL.md)を済ませ、[計算中のデータを取り出す](EXPORT.md)に目を通していることを前提にします。

このページの例は、[C](GUIDE-C.md)・[Python](GUIDE-PYTHON.md)のガイドと同じ構成です。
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

### 送信側（simulation.f90）

```fortran
program simulation
  use iso_c_binding, only: c_double, c_int64_t
  use mpi
  use cotocoa
  implicit none
  type(ctca_context) :: ctx
  real(c_double) :: potential(16, 8)
  integer(c_int64_t) :: grid(2), first(2), owned(2), step
  integer :: rank, ranks, ierr

  call ctx%open('simulation')
  call MPI_Comm_rank(ctx%comm(), rank, ierr)
  call MPI_Comm_size(ctx%comm(), ranks, ierr)

  grid  = [16*ranks, 8]      ! 全体の格子
  first = [16*rank, 0]       ! このプロセスの担当分の先頭（0始まり）
  owned = [16, 8]            ! 担当分の大きさ
  call ctx%define('potential', grid, first, owned, axes=['x', 'y'], units='V', time_unit='s')

  do step = 1, 5
    ! ここで本来の計算を行う。この例では step + 0.1*rank で埋める。
    potential = step + 0.1_c_double*rank

    if (ctx%wants('potential', step)) then
      call ctx%publish('potential', potential, step, time=0.5_c_double*step, offset=first)
    end if
  end do

  call ctx%close()
end program simulation
```

### 受信側（analysis.f90）

```fortran
program analysis
  use iso_c_binding, only: c_double, c_int64_t
  use cotocoa
  implicit none
  type(ctca_context) :: ctx
  type(ctca_message) :: message
  real(c_double), allocatable :: potential(:, :), peak(:)
  logical :: has_message

  call ctx%open('analysis')

  do
    call ctx%receive('*', message, has_message)
    if (.not. has_message) exit

    select case (trim(message%port()))
    case ('potential')
      call message%copy_to(potential)
      print '(a,i0,a,i0,a,i0,a,f0.3)', 'step=', message%step(), &
            ' shape=', size(potential, 1), 'x', size(potential, 2), &
            ' mean=', sum(potential)/size(potential)
    case ('peak')
      call message%copy_to(peak)
      print '(a,i0,a,f0.3)', 'step=', message%step(), ' peak=', peak(1)
    end select

    call message%complete()
  end do

  call ctx%close()
end program analysis
```

### 実行する

次のようにファイルを置き、[ビルド](#ビルドする)してから実行します。

```text
my_coupling/
  CMakeLists.txt
  simulation.f90
  analysis.f90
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

## 型の対応

`use cotocoa` で、次の型が使えるようになります。
型名は `ctca_` で始まりますが、従来APIの `ctca` モジュールとは別のものです。

| 型 | 用途 |
| --- | --- |
| `type(ctca_context)` | Context。CoToCoAへの参加を表す |
| `type(ctca_message)` | 受信したメッセージ |
| `type(ctca_column)`・`type(ctca_row_filter)` | [行の表](EXPORT.md#粒子のような行の表)の列と、行を選ぶ条件 |
| `type(ctca_ticket)` | 送ったものの完了を確認する控え（[Task](TASKS.md)・[borrow](BORROW.md)で使う） |
| `type(ctca_assembler)` | 分割された配列をまとめる道具（[Assembler](ASSEMBLY.md)） |
| `type(ctca_status)` | エラー情報を受け取るための型 |

配列と引数の型は、`iso_c_binding` のkindで宣言します。

| 配列の要素 | `define` の `dtype` | Fortranの宣言 |
| --- | --- | --- |
| `float64` | `COTOCOA_FLOAT64`（既定） | `real(c_double)` |
| `float32` | `COTOCOA_FLOAT32` | `real(c_float)` |
| `int32` | `COTOCOA_INT32` | `integer(c_int32_t)` |

| 引数 | 型 |
| --- | --- |
| `step`・`offset`、格子の大きさ | `integer(c_int64_t)` |
| `time` | `real(c_double)` |

既存のプログラムの配列宣言を書き換える必要はありません。
`double precision` や `real(8)` で宣言した配列は、一般的なコンパイラでは `real(c_double)` と同じ種別なので、そのまま渡せます。
同じように、`real`（単精度）は `real(c_float)`、通常の `integer` は `integer(c_int32_t)` として渡せます。
種別が合わない場合は、コンパイル時に「一致する手続きがない」というエラーになります。

`step` に通常の整数変数を渡すときは、`int(step, c_int64_t)` で変換します。
定数は `10_c_int64_t` のように書きます。

## 渡す：define・wants・publish

```fortran
call ctx%define(name, global_shape, offset, shape [, dtype] [, axes] [, units] [, time_unit] [, status])
wanted = ctx%wants(name, step [, status])
call ctx%publish(name, array, step [, time] [, offset] [, status])
```

`define` の引数：

| 引数 | 必須 | 意味 |
| --- | --- | --- |
| `name` | 必須 | 量の名前（送信ポート名） |
| `global_shape` | 必須 | 全体の格子の大きさ。1〜3要素 |
| `offset`・`shape` | 必須 | このプロセスの担当分の先頭（**0始まり**）と大きさ。袖領域は含めない |
| `dtype` | 省略可 | 要素の型。省略時は `COTOCOA_FLOAT64` |
| `axes` | 省略可 | 軸の名前。省略時は `x`・`y`・`z`。長さの違う名前は `['x    ', 'theta']` のように空白で揃える |
| `units`・`time_unit` | 省略可 | 値の単位と時刻の単位 |

`publish` の引数：

| 引数 | 必須 | 意味 |
| --- | --- | --- |
| `name` | 必須 | `define` に渡した名前 |
| `array` | 必須 | 担当分を含む配列。型と次元数は `define` と同じにする |
| `step` | 必須 | ステップ番号。設定の `every` などは、この番号で決まる |
| `time` | 省略可 | 物理時刻。省略すると「時刻なし」として届く |
| `offset` | 省略可 | **渡す配列の先頭の要素**が、全体の格子のどの点か（0始まり）。省略時はすべて0 |

袖領域のある配列は、2通りの渡し方があります。

```fortran
real(c_double) :: phi(0:nx+1, 0:ny+1, 0:nz+1)      ! 担当分は phi(1:nx, 1:ny, 1:nz)

call ctx%publish('phi', phi(1:nx, 1:ny, 1:nz), step, offset=first)    ! 担当分だけを渡す
call ctx%publish('phi', phi, step, offset=first - 1)                  ! 袖ごと渡す
```

どちらも配列全体のコピーは起きません。
構造体や多成分の配列の1つの成分（`field(1, :, :, :)` など）も、そのまま渡せます。
配列の下限は関係なく、渡した配列の大きさと `offset` だけが使われます。

`needed`（必要な範囲だけを計算する）と、粒子を渡す `define_rows`・`rows_begin`・`rows_scan`・`publish_rows` は、
[計算中のデータを取り出す](EXPORT.md)で説明しています。

## 送る：send

登録をせずに、各プロセスの配列をそのまま送ります。
受信側には、プロセスごとに別々のメッセージとして届きます（[届き方](CONCEPTS.md#sendで送った配列の届き方)）。

```fortran
call ctx%send(name, array, step [, time] [, offset] [, global_shape] [, status])
```

| 引数 | 必須 | 意味 |
| --- | --- | --- |
| `name` | 必須 | 自分の送信ポート名。`define` していない名前にする |
| `array` | 必須 | 送る配列（1〜3次元）。型と形は、呼ぶたびに変わってよい。要素が0個の配列は送れない |
| `step` | 必須 | この配列に付ける番号。受信側へそのまま伝わる |
| `time` | 省略可 | 物理時刻 |
| `offset` | 省略可 | 全体領域の中での開始位置。**0始まり**。省略時はすべて0 |
| `global_shape` | 省略可 | 全体領域の大きさ。受信側へ伝える情報で、渡すと配列がはみ出していないか確かめられる |

`publish` も `send` も、必要な部分をコピーしてから戻ります。戻った後は、配列を書き換えたり解放したりできます。
送信バッファがいっぱいのときは、受信側の完了通知を待ちます（[しくみ](CONCEPTS.md#1回の受け渡しで起きること)）。

渡したものがすべて受信側で処理されるまで待ちたいときは、`call ctx%flush()` を呼びます。
`ctx%close()` も、同じように待ってから終了します。
`publish` を使うときの注意は、[渡したものが処理されるまで待つ](DELIVERY.md#渡したものが処理されるまで待つ)にあります。

## 受信する

```fortran
call ctx%receive(name, message, has_message [, status])
```

| 引数 | 意味 |
| --- | --- |
| `name` | 自分の受信ポート名。入力ポートが複数ある場合は `'*'`（[複数の配列を受け取る](CONNECTIONS.md)） |
| `message` | 届いたメッセージが入る |
| `has_message` | メッセージが届けば真。すべての送信側が終了して、もう届くものがなければ偽 |

`receive` は、メッセージが届くか、終端になるまで待ちます。

### 配列を取り出す

```fortran
real(c_double), allocatable :: potential(:, :)
call message%copy_to(potential)
```

`copy_to` には、届いた配列と同じ型・同じ次元数の `allocatable` 配列を渡します。
次元数は、`selection` で断面にすると1つ減り、`reduce` で1つの値にすると1次元（要素1個）になります。
届く形が分からないときは、`message%ndim()` と `message%dtype()` で調べられます。

配列は届いた形で自動的に割り付けられ、内容がコピーされます。
コピーした配列は、完了通知の後も、Contextを閉じた後も使えます。

### 付随情報を取り出す

| 呼び出し | 戻り値の型 | 内容 |
| --- | --- | --- |
| `message%step()` | `integer(c_int64_t)` | ステップ番号 |
| `message%has_time()`・`message%time()` | `logical`・`real(c_double)` | 時刻が付いているか、その値 |
| `message%port()`・`message%source()`・`message%source_port()` | `character(len=64)` | 受信ポート名、送信側のプログラム名とポート名 |
| `message%reduce()` | `character(len=64)` | 設定の `reduce` のまとめ方（`max` など）。無ければ空白 |
| `message%shape()`・`message%axes()` | `integer(c_int64_t)` の配列・`character(len=64)` の配列 | 届いた配列の形と、各軸の名前 |
| `message%positions(axis)` | `real(c_double)` の配列 | `publish` で届いた配列が、登録した格子の第 `axis` 軸（1始まり）のどの点か（0始まりの番号）。まとめた軸では要素が0個。[値を求めるメッセージ](INPUTS.md)では、求められている点 |
| `message%grid_shape()`・`message%grid_axes()` | 配列 | 登録した格子の大きさと、軸の名前 |
| `message%columns()`・`message%ids()` | `character(len=64)` の配列・`integer(c_int64_t)` の配列 | 行の表の列の名前と、識別列の値 |
| `message%source_rank()`・`message%offset()` | `integer`・`integer(c_int64_t)` の配列 | `send` で届いた配列の、送信元のプロセス番号と開始位置（0始まり） |

文字列は後ろが空白で埋まっているので、比較するときは `trim(message%port())` とします。
すべての項目は[リファレンス](REFERENCE.md#メッセージに付く情報)にあります。

### 完了を通知する

```fortran
call message%complete()
```

処理が終わったら、必ず `complete` を呼びます。次の `receive` は、その後に呼んでください。
`complete` を呼ぶまで、送信側の送信バッファは空きません。

## 既存のMPIプログラムへ組み込む

すでにMPIで並列化されているプログラムに組み込むときは、次の4点を変更します。

1. **Contextを開く。**
   `MPI_Init` の直後で `call ctx%open('プログラム名')` を呼びます。
   `MPI_Init` を呼ばずに `ctx%open` だけでも構いません。その場合は `ctx%open` がMPIを初期化します。
2. **`MPI_COMM_WORLD` を `ctx%comm()` に置き換える。**
   `MPI_COMM_WORLD` には相手のプログラムも含まれるため、そのまま使うと通信が止まります
   （[理由](CONCEPTS.md#自分の計算には-ctxcomm-を使う)）。
   `ctx%comm()` は整数のコミュニケータを返すので、`use mpi` の手続きにそのまま渡せます。
3. **受け渡しを追加する。**
   送信側なら、初期化の後に `ctx%define` を、時間ステップのループの中に `ctx%wants` と `ctx%publish` を追加します。
   受信側なら受信ループを追加します。
4. **Contextを閉じる。**
   最後に `call ctx%close()` を呼びます。
   自分で `MPI_Init` を呼んでいる場合は、その後でこれまでどおり `MPI_Finalize` を呼びます。
   `ctx%open` がMPIを初期化した場合は、`ctx%close` が `MPI_Finalize` まで行います。

`use mpi_f08` を使っている場合は、`comm%MPI_VAL = ctx%comm()` として `type(MPI_Comm)` へ変換します。

### 連携しない実行も残す

`ctx%open` は、相手のプログラムと一緒に起動されたときだけ使えます。
`mpiexec -n 4 ./simulation` のように単独で起動すると、`ctx%open` がエラーになります。

同じプログラムを連携なしでも実行したい場合は、連携するときだけ `ctx%open` を呼び、
使うコミュニケータを変数に入れておきます。
`cotocoa run` で起動されたかどうかは、環境変数 `COTOCOA_PLAN` で分かります。

```fortran
integer :: comm, length, ierr
logical :: coupled

call MPI_Init(ierr)
call get_environment_variable('COTOCOA_PLAN', length=length)
coupled = length > 0          ! cotocoa run から起動された
if (coupled) then
  call ctx%open('simulation')
  comm = ctx%comm()
else
  comm = MPI_COMM_WORLD
end if

! 以降の計算では、MPI_COMM_WORLD の代わりに comm を使う。
! 受け渡しは、連携するときだけ行う： if (coupled) then ... call ctx%publish(...)

if (coupled) call ctx%close()
call MPI_Finalize(ierr)
```

連携しないときは、これまでどおり `mpiexec` などで単独で起動できます。

逆に、`cotocoa run` を使わず、シミュレーションの側から連携を始めることもできます。
設定をプログラムが持つ方法と、相手のプログラムを自分で起動する方法は、
[設定を渡す3つの方法](RUNNING.md#設定を渡す3つの方法)にあります。

## エラー処理

各手続きの `status` を省略すると、エラーが起きたときにメッセージを標準エラー出力へ表示し、ジョブ全体を中断します。
多くの場合は、この動作で十分です。

エラーを自分で処理したいときは、`type(ctca_status)` の変数を渡します。

```fortran
type(ctca_status) :: status

call ctx%flush(status=status)
if (status%code < 0) then
  print *, trim(status%message)
  call MPI_Abort(ctx%comm(), 1, ierr)
end if
```

`status%code` は、0が成功、負の値がエラーです。`receive` が終端に達したときは1になります。

続行できないエラー（ほかのプログラムと設定が合わない、完了通知を待つ時間の制限を超えた、など）では、
`status` を渡していてもジョブを中断します。

## 手続き一覧

| 呼び出し | 用途 |
| --- | --- |
| `ctx%open(name [, plan] [, status])` | Contextを開く。`plan` は、[プログラムが設定を持つ](RUNNING.md#プログラムが設定を持つ)ときに渡す |
| `ctx%close([status])` | Contextを閉じる。送信側では、渡したものの完了を待つ |
| `ctx%comm()` | 自分のプログラム（Taskの受信側では自分のグループ）のコミュニケータ |
| `ctx%waited()` | このContextの呼び出しの中で、相手を待った時間の合計（秒） |
| `ctx%define(name, global_shape, offset, shape [, dtype] [, axes] [, units] [, time_unit] [, status])` | 格子の量を登録する |
| `ctx%wants(name, step [, status])` | このステップにその量が要るか |
| `ctx%needed(name, offset, shape [, status])` | `publish` が読む範囲。`offset` と `shape` は3要素で、要る点が無ければ `shape` が0 |
| `ctx%publish(name, array, step [, time] [, offset] [, status])` | 登録した量を渡す |
| `ctx%define_rows(name, columns [, id_column] [, time_unit] [, status])` | 行の表を登録する。`id_column` は識別列の番号（1始まり） |
| `ctx%rows_needs(name, column [, status])` | このステップでその列（1始まり）を読む接続があるか。求めるのに[時間がかかる列](EXPORT-TABLE.md#計算に時間がかかる列)のため |
| `ctx%rows_begin(name, step, columns [, filters] [, lanes] [, status])` | このステップの列の場所を伝える |
| `ctx%rows_scan(name, lane, first, count [, status])` | `first` 行目（1始まり）から `count` 行を選ぶ。`lane` は0始まり |
| `ctx%publish_rows(name, step [, time] [, status])` | 選んだ行を渡す |
| `ctca_column_of(array [, scale])` | 1次元配列を列として表す。配列には `target` 属性が要る |
| `ctx%send(name, array, step [, time] [, offset] [, global_shape] [, status])` | 各プロセスの配列を送る |
| `ctx%borrow(name, array, ticket [, step] [, time] [, offset] [, global_shape] [, status])` | [コピーせずに送る](BORROW.md) |
| `ctx%submit(name, array, ticket [, step] [, time] [, offset] [, global_shape] [, status])` | [Task](TASKS.md)を依頼する |
| `ctx%submit_borrow(name, array, ticket [, step] [, time] [, offset] [, global_shape] [, status])` | Taskを[コピーせずに依頼する](BORROW.md) |
| `ctx%flush([status])` | 渡したものがすべて完了するまで待つ |
| `ctx%define_input(name, global_shape, offset, shape [, dtype] [, axes] [, units] [, time_unit] [, status])` | [受け手からもらう値](INPUTS.md)を登録する |
| `ctx%input_range(name, offset, shape [, status])` | 値が来る[範囲](INPUTS.md#値が来る範囲を調べるinput_range)。`offset` と `shape` は3要素で、与えるプログラムが無ければ `shape` が0 |
| `ctx%input(name, values, given, step [, time] [, time_step] [, status])` | このステップの値を `values` に受け取る |
| `message%reply(values [, status])` | 種類が `COTOCOA_INPUT` のメッセージに、[求められた値](INPUTS.md)を答える |
| `ctx%receive(name, message, has_message [, status])` | メッセージを受け取る |
| `ctx%next_task(name, message, has_task [, status])` | [Task](TASKS.md)を受け取る |
| `message%copy_to(array [, status])` | 配列を取り出す |
| `message%complete([status])` | 完了を通知する |
| `ticket%test([status])`・`ticket%wait([status])`・`ticket%release()` | 完了したか調べる・完了を待つ・控えを手放す |
| `assembler%open`・`push`・`finish`・`close` | [分割された配列をまとめる](ASSEMBLY.md) |
| `ctca_read_export(document, program, provides, table, status)`・`ctca_export_launch(table [, status])`・`ctca_export_stop(status)` | [入力ファイルの `[export]`](EXPORT-TABLE.md)を読む（`cotocoa_toml` モジュール）・受け手を起動する・エラーを表示して終わる |
| `ctca_launch_rank()`・`ctca_launch_size()`・`ctca_launch(command [, status])` | [相手のプログラムを自分で起動する](RUNNING.md#1つの実行ファイルから起動する) |

`submit`・`borrow`・`submit_borrow` では `step` を省略でき、省略時は0になります。

`type(ctca_context)`・`type(ctca_message)`・`type(ctca_assembler)` の変数は、代入でコピーしないでください。
`type(ctca_ticket)` は代入でき、代入先と代入元が同じ控えを共有します。

## ビルドする

[インストール](INSTALL.md#自分のプロジェクトから使う)したCoToCoAを使う `CMakeLists.txt` の例です。

```cmake
cmake_minimum_required(VERSION 3.16)
project(my_coupling LANGUAGES C Fortran)
find_package(cotocoa 0.4 REQUIRED COMPONENTS Fortran)

add_executable(simulation simulation.f90)
target_link_libraries(simulation PRIVATE cotocoa::cotocoa_fortran)

add_executable(analysis analysis.f90)
target_link_libraries(analysis PRIVATE cotocoa::cotocoa_fortran)
```

```sh
cmake -S . -B build \
  -DCMAKE_C_COMPILER=mpicc -DCMAKE_Fortran_COMPILER=mpifort \
  -DCMAKE_PREFIX_PATH="$HOME/.local/cotocoa"
cmake --build build
```

コンパイラは、CoToCoAをビルドしたときと同じものを指定します。
CMakeを使わない場合（Makefileなど）のオプションは、[インストール](INSTALL.md#cやfortranのプログラムをビルドできるようにする)にあります。

## 次に読むもの

- 断面、範囲、粒子などを取り出す → [計算中のデータを取り出す](EXPORT.md)
- 複数の相手とつなぐ → [複数の配列・複数の相手とつなぐ](CONNECTIONS.md)
- 独立した計算をワーカーへ割り振る → [計算をワーカーへ依頼する](TASKS.md)
- 止まった・エラーが出た → [困ったとき](TROUBLESHOOTING.md)
