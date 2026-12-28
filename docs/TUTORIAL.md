# チュートリアル：計算中の断面を画像にする

[ドキュメント目次](README.md) ｜ 前：[インストール](INSTALL.md) ｜ 次：[計算中のデータを取り出す](EXPORT.md)

小さな熱伝導のシミュレーションに、計算中の可視化を付けます。
読み終えると、次のことが分かります。

- シミュレーションに何を書き足すか
- 設定ファイル（YAML）に何を書くか
- Pythonの受け手をどう書くか
- 設定だけを変えて、別のものを取り出すにはどうするか

[インストール](INSTALL.md)を終え、CoToCoAのリポジトリの直下に `build/` と `.venv/` がある状態から始めます。

## この例で動かすもの

2プロセスで動くシミュレーションが、60×40×20 の格子の温度を計算します。
領域はz方向に2分割され、各プロセスが10層ずつ持っています。
1プロセスの受け手が、20ステップごとに断面の画像を書き、最大値を表示します。

```text
                    one MPI job (3 processes)

  simulation rank 0  (z =  0.. 9) ---+
                                     +---->  viewer rank 0
  simulation rank 1  (z = 10..19) ---+         slice_0020.png, slice_0040.png, ...
                                               the maximum of the whole grid
```

作業用のディレクトリを作り、これから説明する3つのファイルを置きます。

```text
my_heat/
  heat.f90        <- シミュレーション
  viewer.py       <- 受け手
  cotocoa.yaml    <- 設定
```

同じファイルは [examples/export](../examples/export/README.md) にもあります。

## 1. シミュレーション（heat.f90）

`!>>` の付いた行が、CoToCoAのために書き足す部分です。
ほかは、領域分割をした普通のMPIプログラムです。

```fortran
program heat
  use iso_c_binding, only: c_double, c_int64_t
  use mpi
  use cotocoa                                              !>>
  implicit none
  integer, parameter :: nx = 60, ny = 40, nz = 10          ! 1プロセスの担当分
  type(ctca_context) :: ctx                                !>>
  integer(c_int64_t) :: step, grid(3), first(3), owned(3)  !>>
  real(c_double) :: t(nx, ny, 0:nz+1)                      ! 温度。zの両端に袖領域が1層ずつある
  integer :: comm, rank, ranks, below, above, ierr, k

  call ctx%open('simulation')                              !>>
  comm = ctx%comm()                                        !>> MPI_COMM_WORLD の代わりに使う
  call MPI_Comm_rank(comm, rank, ierr)
  call MPI_Comm_size(comm, ranks, ierr)
  below = merge(rank - 1, MPI_PROC_NULL, rank > 0)
  above = merge(rank + 1, MPI_PROC_NULL, rank < ranks - 1)

  grid  = [nx, ny, nz*ranks]                               !>> 全体の格子
  first = [0, 0, nz*rank]                                  !>> 担当分の先頭の格子点（0始まり）
  owned = [nx, ny, nz]                                     !>> 担当分の大きさ
  call ctx%define('temperature', grid, first, owned, axes=['x', 'y', 'z'], units='K')  !>>

  t = 0
  do k = 1, nz                                             ! 中央に熱い塊を置く
    if (abs(nz*rank + k - 1 - 10) <= 3) t(15:30, 10:20, k) = 100
  end do

  do step = 1, 200
    call MPI_Sendrecv(t(:, :, nz), nx*ny, MPI_DOUBLE_PRECISION, above, 0, &
                      t(:, :, 0), nx*ny, MPI_DOUBLE_PRECISION, below, 0, comm, MPI_STATUS_IGNORE, ierr)
    call MPI_Sendrecv(t(:, :, 1), nx*ny, MPI_DOUBLE_PRECISION, below, 1, &
                      t(:, :, nz+1), nx*ny, MPI_DOUBLE_PRECISION, above, 1, comm, MPI_STATUS_IGNORE, ierr)
    t(2:nx-1, 2:ny-1, 1:nz) = t(2:nx-1, 2:ny-1, 1:nz) + 0.1_c_double * ( &
        t(1:nx-2, 2:ny-1, 1:nz) + t(3:nx, 2:ny-1, 1:nz) + t(2:nx-1, 1:ny-2, 1:nz) + t(2:nx-1, 3:ny, 1:nz) &
        + t(2:nx-1, 2:ny-1, 0:nz-1) + t(2:nx-1, 2:ny-1, 2:nz+1) - 6*t(2:nx-1, 2:ny-1, 1:nz))

    if (ctx%wants('temperature', step)) then                         !>>
      call ctx%publish('temperature', t(:, :, 1:nz), step, offset=first)  !>>
    end if                                                           !>>
  end do

  call ctx%close()                                         !>>
end program heat
```

書き足したのは、次の4つです。

**開く（open）。** `ctx%open` に自分のプログラム名を渡します。この名前は設定ファイルにも書きます。
MPIの初期化がまだなら、`ctx%open` が行います。
以降のMPI通信には、`MPI_COMM_WORLD` の代わりに `ctx%comm()` を使います。
`MPI_COMM_WORLD` には受け手のプロセスも入っているためです。

