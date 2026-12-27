# 例：受け手の値を計算に入れる

2プロセスの熱伝導シミュレーション（`rod.f90`）を、別のプログラム（`thermostat.py`）が温めます。
受け手は、棒の平均温度を毎ステップ受け取り、15より下がればヒーターを入れ、18に届けば切ります。
書き方の説明は[受け手の値を計算に入れる](../../docs/INPUTS.md)にあります。

| ファイル | 中身 |
| --- | --- |
| `rod.f90` | シミュレーション。CMakeが `build/rod` を作る |
| `thermostat.py` | 値を返すモデル |
| `cotocoa.yaml` | 平均温度を渡し、ヒーターの強さを受け取る設定 |

## 実行する

[インストール](../../docs/INSTALL.md)を終えた後、リポジトリの直下から実行します。
必要なMPIプロセスは、シミュレーション2 + モデル1 = **3** です。

```sh
source .venv/bin/activate
cotocoa run examples/input/cotocoa.yaml --launcher mpiexec
```

ヒーターが切り替わったステップが表示されます。何度実行しても、`thermostat` の `ranks` を増やしても、同じステップになります。
`cotocoa.yaml` の `kind: input` の接続を消すと、ヒーターの無い計算になります。
