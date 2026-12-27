# インストール

[ドキュメント目次](README.md) ｜ 次：[チュートリアル](TUTORIAL.md)

## Pythonだけで使う

シミュレーションの出力をPythonで受け取るときなど、自分で書くのがPythonのプログラムだけなら、次の1行で準備が終わります。

```sh
MPICC=mpicc python -m pip install git+https://github.com/Nkzono99/cotocoa.git
```

`cotocoa` コマンド、Python API、ライブラリ本体（`libcotocoa.so`）、確認用プログラム（`cotocoa-probe`）が入ります。
ライブラリは、このときに `MPICC` のMPIでビルドされます。CMakeは無ければ自動で用意されます。
環境変数 `COTOCOA_LIBRARY` を設定していると、そちらが優先されます。以前の手順で設定していたときは、消してください。

- **`MPICC` には、連携する相手のプログラムと同じMPIのコンパイララッパーを書きます。**
  Intel MPIでは `mpiicc` です。省くと、`PATH` の `mpicc` などから探します。
- NumPy・mpi4py・PyYAMLも一緒に入ります。mpi4pyも同じMPIを使う必要があります。
  確かめ方は[下](#mpi4pyのmpiを確かめる)にあります。
- 別のMPIに替えるときは、`--force-reinstall --no-cache-dir` を付けて入れ直します。

CやFortranのプログラムも自分でビルドする場合は、次の「ソースからビルドする」に進んでください。

## 必要なもの

| ソフトウェア | 要件 |
| --- | --- |
| MPI | MPI 3以降。`mpicc` などC用のコンパイララッパーが必要 |
| Python | 3.10以降 |
| CMake | 3.16以降。上の `pip install` では自動で用意される |
| Fortranコンパイラ | Fortranから使う場合に必要。`mpifort` などMPI用のラッパーも用意する |

ライブラリのビルド、自分のプログラムのビルド、Pythonのmpi4pyには、**すべて同じMPI**を使ってください。
異なるMPIが混ざると、起動時にエラーになるか、通信が正しく行われません。

動作を確認している環境は、京都大学スーパーコンピュータ（KUDPC）System Aの
Intelコンパイラ・Intel MPI 2023.2・Python 3.12です。
上の `pip install` とPythonのサンプルは、gfortran 11・Open MPI 4.1・Python 3.10でも確認しています。

スーパーコンピュータでは、コンパイルもMPIプログラムの実行も、その施設の決まりに従って行ってください。
KUDPCではログインノードで実行せず、`tssrun` やバッチジョブで計算ノードを使います。

## ソースからビルドする

CやFortranのプログラムから使う場合と、サンプルを動かす場合の手順です。

### 手順1：ソースを取得する

```sh
git clone https://github.com/Nkzono99/cotocoa.git
cd cotocoa
```

以降のコマンドは、この `cotocoa` ディレクトリで実行します。

### 手順2：ライブラリをビルドする

```sh
cmake -S . -B build \
  -DCMAKE_C_COMPILER=mpicc \
  -DCMAKE_Fortran_COMPILER=mpifort
cmake --build build -j 2
```

コンパイラ名は環境に合わせて置き換えます。
Intel MPIでは `mpiicc`・`mpiifort` です。

ビルドが終わると、`build/` に次のものができます。

| ファイル | 用途 |
| --- | --- |
| `libcotocoa.so` | ライブラリ本体 |
| `libcotocoa_fortran.a`・`modules/` | Fortranから使うためのライブラリとモジュールファイル |
| `cotocoa-probe` | MPI環境の起動確認用プログラム。`cotocoa probe` が使う |
| `heat`・`snapshot_fortran`・`snapshot_c`・`task_fortran`・`task_c` | [examples](../examples/export/README.md) のサンプル |

Fortranを使わない場合は、最初の `cmake` に `-DCOTOCOA_ENABLE_FORTRAN=OFF` を加えます。
この場合は、[チュートリアル](TUTORIAL.md)のFortranのプログラムは動かせません。[C](GUIDE-C.md)か[Python](GUIDE-PYTHON.md)のガイドの例から始めてください。

### 手順3：Pythonパッケージを入れる

FortranやCだけで連携する場合も、設定の確認と起動に `cotocoa` コマンドを使うため、Pythonパッケージを入れてください。

```sh
python -m venv .venv
.venv/bin/python -m pip install -e .
```

`-e` を付けて入れた `cotocoa` コマンドとPython APIは、手順2でできた `build/` のライブラリを使います。

#### mpi4pyのMPIを確かめる

`pip` が入れたmpi4pyがどのMPIを使っているかは、次のコマンドで確認できます
（MPIを初期化するので、MPIプログラムを実行してよい場所で実行してください）。

```sh
.venv/bin/python -c "from mpi4py import MPI; print(MPI.Get_library_version())"
```

表示されたMPIがライブラリのビルドに使ったものと違う場合は、そのMPIのコンパイララッパーを指定して、mpi4pyをソースから入れ直します。

```sh
MPICC=mpicc .venv/bin/python -m pip install --force-reinstall --no-cache-dir --no-binary=mpi4py mpi4py
```

施設がmpi4pyの入れ方を指定している場合は、その手順に従ってください。

### 手順4：確認する

```sh
.venv/bin/cotocoa check examples/snapshot/cotocoa.yaml
```

次のように表示されれば、コマンドとサンプルの準備ができています。

```text
valid: producer -> consumer; 3 ranks
```

`check` は設定ファイルを調べるだけで、MPIプログラムは起動しません。ログインノードでも実行できます。

3プロセスを使える場所（Slurmではジョブの中）で、サンプルを動かして確かめます。
Slurmでは `mpiexec` の代わりに `slurm` を指定します。

```sh
.venv/bin/cotocoa run examples/snapshot/cotocoa.yaml --launcher mpiexec
```

`PASS snapshot example` の行が3つ表示されれば、すべて動いています。
次は、[チュートリアル](TUTORIAL.md)へ進んでください。

## 自分のプロジェクトから使う

ここまでの手順で、リポジトリの中のサンプルは動かせます。
別のディレクトリにある自分のプロジェクトから使うには、次の2つを行います。

### cotocoaコマンドとPythonを使えるようにする

`cotocoa` コマンドと、`cotocoa` パッケージの入ったPythonは、手順3で作った仮想環境（`.venv`）の中にあります。
仮想環境を有効にすると、どのディレクトリからでも使えるようになります。

```sh
source /path/to/cotocoa/.venv/bin/activate
```

有効にしない場合は、`/path/to/cotocoa/.venv/bin/cotocoa` のように絶対パスで呼び出します。
ジョブスクリプトの中でも、同じようにどちらかを行ってください。

Pythonのプログラムだけで連携する場合は、これで準備は終わりです。

### CやFortranのプログラムをビルドできるようにする

CやFortranのプログラムからリンクできるように、ライブラリを決まった場所へインストールします。

```sh
cmake --install build --prefix "$HOME/.local/cotocoa"
```

インストール先には、次のものが置かれます。

| 場所 | 内容 |
| --- | --- |
| `include/` | Cのヘッダー（`cotocoa.h`） |
| `include/cotocoa/` | Fortranのモジュールファイル（`cotocoa.mod`） |
| `lib/`（環境によっては `lib64/`） | `libcotocoa.so`、`libcotocoa_fortran.a` |
| `bin/` | `cotocoa-probe` |

**CMakeを使う場合**は、次のターゲットにリンクします。

| 言語 | `CMakeLists.txt` に書く内容 | リンクするターゲット |
| --- | --- | --- |
| C | `find_package(cotocoa 0.4 REQUIRED)` | `cotocoa::cotocoa` |
| Fortran | `find_package(cotocoa 0.4 REQUIRED COMPONENTS Fortran)` | `cotocoa::cotocoa_fortran` |

自分のプロジェクトの `cmake` 実行時に `-DCMAKE_PREFIX_PATH="$HOME/.local/cotocoa"` を渡すと、
インストールしたCoToCoAが見つかります。
`CMakeLists.txt` の全体は、[Fortran](GUIDE-FORTRAN.md#ビルドする)・[C](GUIDE-C.md#ビルドする)のガイドにあります。

**CMakeを使わない場合**（Makefileなど）は、コンパイルとリンクのオプションを次のように指定します。
`lib` の部分は、インストール先に合わせて `lib64` に読み替えてください。

```sh
PREFIX="$HOME/.local/cotocoa"

# Fortran
mpifort -I"$PREFIX/include/cotocoa" simulation.f90 \
  -L"$PREFIX/lib" -lcotocoa_fortran -lcotocoa -Wl,-rpath,"$PREFIX/lib" -o simulation

# C
mpicc -I"$PREFIX/include" simulation.c \
  -L"$PREFIX/lib" -lcotocoa -Wl,-rpath,"$PREFIX/lib" -o simulation
```

Fortranでは、`-lcotocoa_fortran` を `-lcotocoa` より前に書きます。
`-Wl,-rpath,...` は、実行時に `libcotocoa.so` を見つけるための指定です。

Fortranのモジュールファイル（`.mod`）はコンパイラごとに形式が異なります。
自分のプログラムは、CoToCoAをビルドしたのと同じコンパイラでビルドしてください。

### 別の場所のライブラリを使う

`cotocoa` コマンドとPython APIは、`pip` が一緒に入れたライブラリと `cotocoa-probe` を使います。
`pip install -e .` で入れたときは、リポジトリの `build/` のものを使います。
ほかの場所のものを使うには、環境変数 `COTOCOA_LIBRARY` に `libcotocoa.so` のパスを、
`cotocoa probe` の `--probe` に `cotocoa-probe` のパスを指定します。

## CoToCoAを更新したとき

`pip` で入れたものは、同じ `pip install` の行に `--force-reinstall --no-deps` を加えて入れ直します。

ソースからビルドしたものは、`git pull` の後に、次の3つをすべてやり直してください。

1. ライブラリのビルド（手順2の `cmake --build build`）
2. インストール先を使っている場合は、`cmake --install build --prefix ...`
3. 自分のCやFortranのプログラムのビルド

1つのジョブに参加する全プログラムは、同じ版のライブラリを使う必要があります。
古い版が混ざっていると、起動時に `different versions of CoToCoA` のエラーで止まります。

## 0.3から移行する

0.4では、仲介のプロセス（Coupler）がなくなり、設定ファイルから型と形の記述がなくなりました。
0.3で書いた設定とプログラムは、次の表に従って書き換えてください。
従来API（`ctca`）を使うプログラムには、変更はありません。

設定ファイル：

| 0.3 | 0.4 |
| --- | --- |
| `schema: 1` | 消す（書くなら `2`） |
| `name`（必須） | 省略できる |
| `shape`・`global_shape`・`distribution` | 消す。形は、渡す配列や `define` から決まる。全体の大きさを受信側へ伝えたいときは、`send` の引数 `global_shape` で渡す |
| `dtype` | **消す。** 残すと、[取り出しの項目](CONFIGURATION.md#取り出しの項目)として扱われ、`send` がエラーになる |
| `mode: snapshot`・`mode: borrow` | 消す。`send` を呼ぶか `borrow` を呼ぶかで決まる |

起動：

| 0.3 | 0.4 |
| --- | --- |
| 必要なプロセス数は `ranks` の合計 + 1 | `ranks` の合計。ジョブの資源指定を1つ減らせる |
| `cotocoa run ... --coupler パス` | `--coupler` を消す |
| `cotocoa plan ... --output cotocoa.manifest`、`COTOCOA_MANIFEST` | `cotocoa plan ... --output cotocoa.plan`、`COTOCOA_PLAN` |
| 自分で起動するときに `cotocoa-coupler` を並べる | 並べない。プログラムの順序も自由 |

プログラム：

| 0.3 | 0.4 |
| --- | --- |
| C：`cotocoa_open("simulation", "cotocoa.yaml", ...)` | 第2引数を `NULL` にする |
| Fortran：`ctx%open(name, "cotocoa.yaml")`、Python：`Context(name, config="cotocoa.yaml")` | 名前だけにする |
| `message.mode`・`message%mode()`、`COTOCOA_SNAPSHOT`・`COTOCOA_BORROW` | なくなった |

`send`・`receive`・`submit`・`borrow` の呼び出しは、そのまま使えます。
領域分割した配列を受信側で1つにまとめていた場合は、`send` と Assembler の代わりに
[`define` と `publish`](EXPORT.md) を使うと、まとまった配列が直接届きます。

## KUDPCでの例

KUDPCでは、既定で読み込まれているIntelコンパイラとIntel MPIの環境（`PrgEnvIntel`）をそのまま使えます。
コンパイララッパーは `mpiicc`・`mpiifort` です。
使うシステム（System Aなど）のモジュールに切り替えた状態で、ビルドとジョブの投入を行います。
ビルドは計算ノードで行います。キュー名は自分が使えるものに替えてください。

Pythonだけで使う場合：

```sh
python3.12 -m venv .venv
MPICC=mpiicc tssrun -p キュー名 -t 0:10:00 --rsc p=1:t=2:c=2 \
  .venv/bin/python -m pip install git+https://github.com/Nkzono99/cotocoa.git
```

ソースからビルドする場合：

```sh
tssrun -p キュー名 -t 0:10:00 --rsc p=1:t=2:c=2 bash -c '
  cmake -S . -B build -DCMAKE_C_COMPILER=mpiicc -DCMAKE_Fortran_COMPILER=mpiifort &&
  cmake --build build -j 2'
python3.12 -m venv .venv
.venv/bin/python -m pip install -e .
```

`sbatch` で投入したジョブは、投入したときに読み込んでいたモジュールの環境を引き継ぎます。
ビルドしたときと同じ環境で投入してください。

## 従来APIのPython Workerを使う場合

従来APIのWorkerをPythonで書くための `ctca4py` は、別のパッケージです。
[ctca4pyの使い方](legacy/PYTHON-WORKER.md)を参照してください。