**登録する（define）。** 最初に1回、量の名前と、全体の格子、このプロセスの担当分を伝えます。
担当分の位置は**0始まり**の格子点番号で書き、袖領域は含めません。
登録した量の名前を **ポート** と呼びます。

**渡す（wants と publish）。** 毎ステップ、まず `wants` で「このステップに、この量が要るか」を尋ねます。
答えが真のときだけ `publish` で配列を渡します。
どのステップに何が要るかは設定ファイルで決まるので、コードには書きません。

**閉じる（close）。** 渡したものを受け手がすべて受け取るのを待って、終了します。

## 2. 受け手（viewer.py）

```python
import cotocoa
import matplotlib.pyplot as plt

app = cotocoa.App("viewer")


@app.each("slice")
def draw(frame):
    plt.imsave(f"slice_{frame.step:04d}.png", frame.array.T, origin="lower")


@app.each("peak")
def show(frame):
    print(frame.step, frame.array[0])


app.run()
```

`cotocoa.App` に自分のプログラム名を渡し、届いたものをどう処理するかを関数に書いて登録します。
`@app.each("slice")` を付けた関数は、`slice` という入口に配列が届くたびに呼ばれます。
入口の名前と、そこへ何が届くかは、次の設定ファイルで決めます。
`frame.array` が届いた配列（NumPy配列）、`frame.step` がステップ番号です。

`app.run()` が受け取りを始めます。シミュレーションが終了し、届いたものをすべて処理すると戻ります。

画像を書くためにMatplotlibを使います。CoToCoAの仮想環境に入れておきます。

```sh
source /path/to/cotocoa/.venv/bin/activate
pip install matplotlib
```

## 3. 設定ファイル（cotocoa.yaml）

```yaml
programs:
  simulation:
    command: ["./heat"]
    ranks: 2
  viewer:
    command: ["python", "viewer.py"]
    ranks: 1
connections:
  - from: simulation.temperature
    to: viewer.slice
    every: 20
    selection: {z: 10}
  - from: simulation.temperature
    to: viewer.peak
    every: 20
    reduce: max
```

**`programs`** には、動かすプログラムを書きます。
`simulation` と `viewer` は、それぞれのコードで開くときに使った名前です。
`command` は起動するコマンド、`ranks` はMPIプロセス数です。

**`connections`** には、プログラムをつなぐ線を書きます。
`from: simulation.temperature` は、`simulation` が `temperature` という名前で登録した量です。
`to: viewer.slice` は、`viewer` の `slice` という名前の入口です。
残りの項目が、取り出すものを決めます。

| 項目 | この例の値 | 意味 |
| --- | --- | --- |
| `every` | `20` | 20ステップに1回 |
| `selection` | `{z: 10}` | z = 10 の断面（格子点番号、0始まり） |
| `reduce` | `max` | 全体の最大値 |

配列の型や形は書きません。シミュレーションの登録から決まります。

`to` に書く入口と、`viewer.py` で登録した関数は、過不足なくそろえます。
食い違っていると、最初のステップを待たずに、その名前を表示して止まります。

## 4. ビルドして実行する

`my_heat/` で、シミュレーションをビルドします。
`COTOCOA` は、CoToCoAのリポジトリの場所です。コンパイラ名は、CoToCoAをビルドしたときと同じものにします。

```sh
COTOCOA=/path/to/cotocoa
mpifort -I$COTOCOA/build/modules heat.f90 -L$COTOCOA/build -lcotocoa_fortran -lcotocoa \
  -Wl,-rpath,$COTOCOA/build -o heat
```

設定を確認します。`check` は設定の書き間違いを調べるだけで、プログラムは起動しません。

```sh
cotocoa check cotocoa.yaml
```

```text
valid: simulation -> viewer; 3 ranks
```

「3 ranks」が、ジョブに必要なMPIプロセス数です。
`cotocoa run` で、2つのプログラムを1つのMPIジョブとして起動します。

**自分のPCなど、`mpiexec` を直接使える環境：**

```sh
cotocoa run cotocoa.yaml --launcher mpiexec
```

**Slurmを使うスーパーコンピュータ：**
3プロセス以上を確保したジョブの中で、次のコマンドを**1回だけ**実行します。

```sh
cotocoa run cotocoa.yaml --launcher slurm
```

`cotocoa run` は、内部で `srun` を呼んで全プロセスを起動します。
`cotocoa run` 自体を `srun` で起動しないでください。

## 5. 結果を見る

```text
cotocoa: run record: /path/to/my_heat/.cotocoa/runs/20261227T021500Z-1a2b3c4d
20 91.63654934320229
40 74.26826256555897
60 59.940478507611
...
200 20.228178872917
```

