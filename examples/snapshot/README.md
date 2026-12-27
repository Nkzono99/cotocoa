# 例：各プロセスの配列を送る

2プロセスの送信側が、電位に見立てた3次元配列を10ステップ分 `send` で送り、1プロセスの受信側が平均値を表示します。
配列は、プロセスごとに別々のメッセージとして届きます
（[届き方](../../docs/CONCEPTS.md#sendで送った配列の届き方)）。

シミュレーションの場を1つにまとめて取り出したいときは、
[計算中のデータを取り出す](../../docs/EXPORT.md)の `publish` を使ってください。

```text
  producer rank 0  (shape [3,5,7], offset [0,0,0]) --+
                                                     +-->  consumer rank 0
  producer rank 1  (shape [3,5,7], offset [3,0,0]) --+
```

## 実行する

[インストール](../../docs/INSTALL.md)を終えた後、リポジトリの直下から実行します。
必要なMPIプロセスは、送信側2 + 受信側1 = **3** です。

```sh
.venv/bin/cotocoa check examples/snapshot/cotocoa.yaml
.venv/bin/cotocoa run examples/snapshot/cotocoa.yaml --launcher mpiexec
```

Slurmでは、3プロセス以上を確保したジョブの中で、`--launcher slurm` に替えて1回だけ実行します。
KUDPC用のジョブスクリプトは [kudpc.sbatch](kudpc.sbatch) です（`sbatch -p キュー名 examples/snapshot/kudpc.sbatch`）。

受信側は、合計20件（2プロセス × 10ステップ）のメッセージを受け取ります。
各配列の値は `step + source_rank` です。

## ファイル

| ファイル | 内容 |
| --- | --- |
| [cotocoa.yaml](cotocoa.yaml) | 設定ファイル。送信側・受信側ともFortran |
| [fortran-to-python.yaml](fortran-to-python.yaml) | 受信側だけをPythonに替えた設定ファイル |
| [fortran.f90](fortran.f90) | Fortranのプログラム（実行ファイルは `build/snapshot_fortran`） |
| [c.c](c.c) | Cのプログラム（実行ファイルは `build/snapshot_c`） |
| [python.py](python.py) | Pythonのプログラム |
| [kudpc.sbatch](kudpc.sbatch) | KUDPC用のジョブスクリプト |

どのプログラムも、引数が `producer` なら送信側、`consumer` なら受信側として動きます。
設定ファイルの `command` を次の表から選ぶと、言語の組み合わせを変えられます。

| 言語 | `producer` の `command` | `consumer` の `command` |
| --- | --- | --- |
| Fortran | `["../../build/snapshot_fortran", "producer"]` | `["../../build/snapshot_fortran", "consumer"]` |
| C | `["../../build/snapshot_c", "producer"]` | `["../../build/snapshot_c", "consumer"]` |
| Python | `["../../.venv/bin/python", "python.py", "producer"]` | `["../../.venv/bin/python", "python.py", "consumer"]` |

2プロセス分の配列を、受信側で1つの配列にまとめる方法は、
[分割された配列をまとめる](../../docs/ASSEMBLY.md)にあります。
