# 例：計算中の断面を画像にする

2プロセスの熱伝導シミュレーション（`heat.f90`）から、20ステップごとに、z = 10 の断面と全体の最大値を取り出します。
受け手（`viewer.py`）は、断面を画像にし、最大値を表示します。
[チュートリアル](../../docs/TUTORIAL.md)と同じプログラムで、書き方の説明はそちらにあります。

| ファイル | 中身 |
| --- | --- |
| `heat.f90` | シミュレーション。CMakeが `build/heat` を作る |
| `viewer.py` | 受け手。Matplotlibが要る |
| `cotocoa.yaml` | 何を、どのステップに、どれだけ取り出すか |

## 実行する

[インストール](../../docs/INSTALL.md)を終えた後、リポジトリの直下から実行します。
必要なMPIプロセスは、シミュレーション2 + 受け手1 = **3** です。

```sh
source .venv/bin/activate
pip install matplotlib
cotocoa check examples/export/cotocoa.yaml
cotocoa run examples/export/cotocoa.yaml --launcher mpiexec
```

Slurmでは、3プロセス以上を確保したジョブの中で、`--launcher slurm` に替えて1回だけ実行します。

`examples/export/` に `slice_0020.png` から `slice_0200.png` までの10枚ができます。
`cotocoa.yaml` の `every` や、断面の位置（`selection`）、まとめ方（`reduce`）を書き換えると、プログラムを変えずに別のものを取り出せます
（[計算中のデータを取り出す](../../docs/EXPORT.md)）。
接続を足したり消したりするときは、`viewer.py` の関数もそれに合わせます。
