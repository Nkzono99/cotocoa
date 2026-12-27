# 受け手の値を計算に入れる（input）

[ドキュメント目次](README.md) ｜ 前提：[計算中のデータを取り出す](EXPORT.md)

外から掛かる電場、境界の温度、制御の信号のように、**計算に入れる値を別のプログラムに計算させる**しくみです。
シミュレーションには「この値は外から与えられる」とだけ書いておきます。
どのプログラムが与えるかは設定で決まり、与えるものが無ければ、シミュレーションは今までどおりに動きます。

新しいモデルを試すときに、シミュレーションを書き換えてビルドし直す必要がなくなります。
モデルは、[計算中に取り出したデータ](EXPORT.md)を見てから値を決めることもできます。

## 例

棒の温度を計算するシミュレーションを、別のプログラムが温めます。
全体は [examples/input](../examples/input/README.md) にあり、そのまま動かせます。

シミュレーションは、受け取る値を登録し、毎ステップの始めに受け取ります。

```fortran
call ctx%define_input('heater', [1_c_int64_t], [0_c_int64_t], [1_c_int64_t])   ! 1つの数。全プロセスが使う

heater = 0
do step = 1, 200
  call ctx%input('heater', heater, given, step)     ! 与えるプログラムが無ければ、0のまま
  ...
  call ctx%publish('temperature', t(1:n), step, offset=first)
end do
```

モデルは、平均温度を見て、ヒーターの強さを返します。

```python
import cotocoa

app = cotocoa.App("thermostat")


@app.register
class Thermostat:
    def __init__(self):
        self.on = False

    @app.on("mean")
    def see(self, frame):
        self.on = frame.array[0] < (18 if self.on else 15)

    @app.provide("heater")
    def power(self, now):
        return 1.0 if self.on else 0.0


app.run()
```

設定では、`kind: input` の接続が、値の流れる向きに2つをつなぎます。

```yaml
connections:
  - from: rod.temperature      # 平均温度を渡す
    to: thermostat.mean
    reduce: mean
  - from: thermostat.heater    # ヒーターの強さを受け取る
    to: rod.heater
    kind: input
```

