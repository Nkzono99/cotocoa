# 受け手を1つのプロセスのように書く（App）

[ドキュメント目次](README.md) ｜ 前提：[計算中のデータを取り出す](EXPORT.md)

`Context.receive` で受け取るプログラムは、`ranks` を増やすと、全プロセスが同じスクリプトを実行し、全プロセスに同じ配列が届きます。
どのプロセスが何を担当するかは、自分で書くことになります。

`App` を使うと、担当の割り振りをCoToCoAに任せられます。届いたものをどう処理するかを関数やクラスに書いて登録するだけで、
`ranks` が1でも8でも、**同じスクリプトが同じ結果**になります。

## 例

[チュートリアル](TUTORIAL.md)の設定（`slice` と `peak` の2つのポート）で、断面を画像にし、最後に最大値の推移を1枚のグラフにします。

```python
import matplotlib.pyplot as plt
import cotocoa

app = cotocoa.App("viewer")


@app.each("slice")
def draw(frame):
    plt.imsave(f"slice_{frame.step:04d}.png", frame.array.T, origin="lower")


@app.register
class History:
    def __init__(self):
        self.steps, self.peaks = [], []

    @app.on("peak")
    def add(self, frame):
        self.steps.append(frame.step)
        self.peaks.append(frame.array[0])

    def finish(self):
        plt.plot(self.steps, self.peaks)
        plt.savefig("peak.png")


app.run()
print("finished")       # 1回だけ表示される
```

プロセスを増やすには、設定の `ranks` を変えます。スクリプトは変えません。

```yaml
programs:
  viewer:
    command: ["python", "viewer.py"]
    ranks: 4
```

## 処理の書き方は2つ

| | 関数（`app.each`） | クラス（`app.register`） |
| --- | --- | --- |
| 向いている処理 | 1枚の画像、1ステップのスペクトルなど、そのステップだけで終わるもの | 時系列、前のステップとの差、平均など、ステップをまたぐもの |
| 実行する場所 | 空いているプロセス。複数のステップが同時に進む | いつも同じ1つのプロセス |
| 順序 | 決まっていない | ステップの順 |
| 値を覚えておく | できない | `self` に置ける |

**重い処理は関数に、覚えておく処理はクラスに**書きます。両方が要るときは、次のようにつなげます。

### 関数の結果をクラスで受け取る

`app.on` に、ポート名の代わりに `app.each` で登録した関数を渡すと、関数の戻り値が届きます。
関数が別々のプロセスで順不同に終わっても、メソッドは**ステップの順に**呼ばれます。

```python
@app.each("slice")
def spectrum(frame):                      # 重い処理。同時に進む
    return np.abs(np.fft.fft2(frame.array))


@app.register
class Growth:
    def __init__(self):
        self.last = None

    @app.on(spectrum)
    def compare(self, step, power):       # ステップの順に、1つずつ
        if self.last is not None:
            print(step, np.max(power / self.last))
        self.last = power
```

メソッドの引数は、ステップ番号と、関数の戻り値です。
戻り値はプロセスの間で送るので、pickleできるもの（配列、数値、辞書など）にします。

### 複数のポートをそろえて受け取る

ポート名を2つ以上書くと、同じステップの分がそろったときに1回呼ばれます。引数は、書いた順に届きます。

```python
@app.each("ex", "ez")
def strength(ex, ez):
    return np.hypot(ex.array, ez.array)
```

片方しか届かなかったステップ（`every` が違う、`delivery: latest` で飛ばされた、など）では呼ばれません。
1ステップに2件以上届くポート（`send` で各プロセスから届く配列など）は、そろえて受け取れません。

## 登録と実行の決まり

- **`app.run()` より前の行は、全プロセスが実行します。** ファイルへの書き込みなど、1回だけ行いたい準備は、
  クラスの `__init__` に書きます。
- **`app.run()` から戻るのは1つのプロセスだけです。** ほかのプロセスは `app.run()` の中で終了します。
- `app.run()` の戻り値は、登録したクラスごとの `finish` の戻り値のリストです（登録した順。`finish` が無ければ `None`）。
  戻り値はpickleできるものにします。
- クラスの引数は `app.register(History, "peak.png")` のように渡します。同じクラスを、引数を変えて何度登録しても構いません。
- 1つのポートを、いくつの関数やメソッドで受け取っても構いません。
- 受け取る関数やメソッドが無いポートや、設定に無いポート名があれば、最初のステップを待たずにエラーで止まります。
- 関数やメソッドの中で例外が発生すると、トレースバックを表示し、**ジョブ全体を中断**します。
- 届いた配列は読み取り専用です。書き換えるときは `frame.array.copy()` を使います。
- `frame` は、[Contextで受け取るメッセージ](GUIDE-PYTHON.md#配列と付随情報)と同じものです。完了の通知は `App` が行うので、
  `with frame:` や `frame.complete()` は書きません。

## プロセスの数と、シミュレーションの待ち

| `ranks` | 動き |
| --- | --- |
| 1 | 1つのプロセスが、受け取りとすべての処理を順に行う |
| n（2以上） | 1つが受け取りと割り振りに専念し、残りの n − 1 が処理する |

2にしても処理は速くなりませんが、処理中も次を受け取れるので、シミュレーションが待たされにくくなります。
クラスのオブジェクトは、処理するプロセスに順に1つずつ割り当てられます。関数は、手の空いているプロセスに優先して割り振られます。

`App` は、受け取ったものを処理するプロセスへ渡した時点で、完了を通知します。処理の終わりは待ちません。
処理が追いつかないときは、処理するプロセスごとに `queue` 件（既定は2）まで溜め、それを超えると受け取りを止めます。
その後は、[受信が追いつかないとき](DELIVERY.md)と同じ動きになります。

```python
app = cotocoa.App("viewer", queue=4)
```

`queue` を増やすと、一時的な遅れを吸収できる代わりに、受け手のメモリを使います。

## Contextを直接使うとき

**1つの配列を複数のプロセスで分担して処理する**場合は、`App` ではなく [Context](GUIDE-PYTHON.md#受信する) を使います。
全プロセスに同じ配列が届くので、`ctx.comm` で担当を分けて計算できます。

Taskの受け取り（`ctx.tasks`）と、CやFortranの受け手には、`App` はありません。

## 一覧

| 書き方 | 用途 |
| --- | --- |
| `App(name, *, config=None, frame=None, queue=2)` | `name` は設定ファイルの `programs` に書いた自分の名前。`config` は [Context](GUIDE-PYTHON.md#context) と同じ。`frame` は、メッセージを、関数やメソッドに渡すものへ変換する関数 |
| `@app.each("a", …)` | 関数を登録する |
| `@app.register`・`app.register(cls, …)` | クラスを登録する。2つ目以降の引数は `__init__` に渡る |
| `@app.on("a", …)`・`@app.on(関数)` | クラスのメソッドが何を受け取るかを書く。1つのメソッドに重ねて書ける |
| `app.run()` | 届くものがなくなるまで処理し、`finish` の戻り値のリストを返す |

`cotocoa.on` は `app.on` と同じものです。`App` を作る前に、別のファイルでクラスを定義するときに使います。
