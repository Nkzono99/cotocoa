# CoToCoA

CoToCoA（Code To Code Adapter）は、別々のプログラムとして書かれた計算コードを
1つのMPIジョブの中でつなぎ、配列を直接受け渡すためのライブラリです。

たとえば、Fortranのシミュレーションが計算している温度の断面を、
ファイルへ書き出さずにPythonへ渡し、計算が進む間に画像にできます。
つなぐプログラムは、Fortran・C・Pythonのどの組み合わせでも構いません。

## 最小の例

シミュレーションに書くのは、量の登録と、毎ステップの受け渡しだけです。

```fortran
! 最初に1回：全体の格子と、このプロセスの担当分を登録する
call ctx%open('simulation')
call ctx%define('temperature', grid, first, owned, axes=['x', 'y', 'z'])

! 毎ステップ：設定で求められているときだけ渡す
if (ctx%wants('temperature', step)) then
  call ctx%publish('temperature', t(:, :, 1:nz), step, offset=first)
end if

! 最後に1回
call ctx%close()
```

何を・いつ・どこを取り出すかは、設定ファイル（YAML）に書きます。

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
    every: 20                # 20ステップに1回
    selection: {z: 10}       # z = 10 の断面
  - from: simulation.temperature
    to: viewer.peak
    every: 20
    reduce: max              # 全体の最大値
```

Pythonの受け手には、2プロセスに分かれていた配列が、1つの断面として届きます。

```python
import matplotlib.pyplot as plt
from cotocoa import Context

with Context("viewer") as ctx:
    for message in ctx.receive():
        with message:
            if message.port == "slice":
                plt.imsave(f"slice_{message.step:04d}.png", message.array.T, origin="lower")
            else:
                print(message.step, message.array[0])
```

起動は1つのコマンドです。

```sh
cotocoa run cotocoa.yaml --launcher mpiexec
```

断面の位置や頻度を変えるときも、最大値の代わりに平均を取るときも、
書き換えるのは設定ファイルだけです。シミュレーションのビルドし直しは要りません。
この例の全体は[チュートリアル](docs/TUTORIAL.md)にあり、そのまま動かせます。

## どう動くか

```text
              one MPI job, started by `cotocoa run`

  simulation (Fortran, 2 ranks)              viewer (Python, 1 rank)

  rank 0  publish("temperature") ---+
                                    +---->   receive()
  rank 1  publish("temperature") ---+          "slice": (x, y) at z = 10
                                               "peak":  one value
          each rank sends its share
          of what the settings select
```

- 各プロセスは、担当分のうち設定で選ばれた部分だけを、受け手へ直接送ります。
  仲介のプロセスはなく、1つのプロセスに全体を集めることもありません。
- コードに書くのは、自分のプログラム名と量の名前だけです。
  相手の言語やプロセス数は、コードには現れません。
- `publish` は、選ばれた部分をコピーしてから戻ります。受け手の処理を待たずに、次のステップへ進めます。

## はじめる

1. [インストール](docs/INSTALL.md) — Pythonで受け取るだけなら `MPICC=mpicc python -m pip install git+https://github.com/Nkzono99/cotocoa.git`。CやFortranから使うときは、ライブラリをビルドする
2. [チュートリアル](docs/TUTORIAL.md) — 上の例を動かし、設定を変えて別のものを取り出す
3. [計算中のデータを取り出す](docs/EXPORT.md) — 自分のシミュレーションに付けるための説明
4. [しくみと用語](docs/CONCEPTS.md) — 受け渡しの流れと、守るべき約束の理由

書き方は、使う言語のガイド（[Fortran](docs/GUIDE-FORTRAN.md)・[C](docs/GUIDE-C.md)・[Python](docs/GUIDE-PYTHON.md)）にあります。
全ページの一覧は[ドキュメント目次](docs/README.md)にあります。

## できること

| やりたいこと | 読むページ |
| --- | --- |
| 断面・部分領域・最大値や平均・点や線の上の値を、計算中に取り出す | [計算中のデータを取り出す](docs/EXPORT.md) |
| 粒子を、条件で選んだり間引いたりして取り出す | [粒子のような行の表](docs/EXPORT.md#粒子のような行の表) |
| 値がしきい値を超えたときだけ取り出す | [条件が成り立ったとき](docs/EXPORT.md#条件が成り立ったときtrigger) |
| 受け手を、プロセスの数を気にせずに書く（Python） | [受け手を1つのプロセスのように書く](docs/APP.md) |
| 外から掛かる場や制御の信号を、別のプログラムに計算させて入れる | [受け手の値を計算に入れる](docs/INPUTS.md) |
| 受け手が遅いとき、シミュレーションを待たせずに新しい値を渡す | [受信が追いつかないとき](docs/DELIVERY.md) |
| 各プロセスの配列を、そのまま別々に送る | [しくみと用語](docs/CONCEPTS.md#3つの渡し方) |
| 独立した計算を、空いているワーカーへ割り振る | [計算をワーカーへ依頼する](docs/TASKS.md) |
| 複数の量・複数の相手とつなぐ | [複数の配列・複数の相手とつなぐ](docs/CONNECTIONS.md) |
| Slurmで起動する・止まった原因を調べる | [起動と実行状態の確認](docs/RUNNING.md)・[困ったとき](docs/TROUBLESHOOTING.md) |

扱えるのは、`int32`・`float32`・`float64` の1〜3次元配列と、行の表（粒子など）です。
データの流れは送信側から受信側への一方向です。受信側から戻せるのは、送信側が求めた値だけです
（[受け手の値を計算に入れる](docs/INPUTS.md)）。
対応していないことの一覧は[しくみと用語](docs/CONCEPTS.md#できないこと)にあります。

## 従来のCoToCoA APIを使っている方へ

Requester・Coupler・Workerを自分で書く従来のAPI（`ctca.h`、Fortranの `ctca` モジュール、
Pythonの `ctca4py`）も、そのまま使えます。
[従来APIのガイド](docs/legacy/README.md)を参照してください。

このドキュメントで単に「CoToCoA」と書くときは、上で紹介した新しいAPI
（`cotocoa.h`、Fortranの `cotocoa` モジュール、Pythonの `cotocoa` パッケージ）を指します。
従来APIと区別する必要があるときは「高水準API」と呼びます。

高水準APIの0.3を使っていた方は、[0.3から移行する](docs/INSTALL.md#03から移行する)を見てください。

## このリポジトリについて

[tnanri/cotocoa](https://github.com/tnanri/cotocoa) を基にした
[Nkzono99/cotocoa](https://github.com/Nkzono99/cotocoa) です。
高水準APIはこのリポジトリの `main` ブランチで提供しています。
ライセンスは、元のCoToCoAも、このリポジトリで加えた変更も [MIT](LICENSE) です。

CoToCoAの開発者：Takeshi Nanri、Yuto Katoh、Keiichiro Fukazawa、Yohei Miyake、
Kazuya Nakazawa、Jingde Zhow、Youhei Sunada、Haichao Zhao。
