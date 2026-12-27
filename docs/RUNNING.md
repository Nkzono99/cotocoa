# 起動と実行状態の確認

[ドキュメント目次](README.md) ｜ 関連：[設定ファイル](CONFIGURATION.md)・[困ったとき](TROUBLESHOOTING.md)

連携するプログラムは、1つのMPIジョブとしてまとめて起動します。
普通は `cotocoa` コマンドを使います。
このページでは、コマンドの使い方、コマンドを使わない起動のしかた、実行中・実行後の状態の調べ方を説明します。

- [コマンドの一覧](#コマンドの一覧)
- [設定を渡す3つの方法](#設定を渡す3つの方法) — シミュレーション自身から連携を始めたいとき
- [実行状態を調べる](#実行状態を調べる)
- [時間制限を設ける](#時間制限を設ける)

## コマンドの一覧

| コマンド | すること | MPIプログラムを起動するか |
| --- | --- | --- |
| [`cotocoa check 設定ファイル`](#設定を確認するcheck) | 設定の誤りを調べる | しない |
| [`cotocoa plan 設定ファイル`](#設定を展開して見るplan) | 既定値を補った設定を表示する。planのファイルを作る | しない |
| [`cotocoa run 設定ファイル --launcher ...`](#実行するrun) | 全プログラムを起動する | する |
| [`cotocoa probe 設定ファイル --launcher ...`](#mpi環境を確かめるprobe) | 利用者のプログラムの代わりに確認用プログラムを起動し、MPI環境を確かめる | する |
| [`cotocoa status [記録ディレクトリ]`](#実行状態を調べる) | 実行中・実行後の状態を表示する | しない |

リポジトリの中で[インストール](INSTALL.md)した場合、コマンドは `.venv/bin/cotocoa` にあります。
このページでは `cotocoa` と書きます。`python -m cotocoa` としても同じです。

`check`・`plan`・`status` は、ログインノードでも実行できます。
`run` と `probe` はMPIプログラムを起動するので、計算ノード（ジョブの中）で実行してください。

どのコマンドも、エラーのときは `cotocoa:` で始まる理由を表示し、終了コード2で終わります。

## 設定を確認する（check）

```sh
cotocoa check cotocoa.yaml
```

```text
valid: simulation -> analysis; 3 ranks
```

設定ファイルの書式と、接続の組み合わせを調べます。
問題がなければ、送信側と受信側のプログラム名と、必要なMPIプロセス数を表示します。

次のことは、実行するまで分かりません。

- `command` の実行ファイルがあるか
- `from` のポート名が、送信側のコードの名前と一致しているか
- `selection` などの軸の名前と範囲が、登録された格子に合っているか

設定を書き換えたら、ジョブを投入する前に `check` を実行することをおすすめします。

## 設定を展開して見る（plan）

```sh
cotocoa plan cotocoa.yaml
```

設定を解釈した結果を、JSONで表示します。

| 項目 | 内容 |
| --- | --- |
| `ranks` | 必要なMPIプロセス数 |
| `producers`・`consumers` | 送信側・受信側のプログラム名 |
| `programs` | 各プログラムの `command`・`ranks`・`group_size` |
| `connections` | 各接続の設定。省略した項目には既定値が入っている |

`--output ファイル` を付けると、同じ設定を[plan](CONFIGURATION.md#planの書式)の形でファイルに書きます。
[`cotocoa run` を使わずに起動する](#cotocoa-runを使わずに起動する)ときに使います。

## 実行する（run）

```sh
cotocoa run cotocoa.yaml --launcher mpiexec    # mpiexec を使う
cotocoa run cotocoa.yaml --launcher slurm      # Slurm の srun を使う
```

`--launcher` は必須です。`run` は、送信側のプログラム、受信側のプログラムの順に
（それぞれ設定ファイルに書いた順に）MPIプロセスを並べて、1つのジョブとして起動します。

各プログラムは、設定ファイルのあるディレクトリを作業ディレクトリとして起動されます。
環境変数は、`cotocoa run` を実行した環境のものが引き継がれます。
プログラムの標準出力と標準エラー出力は、`cotocoa run` の出力にそのまま出ます。

`run` の終了コードは、すべてのプログラムが正常に終われば0です。

### mpiexecで起動する

```sh
cotocoa run cotocoa.yaml --launcher mpiexec
```

内部では、`mpiexec -n 2 ./simulation : -n 1 ./analysis` のように、
複数のプログラムを `:` で区切って1つのジョブにする形式で起動します。
この形式に対応したMPIが必要です（一般的なMPIは対応しています）。

### Slurmで起動する

必要なプロセス数を確保した**ジョブの中で**、`cotocoa run` を**1回だけ**実行します。

```sh
#!/bin/bash
#SBATCH --ntasks=3
#SBATCH --time=00:10:00

cd "$SLURM_SUBMIT_DIR"
cotocoa run cotocoa.yaml --launcher slurm
```

- 確保するタスク数は、`cotocoa check` が表示する「ranks」の数以上にします。
- `cotocoa run` は、内部で `srun` を呼んで全プロセスを起動します。
  `srun cotocoa run ...` のように、`cotocoa run` 自体を `srun` で起動しないでください。
- `cotocoa run` は資源の確保やジョブの投入は行いません。ジョブの外で実行するとエラーになります。
- 設定ファイル、実行ファイル、作業ディレクトリは、計算ノードから見える場所に置いてください。
- 全プロセスは、1回の `srun` で同じ条件で起動されます。
  OpenMPを併用する場合、1プロセスあたりのコア数はジョブの資源指定で全プロセス共通に決め、
  スレッド数は環境変数 `OMP_NUM_THREADS` で指定します。プログラムごとにコア数を変えることはできません。

資源の指定方法は施設によって異なります。
KUDPCでは `#SBATCH --rsc p=3:t=1:c=1` のように指定します。
[examples/snapshot/kudpc.sbatch](../examples/snapshot/kudpc.sbatch) に例があります。

### runのオプション

| オプション | 意味 |
| --- | --- |
| `--launcher mpiexec` または `--launcher slurm` | 起動方法（必須） |
| `--probe-first` | 本実行の前に[probe](#mpi環境を確かめるprobe)を行い、成功した場合だけ本実行に進む |
| `--run-dir ディレクトリ` | [実行の記録](#実行状態を調べる)の保存先。まだ存在しないディレクトリを指定する |
| `--probe パス` | `cotocoa-probe` の場所。自動で見つからない場合に指定する |

`cotocoa-probe` は、`pip` が一緒に入れたもの、環境変数 `PATH`、リポジトリの `build/` の順に探します。

## MPI環境を確かめる（probe）

```sh
cotocoa probe cotocoa.yaml --launcher slurm
```

```text
PASS probe: 3 ranks opened, shared the plan and closed
```

`probe` は、利用者のプログラムの代わりに、付属の確認用プログラムを同じプロセス配置で起動します。
MPIの初期化、プロセス数、Contextの開閉が、その環境でできることを確かめます。

初めて使う計算機や、MPIの環境を変えた後に実行すると、
「自分のプログラムの問題か、環境の問題か」を切り分けられます。
利用者のプログラムやmpi4pyは起動しないので、それらの問題は `probe` では分かりません。

## 設定を渡す3つの方法

ライブラリは、Contextを開くときに、設定を次のどれかから受け取ります。

| 方法 | 起動のしかた | 向いている場合 |
| --- | --- | --- |
| [`cotocoa run`](#実行するrun) に設定ファイルを渡す | `cotocoa run cotocoa.yaml --launcher ...` | 普通はこれ |
| [planのファイルを環境変数で渡す](#cotocoa-runを使わずに起動する) | 自分の `mpiexec` や `srun` | 既存のジョブスクリプトの起動方法を変えたくない |
| [プログラムが設定を持つ](#プログラムが設定を持つ) | 自分の `mpiexec` や `srun` | シミュレーションの入力ファイルに設定も書きたい |

環境変数で渡したplanがあれば、そちらが優先され、プログラムが渡した設定は使われません。

### cotocoa runを使わずに起動する

設定ファイルを **plan**（ライブラリが読む形のテキスト）に変換し、その場所を環境変数 `COTOCOA_PLAN` に設定します。
そして、全プログラムを1つのMPIジョブとして起動します。

```sh
cotocoa plan cotocoa.yaml --output cotocoa.plan
export COTOCOA_PLAN="$PWD/cotocoa.plan"
mpiexec -n 2 ./simulation : -n 1 ./analysis
```

- プログラムを並べる順序は自由です。ただし、**1つのプログラムのプロセスは続けて並べます**。
- 各プログラムのプロセス数は、設定ファイルの `ranks` と一致させます。
  設定ファイルで `ranks` を省いておくと、起動したプロセス数がそのまま使われます。`command` も省けます。
- 設定ファイルを書き換えたら、planを作り直します。

### プログラムが設定を持つ

シミュレーションの入力ファイルに設定も書けるようにするときは、[入力ファイルに書く [export]](EXPORT-TABLE.md)の書式と関数を使います。
設定の検査と、受け手の起動も任せられます。この節では、その下にあるしくみを説明します。

どれか1つのプログラムが、Contextを開くときに設定を渡します。ほかのプログラムは、これまでどおり名前だけで開きます。
設定は、すべてのプログラムに伝わります。

Pythonでは、設定ファイルのパスか、同じ内容の辞書を `config` に渡します。

```python
config = {
    "programs": {"simulation": {}, "viewer": {}},
    "connections": [
        {"from": "simulation.phi", "to": "viewer.slice", "every": 10, "selection": {"z": 16}},
    ],
}
with Context("simulation", config=config) as ctx:
    ...
```

FortranとCでは、[planの書式](CONFIGURATION.md#planの書式)のテキストを渡します。

```fortran
character(len=*), parameter :: nl = new_line('a')

call ctx%open('simulation', plan= &
    'COTOCOA_PLAN 1'//nl// &
    'program simulation'//nl// &
    'program viewer'//nl// &
    'connection slice'//nl// &
    'from simulation phi'//nl// &
    'to viewer slice'//nl// &
    'every 10'//nl// &
    'select z 16'//nl)
```

```c
const char *plan =
    "COTOCOA_PLAN 1\n"
    "program simulation\n"
    "program viewer\n"
    "connection slice\n"
    "from simulation phi\n"
    "to viewer slice\n"
    "every 10\n"
    "select z 16\n";
if (cotocoa_open("simulation", plan, &ctx, &error)) cotocoa_abort(ctx, &error);
```

テキストは、シミュレーションの入力ファイルから読んだ値で組み立てられます。
渡すプログラムの全プロセスが、同じテキストを渡してください。

起動は、`mpiexec -n 2 ./simulation : -n 1 python viewer.py` のように、自分で行います。

### 1つの実行ファイルから起動する

「実行ファイルを1つだけ指定して起動する」形しか使えない場合や、
利用者に受け手の起動を意識させたくない場合は、シミュレーションが、余分に確保したプロセスを受け手に変えられます。

```fortran
program simulation
  use cotocoa
  implicit none
  integer, parameter :: viewers = 1              ! 受け手に使うプロセス数
  type(ctca_context) :: ctx

  ! MPI_Init と ctx%open より前に呼ぶ
  if (ctca_launch_size() > viewers .and. ctca_launch_rank() >= ctca_launch_size() - viewers) then
    call ctca_launch('python viewer.py')           ! 受け手になる。始められれば戻らない
  end if

  call ctx%open('simulation', plan=...)
```

```sh
mpiexec -n 3 ./simulation        # 2プロセスがシミュレーション、1プロセスが受け手になる
```

| Fortran | C | すること |
| --- | --- | --- |
| `ctca_launch_rank()` | `cotocoa_launch_rank()` | 起動されたジョブの中での、自分のプロセス番号 |
| `ctca_launch_size()` | `cotocoa_launch_size()` | 起動されたジョブのプロセス数 |
| `ctca_launch(command)` | `cotocoa_launch(command, &error)` | このプロセスの場所で、別のコマンドを動かす。`command` はシェルのコマンドライン。コマンドが接続を開かずに終わると、ジョブ全体を止める |

番号と数は、`mpiexec` や `srun` が設定する環境変数から調べます。分からないときは−1になります。
どちらも、MPIを初期化する前に使うためのものです。

## 実行状態を調べる

`run` と `probe` は、実行のたびに記録用のディレクトリを作り、起動時にその場所を表示します。

```text
cotocoa: run record: /path/to/.cotocoa/runs/20261227T021500Z-1a2b3c4d
```

既定の場所は、設定ファイルと同じディレクトリの `.cotocoa/runs/` の下です。
このパスを `status` に渡すと、状態を表示します。実行中でも、実行後でも使えます。

```sh
cotocoa status /path/to/.cotocoa/runs/20261227T021500Z-1a2b3c4d
```

```text
finished: /path/to/.cotocoa/runs/20261227T021500Z-1a2b3c4d
rank=0 simulation closed step=5 sent=10 received=0 completed=0 dropped=0
rank=1 simulation closed step=5 sent=0 received=0 completed=0 dropped=0
rank=2 analysis closed step=5 sent=0 received=10 completed=10 dropped=0
```

`.cotocoa/runs` を渡すと、その中で最も新しい実行を表示します。
引数を省略すると、現在のディレクトリの `.cotocoa/runs` を見ます。
`--json` を付けると、同じ内容をJSONで出力します。

`cotocoa run` を使わずに起動した実行の記録は作られません。

### 1行目：実行全体の状態

| 表示 | 意味 |
| --- | --- |
| `probing`・`running` | probeの実行中・本実行の実行中 |
| `finished` | 正常に終了した |
| `failed` | エラーで終了した |
| `timeout` | [時間制限](#時間制限を設ける)を超えたので中断した |
| `interrupted` | Ctrl+Cなどで中断された |
| `controller-lost` | 実行中のはずだが、`cotocoa run` のプロセスが見つからない。ジョブが強制終了された可能性がある |

### 2行目以降：各プロセスの状態

1行が1つのMPIプロセスです。`rank` はジョブ全体での番号です。

| 項目 | 意味 |
| --- | --- |
| プログラム名の次の語 | そのプロセスが最後に記録した段階（下の表） |
| `step` | 最後に扱ったメッセージの `step` |
| `sent` | 渡した件数。宛先が複数あれば、宛先ごとに数える。`publish` の分は、プログラムのrank 0だけが数える |
| `received` | 受信した件数 |
| `completed` | 完了通知した件数 |
| `dropped` | [`delivery: latest`](DELIVERY.md) で捨てた件数 |

| 段階 | そのプロセスがしていること |
| --- | --- |
| `open` | Contextを開いた |
| `consumer` | （送信側）受信側の完了通知を待っている。送信バッファに空きが無い |
| `worker` | （送信側）Taskを出す空きができるのを待っている |
| `flush`・`ticket-completion`・`definition` | （送信側）`flush` や `close`、Ticketの `wait` で、完了を待っている |
| `payload` | （送信側）前に渡した分が、手元を離れるのを待っている。（受信側）届き始めたメッセージの中身を待っている |
| `sent` | （送信側）`send`・`submit` を終えて、利用者の計算に戻った |
| `publish` | （送信側）`publish` でフレームを送り、利用者の計算に戻った |
| `receive` | （受信側）次のメッセージが届くのを待っている |
| `parts of a frame`・`rows` | （受信側）届き始めたメッセージの、残りの部分を待っている |
| `processing` | （受信側）メッセージを受け取り、利用者の処理に入った |
| `completed` | （受信側）完了通知を終えて利用者の処理に戻った |
| `trigger`・`room for a frame` | （送信側）取り出すかどうかの判定を、プロセス間で待ち合わせている |
| `closed` | Contextを閉じた |
| `failed` | エラーで中断した。続けて理由が表示される |

利用者の計算が続いている間は、最後の段階のまま変わりません。
たとえば `sent`・`publish`・`processing` が続いているプロセスは、利用者の計算をしている最中です。

送信側の記録は、間隔を空けて書きます。続けて送っている間、`step` と件数は1秒ほど前のものになることがあります。
記録は別のスレッドが書くので、共有ディスクの応答が遅くても、計算は待ちません。

`ranks without a status record` と表示されたプロセスは、一度も状態を記録していません。
Contextを開く前に終了したか、まだ開いていないことを表します。

止まったまま進まないときの状態の読み方は、[困ったとき](TROUBLESHOOTING.md#止まったまま進まない)にあります。

## 時間制限を設ける

設定ファイルに次のように書くと、`run` 全体（`--probe-first` の時間を含む）を600秒に制限できます。

```yaml
runtime:
  timeout_seconds: 600
```

時間を過ぎると、`run` は制限時間に達した時点の各プロセスの状態を表示してから、全プロセスを終了させます
（終了を要求し、5秒たっても終わらなければ強制終了します）。終了コードは2です。
次は、受信側が完了通知をしないプログラムを `timeout_seconds: 5` で動かした例です。

```text
cotocoa: run exceeded timeout_seconds=5.0; rank states when the limit expired:
cotocoa:   rank=0 simulation consumer step=3 sent=4 received=0 completed=0 dropped=0
cotocoa:   rank=1 simulation open step=0 sent=0 received=0 completed=0 dropped=0
cotocoa:   rank=2 analysis processing step=1 sent=0 received=1 completed=0 dropped=0
cotocoa: run exceeded timeout_seconds=5.0; inspect cotocoa status /path/to/.cotocoa/runs/20261227T021500Z-1a2b3c4d
```

この表示から、どのプロセスが何を待っていたかが分かります。
上の例では、`simulation` のrank 0は完了通知を待っていて（`consumer`）、`analysis` はステップ1のメッセージを処理しています（`processing`）。
読み方は[困ったとき](TROUBLESHOOTING.md#止まったまま進まない)にあります。
中断された後も、`cotocoa status` で同じ状態を確認できます。1行目の表示は `timeout` になります。

同じ値は、ライブラリの中の個々の待ち（完了通知の待ち、次のメッセージの待ちなど）の上限にもなります。
[`cotocoa run` を使わずに起動した](#cotocoa-runを使わずに起動する)場合などに、1回の待ちがこの時間を超えると、
どのプロセスが何を待っていたかを表示して、ジョブを中断します。

```text
cotocoa: rank=0 program=simulation: timeout waiting for consumer; connection=0 step=3 limit=5 seconds
```

全プログラムがContextを開くまでの待ちには、`timeout_seconds` を省略しても600秒の上限があります。
相手のプログラムが、Contextを開く前に終了していることがあるためです。

本番の長い計算では、計算全体にかかる時間より十分長い値にするか、省略（制限なし）してください。
ジョブ全体の時間制限は、Slurmなどジョブ管理システムの側でも必ず設定してください。