入力ファイルに `[export]` を書けるシミュレーションでは、同じ接続を [`[[export.inputs]]`](EXPORT-TABLE.md#inputs) に書きます。

## 設定で選べること

| 項目 | 既定値 | 書ける値 | 意味 |
| --- | --- | --- | --- |
| `from` | 必須 | `プログラム名.ポート名` | 値を与えるプログラムと、`provide` に書いた名前 |
| `to` | 必須 | `プログラム名.ポート名` | 値を使うプログラムと、`define_input` で登録した名前 |
| `every` | `1` | 1以上の整数 | 何ステップごとに新しい値にするか |
| `ahead` | `0` | 0〜4000 | 何ステップ前に値を尋ねるか |
| `selection` | 全体 | `{軸: 点か範囲}` | 格子の値のうち、受け取る範囲 |

- **値が変わるのは、`every` の倍数のステップ**です。その間は、同じ値が使われます。
  途中のステップから始めた計算では、始めのステップ以下で最も近い倍数の値から使います。
- 1つの値を与えるのは、1つのプログラムだけです。

### 待ち時間を減らす（ahead）

`ahead: 0` では、シミュレーションは毎回、モデルの答えを待ちます。1回の待ちは、モデルの計算時間と通信の往復です。

`ahead: 10` にすると、10ステップ先の値を先に尋ねておきます。
モデルが遅くても、`ahead` の間に答えられれば待ちません。

ただし、モデルがその値を決めるときに見ているのは、**`ahead` ステップ前までのデータ**です。
時刻だけで決まる値（正弦波など）なら、`ahead` を大きくしても結果は変わりません。
データを見て決めるモデルでは、`ahead` は反応の遅れになるので、モデルの一部として選んでください。

### 一部の範囲だけを受け取る（selection）

格子の値を一部の場所だけに加えるときは、`selection` で範囲を選びます。
モデルが計算して返すのも、送るのも、その範囲の分だけになります。

```yaml
connections:
  - from: model.heat
    to: simulation.heat
    kind: input
    selection: {x: [10, 50], z: 16}     # y は全体
```

| 書き方 | 意味 |
| --- | --- |
| `x: [10, 50]` | 10から50まで。**両端を含む** |
| `x: [-8, -1]` | 末尾の8点。負の数は末尾から数える |
| `z: 16` | その1点。**モデルが返す配列では、軸が無くなる** |

番号の付け方は、[送るデータの `selection`](EXPORT.md#範囲を選ぶselection) と同じです。
ただし、間隔（3つ目の数）と条件の文は書けません。範囲の点は、すべて要るためです。

- 範囲と重ならないプロセスには、何も送りません（値が変わったことだけが、プロセス0に届きます）。
- 範囲の外の値は、シミュレーションが決めます。`input` は、渡された配列の範囲の外を書き換えません。
  0から始めて足し込むシミュレーションなら、範囲の外には何も加わりません。
- 選べる範囲は、1つの箱です。軸の名前は、シミュレーションが `define_input` に渡したものです。渡していなければ `axis_0`・`axis_1`・`axis_2` です。

## モデルが見ているもの

ステップ s の値を決めるとき、モデルには、**シミュレーションがステップ s − `ahead` の `input` を呼ぶより前に渡したものが、
すべて届いています**。それより後のものは届いていません。[`trigger`](EXPORT.md#条件が成り立ったときtrigger) を付けた接続も同じです。

毎ステップの始めに `input`、終わりに `publish` を呼ぶシミュレーションなら、`ahead: 0` のモデルはステップ s − 1 までを見ています。

どちらのプログラムが速いか、モデルの `ranks` がいくつかでは、この関係は変わりません。
そのため、**同じ計算は、何度実行しても同じ結果**になります。

この関係が成り立つのは、`publish` で渡したデータです。次のものは、いつ、どれが届くかが実行するたびに変わるので、
値を決めるために見るデータには使わないでください。

- `delivery: latest` の接続
- `send` で渡すメッセージ（どのプロセスが送ったものも、`input` との前後は決まっていない）
- `submit` で渡すタスク

## モデルを書く

### App（Python）

`provide` を付けた関数かメソッドの戻り値が、そのまま値になります。

```python
@app.provide("e0")
def wave(now):                                  # 時刻だけで決まる値は、関数で書く
    return [1e-3 * np.cos(OMEGA * now.time), 0.0, 0.0]
```

見たデータを覚えておくモデルは、例の `Thermostat` のように、`on` と `provide` を同じクラスに書きます。
`provide` のメソッドが呼ばれる前に、そのクラスの `on` のメソッドは、届いているデータをすべて受け取っています。

`now` は[メッセージ](APP.md#登録と実行の決まり)で、配列（`array`）が無い代わりに、求められている値の説明が入っています。

| 名前 | 内容 |
| --- | --- |
| `now.step`・`now.time` | 値を使うステップと時刻。`ahead` があれば、先の時刻になる |
| `now.shape`・`now.axes`・`now.units` | 求められている配列の形、軸の名前、単位。`selection` があれば、その範囲の形 |
| `now.coordinates` | 軸の名前ごとに、求められている点の番号（0始まり）。`selection` で無くなった軸も、その1点が入る |
| `now.grid_shape`・`now.grid_axes` | シミュレーションが登録した全体の形と軸の名前 |

場所で変わる値は、`now.coordinates` から計算すると、`selection` で範囲を変えても書き直さずに済みます。

```python
@app.provide("heat")
def heat(now):                                  # selection: {x: [10, 50], z: 16} なら、返すのは (x, y) の配列
    x, y = now.coordinates["x"], now.coordinates["y"]
    return np.exp(-((x[:, None]-30)**2+(y[None, :]-20)**2)/50)
```

- 返すのは、`now.shape` の形の配列、または同じ形のリストです。長さ1の軸は、全体に同じ値が繰り返されます。
  要素が1つだけなら、数値のままで構いません。
- 形が合わない、数値でない、`NaN` や無限大を含むときは、ステップと名前を示してエラーで止まります。
- `provide` の関数やメソッドは、1つの値に1つだけ登録します。

`ranks` を増やすと、関数の `provide` は、いくつものステップを同時に計算できます。`ahead` と組み合わせると効きます。

### Context（C・Fortran・Python）

受け手が `receive` で受け取るメッセージに、種類が `input` のものが混ざって届きます。
`complete` の前に、`reply` で答えます。

```python
with cotocoa.Context("thermostat") as ctx:
    for message in ctx.receive():
        with message:
            if message.kind == "input":
                message.reply([1.0 if on else 0.0])
            else:
                on = message.array[0] < (18 if on else 15)
```

| 言語 | 種類を調べる | 答える |
| --- | --- | --- |
| Python | `message.kind == "input"` | `message.reply(values)` |
| Fortran | `message%kind() == COTOCOA_INPUT` | `call message%reply(values)` |
| C | `metadata.kind == COTOCOA_INPUT` | `cotocoa_reply(message, &view, &error)` |

`selection` があるときに求められている点の番号は、Pythonでは `message.coordinates`、Fortranでは `message%positions(axis)`、
Cでは `cotocoa_message_positions` で調べます。

配列は、メッセージの `shape` と同じ形で渡します。型は `float64` か、求められている型と同じものにします。
受け手が複数のプロセスのときは、全プロセスが `reply` を呼び、プロセス0の値が使われます。

`ahead` が1以上のとき、遅れているプロセスのデータを待つ間に届いた後のステップのデータは、モデルのメモリに置かれます。
多いときは `ahead` ステップ分で、`buffer_slots` の数を超えます。この間、送り手の [`flush`](DELIVERY.md#渡したものが処理されるまで待つ) は、
モデルの処理が終わるのを待ちません。

## シミュレーションに書くこと

### 登録する（define_input）

```fortran
! 全プロセスが同じ値を使う：全体の形、開始位置0、全体
call ctx%define_input('e0', [3_c_int64_t], [0_c_int64_t], [3_c_int64_t], units='V/m')

! 格子の場：全体の格子の形と、このプロセスに要る部分
call ctx%define_input('ez', grid, first, nodes, axes=['x', 'y', 'z'], dtype=COTOCOA_FLOAT32)
```

- 型は `float64`（既定）か `float32`、次元は1〜3です。
- 担当分と違い、要る部分は、**プロセスの間で重なっても、すき間があっても**構いません。袖領域も含められます。
  何も要らないプロセスは、大きさを0にします。
- 全プロセスが配列全体を使うときは、1つのプロセスが受け取って配ります。
  要る部分が違うときは、モデルが各プロセスへ、その部分だけを直接送ります。
- 最初の `input` より前に、すべて登録します。登録は、全プロセスが同じ順序で呼びます。

### 受け取る（input）

```fortran
call ctx%input('e0', e0, given, step, time=time, time_step=dt)
```

| 引数 | 内容 |
| --- | --- |
| 配列 | 登録した部分と同じ型と形。すき間の無い配列。`selection` があるときは、**範囲の外の要素は書き換えられない** |
| `given` | 新しい値を書き込んだら `.true.`。全プロセスで同じ値になる。**与えるプログラムが無いときと、値が前のステップから変わらないときは `.false.`** で、配列はそのまま |
| `step` | いまのステップ。前の呼び出しより大きくする |
| `time`・`time_step` | 省略できる。いまの時刻と、1ステップの長さ。`time` を渡し、`ahead` や `every` でいま以外のステップの値を尋ねるときは、その時刻を求めるために `time_step` も要る（無ければエラー） |

`selection` の範囲の外を0として扱うなら、配列を0で始めます。範囲の外は変わらないので、毎ステップ0に戻す必要はありません。

全プロセスが、毎ステップ、同じ順序で呼びます。与えるプログラムが無ければ通信はしないので、いつも呼んで構いません。
Python の `ctx.input` が返す配列は書き換えられません。`selection` の範囲の外は0です。次に呼ぶと中身が新しい値になるので、残すときは `copy()` します。

### 値が来る範囲を調べる（input_range）

`input_range` は、全体の格子のうち、値が来る範囲を返します。`define_input` の後なら、いつでも、どのプロセスからでも呼べます。
範囲の外では足し込みを省く、与えられない値のためには配列を確保しない、といったことに使えます。

```fortran
call ctx%input_range('heat', low, size)     ! どちらも3要素。与えるプログラムが無ければ、size が0
```

Pythonでは `ctx.input_range("heat")` が `(先頭, 大きさ)` を返し、与えるプログラムが無ければ `None` です。
Cでは `cotocoa_input_range(ctx, "heat", low, size, &error)` です。

### 各言語での書き方

| 言語 | 登録 | 受け取り |
| --- | --- | --- |
| Fortran | `ctx%define_input(name, global_shape, offset, shape, dtype=, axes=, units=, time_unit=)` | `ctx%input(name, values, given, step, time=, time_step=)` |
| C | `cotocoa_define_input(ctx, name, &grid, &error)` | `cotocoa_input(ctx, name, &options, time_step, &view, &given, &error)` |
| Python | `ctx.define_input(name, global_shape, offset=, shape=, dtype=, axes=, units=, time_unit=)` | `values = ctx.input(name, step=, time=, time_step=)`。与えるプログラムが無ければ `None` |

## 向かないもの

- **粒子1つ1つに掛かる力**のように、シミュレーションの中の細かなデータが毎ステップ要る計算。
  データを渡して受け取る時間のほうが長くなります。
- 1ステップが数十マイクロ秒の計算に、`ahead: 0` で毎ステップ値を入れること。往復の時間が目立ちます。
- 2つのプログラムが、互いに `input` で値を与え合うこと。1つのプログラムは、値を使う側か、与える側のどちらかです
  （[決まり](CONNECTIONS.md#接続を組み合わせるときの決まり)）。

## 次に読むもの

- `App` の書き方 → [受け手を1つのプロセスのように書く](APP.md)
- モデルに渡すデータの選び方 → [計算中のデータを取り出す](EXPORT.md)
- エラーで止まったとき → [困ったとき](TROUBLESHOOTING.md#input)
