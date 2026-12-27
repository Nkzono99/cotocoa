# 複数の配列・複数の相手とつなぐ

[ドキュメント目次](README.md) ｜ 前提：[チュートリアル](TUTORIAL.md)・[しくみと用語](CONCEPTS.md)

設定ファイルの `connections` に接続を並べると、複数の配列や複数のプログラムをつなげます。
よく使う3つの形を説明します。

| 形 | 例 |
| --- | --- |
| [A. 複数の配列を、同じ相手へ送る](#a-複数の配列を同じ相手へ送る) | 電位と密度を、同じ解析プログラムへ |
| [B. 同じ配列を、複数の相手へ送る](#b-同じ配列を複数の相手へ送る) | 電位を、保存用と表示用の2つのプログラムへ |
| [C. 複数の相手から受け取る](#c-複数の相手から受け取る) | 2つのシミュレーションの結果を、1つの解析プログラムへ |

これらは組み合わせて使えます。
`publish` で渡す場合も、`send` で送る場合も、つなぎ方は同じです。

## A. 複数の配列を、同じ相手へ送る

```text
  simulation                         analysis
    port "potential"  ------------>    port "potential"
    port "density"    ------------>    port "density"
```

配列の種類ごとに接続を1つ書きます。

```yaml
programs:
  simulation:
    command: ["./simulation"]
    ranks: 2
  analysis:
    command: ["./analysis"]
    ranks: 1
connections:
  - from: simulation.potential
    to: analysis.potential
    every: 10
  - from: simulation.density
    to: analysis.density
    every: 100
```

### 送信側

配列ごとに登録し、それぞれ渡します。

```python
for name, field in (("potential", potential), ("density", density)):
    if ctx.wants(name, step):
        ctx.publish(name, field, step=step, offset=offset)
```

### 受信側

入力ポートが複数ある受信側は、**ポート名を指定せずに**受信し、届いたメッセージの `port` を見て処理を分けます。

Python：

```python
for message in ctx.receive():
    with message:
        if message.port == "potential":
            analyze_potential(message.array, message.step)
        elif message.port == "density":
            analyze_density(message.array, message.step)
```

Fortran：

```fortran
do
  call ctx%receive('*', message, has_message)
  if (.not. has_message) exit
  select case (trim(message%port()))
  case ('potential')
    call message%copy_to(potential)      ! real(c_double), allocatable :: potential(:,:)
  case ('density')
    call message%copy_to(density)        ! real(c_float), allocatable :: density(:,:)
  end select
  call message%complete()
end do
```

C：

```c
cotocoa_message *message = NULL;
int rc = cotocoa_receive(ctx, NULL, &message, &error);   /* NULL：全ポート */
/* ... rc の確認の後 ... */
cotocoa_metadata meta;
cotocoa_message_metadata(message, &meta, &error);
if (strcmp(meta.port, "potential") == 0) {
    /* 電位の処理 */
} else if (strcmp(meta.port, "density") == 0) {
    /* 密度の処理 */
}
```

| 言語 | 全ポートから受信する書き方 |
| --- | --- |
| Python | `ctx.receive()` |
| Fortran | `call ctx%receive('*', message, has_message)` |
| C | `cotocoa_receive(ctx, NULL, &message, &error)` |

**ポート名を指定した受信（`ctx.receive("potential")` など）は、入力ポートが1種類だけの受信側でしか使えません。**
入力ポートが複数あるのにポート名を指定すると、エラーになります。
届いたメッセージを読み飛ばして、特定のポートのものだけを先に取り出すことはできないためです。

### 届く順序

同じ接続の、同じ送信プロセスからのメッセージは、送った順に届きます。`publish` したフレームも、同じ接続の中では送った順です。
それ以外の順序、たとえば「同じステップの電位と密度のどちらが先に届くか」は決まっていません。
2つの配列を組にして処理したい場合は、受信側で `step` をキーにして、両方が揃うまで保持してください。

## B. 同じ配列を、複数の相手へ送る

```text
                               +---->  archive   port "potential"   (the whole grid)
  simulation                   |
    port "potential"  ---------+
                               |
                               +---->  display   port "slice"       (one plane, newest only)
```

同じ `from` を持つ接続を、宛先の数だけ書きます。取り出すものは、接続ごとに変えられます。

```yaml
programs:
  simulation:
    command: ["./simulation"]
    ranks: 2
  archive:
    command: ["./archive"]
    ranks: 1
  display:
    command: ["./display"]
    ranks: 1
connections:
  - from: simulation.potential
    to: archive.potential
    every: 1000
    dtype: float32
  - from: simulation.potential
    to: display.slice
    every: 10
    selection: {z: 16}
    delivery: latest
```

送信側のコードは、宛先が1つのときと変わりません。`publish` を1回呼ぶと、それぞれの接続で選ばれたものが届きます。
`send` でも同じで、1回の呼び出しで、同じ配列がすべての宛先へ届きます。

受信側の `archive` と `display` は、それぞれ普通に受け取ります。
同じプログラムの別のポートへ、違う取り出し方で2つつなぐこともできます（[チュートリアル](TUTORIAL.md)の例）。

`delivery`（全件届けるか、新しい値を優先するか）と `buffer_slots` も、接続ごとに変えられます。
上の例では、保存用の `archive` には選んだステップをすべて届け、表示用の `display` には
処理が追いつかないときに途中のステップを飛ばして届けます（[受信が追いつかないとき](DELIVERY.md)）。

送信バッファは接続ごとに別々です。
`delivery: all` の宛先の処理が遅れてそのバッファが埋まると、送信側はそこで待ちます。
もう一方の宛先が `latest` でも、`all` の宛先を待つことに変わりはありません。

## C. 複数の相手から受け取る

```text
  fluid       port "density"  ------+
                                    +---->  analysis   port "density"
  particles   port "density"  ------+
```

`to` が同じ接続を、送信側の数だけ書きます。

```yaml
programs:
  fluid:
    command: ["./fluid"]
    ranks: 1
  particles:
    command: ["./particles"]
    ranks: 1
  analysis:
    command: ["./analysis"]
    ranks: 1
connections:
  - name: fluid_density
    from: fluid.density
    to: analysis.density
  - name: particle_density
    from: particles.density
    to: analysis.density
```

この例では受信ポートがどちらも `density` なので、ポート名を指定して受信できます。
どのプログラムから届いたかは、メッセージの `source`（送信側のプログラム名）で分かります。

```python
for message in ctx.receive("density"):
    with message:
        if message.source == "fluid":
            ...
        elif message.source == "particles":
            ...
```

| メッセージの情報 | 内容 | 使いどころ |
| --- | --- | --- |
| `port` | 受信側のポート名 | 配列の種類で処理を分ける |
| `source` | 送信側のプログラム名 | 送信元のプログラムで処理を分ける |
| `source_port` | 送信側のポート名 | どの量かを、受信ポート名によらず知る |
| `source_rank` | 送信側プログラム内のプロセス番号（`send` のとき） | 領域分割のどの部分かを知る |
| `name` | 接続の名前（設定ファイルの `name`） | 接続そのもので処理を分ける |

受信ポート名を送信元ごとに変えた場合（`analysis.fluid_density` と `analysis.particle_density` など）は、
形Aと同じく、ポート名を指定せずに受信して `port` で分けます。

受信側の `receive` が終端を返すのは、**すべての**送信側プログラムが終了したときです。
片方の送信側が先に終了しても、もう片方からのメッセージは引き続き届きます。

## 接続を組み合わせるときの決まり

- 1つのプログラムは、送信側か受信側のどちらかです。あるプログラムの入力を受けて、その出力をさらに別のプログラムへ送る、という多段の構成はできません。
- [`kind: input`](INPUTS.md) の接続では、値を使う側（`to`）が送信側、値を与える側（`from`）が受信側として数えられます。
  シミュレーションから取り出したデータを見るモデルが、同じシミュレーションに値を返す構成は、この決まりに合います。
- `programs` に書いたプログラムは、すべてどれかの接続に含めてください。
- 接続の種類が[Task](TASKS.md)の場合は、1つの送信ポートにつき宛先は1つです。

設定を書いたら、`cotocoa check 設定ファイル` で確認できます。
送信側のポート名が、コードの名前と一致しているかは `check` では分かりません。
取り出しの項目（`every` など）を書いた接続では、実行時に名前の間違いが報告されます。
書いていない接続では何も届かず、送信側が終わるときに警告（`has never sent`）が表示されます。
