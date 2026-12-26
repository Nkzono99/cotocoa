# 受信が追いつかないとき

[ドキュメント目次](README.md) ｜ 前提：[しくみと用語](CONCEPTS.md)

受信側の処理が遅いと、送信側の `publish` や `send` が待たされ、シミュレーション全体が遅くなります。
このページでは、なぜ待たされるのかと、その対処を説明します。

## 何が起きているか

[しくみ](CONCEPTS.md#1回の受け渡しで起きること)で説明したとおり、送信側は渡された配列を
**送信バッファ**のスロットに置き、受信側が完了通知するまで保持します。
スロットの数は、設定の `buffer_slots`（既定は2）です。

`buffer_slots: 2` で、受信側の処理が遅い場合の動きは次のようになります。

```text
 sender                                    receiver
 ------                                    --------
 step 1  -> slot 0                         receive step 1, processing ...
 step 2  -> slot 1                                 (still processing step 1)
 step 3  -> both slots are in use:
            WAIT until step 1                       complete step 1
            is completed
         -> slot 0                         receive step 2, processing ...
```

送信側は、受信側より最大で2件分だけ先へ進めます。それを超えると、受信側に合わせて待つことになります。
この動作のおかげで、受信側が遅くても配列が失われることはありません。

スロットは、接続ごと・送信プロセスごとに別々です。

受信側は、送信側の計算と並行して動きます。
受信側の処理が、次に渡されるまでの間に終われば、バッファが埋まることはなく、送信側は待たされません。

## 対処を選ぶ

| 状況 | 対処 |
| --- | --- |
| 受信側が遅いのは一時的で、平均すれば追いつく | [`buffer_slots` を増やす](#buffer_slotsを増やす) |
| 受信側は常に遅い。途中の値は飛ばしてよい（可視化、進行状況の表示など） | [`delivery: latest` にする](#新しい値を優先するdelivery-latest) |
| 受信側は常に遅い。すべての値が必要 | 受信側を速くするか、設定の [`every`](EXPORT.md#いつ取り出すかeverystartstop) で間隔を空ける。範囲を絞る |

送信側が実際にどれだけ待ったかは、`ctx.waited()`（Fortranは `ctx%waited()`、Cは `cotocoa_waited(ctx)`）で分かります。
Contextを開いてから、呼び出しの中で相手を待った時間の合計（秒）を返します。

`send` で送る配列には `every` は使えません。送信側のコードで、`send` を呼ぶ間隔を空けてください。

## buffer_slotsを増やす

```yaml
connections:
  - from: simulation.potential
    to: analysis.potential
    buffer_slots: 8
```

`buffer_slots` を増やすと、送信側が先へ進める件数が増えます。
受信側がときどき遅くなる程度であれば、その遅れをバッファが吸収します。

代わりに、送信側のメモリを使います。
1プロセスが使う量は、およそ「そのプロセスが1回に送る大きさ × `buffer_slots`」です。
`publish` では、担当分のうち設定で選ばれた部分の大きさです。

受信側が常に遅い場合は、`buffer_slots` を増やしても、バッファが埋まるまでの時間が延びるだけです。

## 新しい値を優先する（delivery: latest）

```yaml
connections:
  - from: simulation.potential
    to: display.potential
    delivery: latest
```

`delivery: latest` にすると、送信側は、受信側の処理を待たずに進めるようになります。
受信側が追いつかない間の値は、届けられずに捨てられます。

| | `delivery: all`（既定） | `delivery: latest` |
| --- | --- | --- |
| 届く配列 | 渡したものすべて | 受信側の処理が間に合った分だけ |
| 受信側が遅いとき | 送信側が待つ | 途中の値を捨てる |
| 向いている用途 | 保存、全ステップの解析、Task | 可視化、進行状況の表示 |

捨て方は、`publish` と `send` で少し違います。

### publishのとき

送信バッファに空きが無いステップは、**取り出しません**。

```text
 sender                                    receiver
 ------                                    --------
 step 1  -> slot 0                         receive step 1, processing ...
 step 2  -> slot 1
 step 3  -> no free slot: skipped
 step 4  -> no free slot: skipped                  complete step 1
 step 5  -> slot 0                         receive step 2, processing ...
```

- **フレームは欠けません。** 飛ばすかどうかは全プロセスで揃えて決めるので、一部のプロセスの分だけが無いフレームは届きません。
- **飛ばすステップでは、`wants` が偽になります。** 渡す配列を用意する計算も省けます。
- **最後のステップが届くとは限りません。** 最後の状態が必ず要るときは、`delivery: all` の接続を別に用意し、
  `start` でそのステップを指定してください。

### sendのとき

送信プロセスごとに、**最も新しい配列を1つだけ手元に残し**、受信側が空くのを待ちます。
待っている間に新しい配列が送られると、古いほうを捨てて置き換えます。

- **最後に送った配列は届きます。** 残っている配列は、`flush` や `close` で送られます。
- **送信プロセスごとに独立して捨てられます。** 領域分割している場合、同じステップの配列が全プロセス分揃うとは限りません。
  このため、[Assembler](ASSEMBLY.md)とは一緒に使えません。
- 手元に残っている配列が送られるのは、送信側が次にCoToCoAを呼んだときです。

### 共通すること

- **受信側では番号が飛びます。** 届いた配列の `step` を見れば、どのステップの値かが分かります。
- **受け取った配列が、処理の途中で差し替わることはありません。**
- **`buffer_slots` は2以上が必要です。** 既定値の2のままで使えます。
- **[Task](TASKS.md)には使えません。**

`delivery` は接続ごとに選べます。
同じ量を「保存用には `all`、表示用には `latest`」で渡す例が、
[複数の配列・複数の相手とつなぐ](CONNECTIONS.md#b-同じ配列を複数の相手へ送る)にあります。

## 渡したものが処理されるまで待つ

送信側で「ここまでに渡したものが、すべて受信側で処理された」ことを確認したい場合は、`flush` を呼びます。

| 言語 | 呼び出し |
| --- | --- |
| Python | `ctx.flush()` |
| Fortran | `call ctx%flush()` |
| C | `cotocoa_flush(ctx, &error)` |

`flush` は、そのプロセスが送った配列について、完了通知が届くまで待ちます。

`publish` では、注意が2つあります。

- フレームの完了通知を受け取るのは、送信側プログラムのrank 0です。ほかのプロセスの `flush` は、待たずに戻ります。
  全プロセスで揃えて待つには、`flush` の後に、自分のコミュニケータで `MPI_Barrier` を呼びます。
- [`trigger`](EXPORT.md#条件が成り立ったときtrigger) の判定が終わっていないフレームは、`flush` では送られません。次の `wants`・`publish` か `close` で送られます。

Contextを閉じるときには、全プロセスで、すべての完了を待ちます。終了前に `flush` を呼ぶ必要はありません。