1行目は、この実行の記録が保存された場所です。[実行状態を調べる](RUNNING.md#実行状態を調べる)ときに使います。
2行目以降が受け手の表示です。熱が広がり、最大値が下がっていきます。

`my_heat/` には `slice_0020.png` から `slice_0200.png` までの10枚の画像ができます。1点が1画素の、60×40の小さな画像です。
z = 10 の断面は、2つ目のプロセスが持つ範囲にあります。
どのプロセスが持っていても、またがっていても、受け手には全体の断面が1つの配列として届きます。

## 6. 設定だけを変えて、別のものを取り出す

シミュレーションには手を加えず、設定だけを変えてみます。
届いたものを何でも表示する受け手を、`show.py` として作ります。
`App` では入口ごとに関数を登録するので、入口の名前を決めずに受け取るここでは、`Context` を使います。

```python
from cotocoa import Context

with Context("viewer") as ctx:
    for message in ctx.receive():
        with message:
            print(message.step, message.port, message.axes, message.array.shape, message.array.dtype)
```

`Context` には自分のプログラム名を渡します。`with` のブロックに入るときに開き、抜けるときに閉じます（シミュレーションの `ctx%open` と `ctx%close` に当たります）。

`ctx.receive()` は、届いたものを1件ずつ返します。1件を **メッセージ** と呼びます。
`message.port` が受け取った入口の名前で、`message.array` と `message.step` は、`App` の `frame` と同じです。

`with message:` のブロックを抜けると、処理が終わったことがシミュレーションへ伝わります。これを **完了通知** と呼びます。
`App` では、CoToCoAが完了通知を行います。処理の終わりを待たずに行うことがあります（[プロセスの数と、シミュレーションの待ち](APP.md#プロセスの数とシミュレーションの待ち)）。
シミュレーションが終了すると、`for` ループも終わります。

次の設定を `more.yaml` として置きます。

```yaml
programs:
  simulation:
    command: ["./heat"]
    ranks: 2
  viewer:
    command: ["python", "show.py"]
    ranks: 1
connections:
  - from: simulation.temperature      # 全体を単精度で、100ステップに1回
    to: viewer.whole
    every: 100
    dtype: float32
  - from: simulation.temperature      # xは10〜49を2点おき、zは末尾の5層
    to: viewer.region
    every: 100
    selection: {x: [10, 49, 2], z: [-5, -1]}
  - from: simulation.temperature      # z方向に平均した分布
    to: viewer.mean_z
    every: 100
    reduce: {op: mean, over: [z]}
  - from: simulation.temperature      # 2点を結ぶ線の上の50点（格子点の間は線形補間）
    to: viewer.line
    every: 100
    line: {from: [0, 15, 10], to: [59, 15, 10], count: 50}
```

```sh
cotocoa run more.yaml --launcher mpiexec
```

```text
100 whole ('x', 'y', 'z') (60, 40, 20) float32
100 region ('x', 'y', 'z') (20, 40, 5) float64
100 mean_z ('x', 'y') (60, 40) float64
100 line ('point',) (50,) float64
200 whole ('x', 'y', 'z') (60, 40, 20) float32
200 region ('x', 'y', 'z') (20, 40, 5) float64
200 mean_z ('x', 'y') (60, 40) float64
200 line ('point',) (50,) float64
```

異なるポートのメッセージが届く順序は、実行ごとに変わることがあります。

設定で選べるものの全体は、[計算中のデータを取り出す](EXPORT.md)で説明しています。

## 7. うまく動かないとき

| 症状 | 確認すること |
| --- | --- |
| `command is not executable` と表示される | `heat` がビルドされているか。`command` の相対パスは、設定ファイルのあるディレクトリから見たもの |
| `cannot load libcotocoa` と表示される | `pip install -e .` で入れた場合は、リポジトリに `build/libcotocoa.so` があるか |
| `--launcher slurm requires an existing Slurm allocation` と表示される | Slurmのジョブの中で実行しているか |
| `run/probe must execute on compute resources` と表示される | KUDPCのログインノードで実行している。ジョブの中で実行する |
| `the grid has no axis ...` と表示される | `selection` などに書いた軸の名前が、`define` の `axes` と一致しているか |
| `no function or method takes ...` と表示される | 表示された入口を受け取る関数が `viewer.py` にあるか |
| `nothing is connected to ...` と表示される | `viewer.py` に登録した入口が、設定ファイルの `to` にあるか |
| 何も表示されないまま終わらない | 確保したプロセス数が3以上か。`cotocoa status .cotocoa/runs` で状態を見る |

ほかの症状は[困ったとき](TROUBLESHOOTING.md)を参照してください。

## 次に読むもの

- 取り出し方の全体と、粒子の取り出し → [計算中のデータを取り出す](EXPORT.md)
- 自分のプログラムに組み込む → [Fortran](GUIDE-FORTRAN.md)・[C](GUIDE-C.md)・[Python](GUIDE-PYTHON.md)のガイド
- 受け手を複数のプロセスで動かす・前のステップの値を使って処理する → [受け手を1つのプロセスのように書く](APP.md)
- 受け渡しの流れと、「完了通知」の意味 → [しくみと用語](CONCEPTS.md)
- 画像を書くのに時間がかかり、計算が待たされる → [受信が追いつかないとき](DELIVERY.md)
