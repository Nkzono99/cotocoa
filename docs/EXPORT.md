# 計算中のデータを取り出す（Data Export）

[ドキュメント目次](README.md) ｜ 前提：[チュートリアル](TUTORIAL.md)

シミュレーションが持っている量を登録しておくと、何を・いつ・どこを取り出すかを、設定ファイルだけで変えられます。
このしくみを **Data Export** と呼びます。

| 書く場所 | 決めること |
| --- | --- |
| シミュレーションのコード | 量の名前、全体の格子、各プロセスの担当分 |
| 設定ファイル | 取り出すもの（断面、範囲、最大値、頻度、条件など）と、届け先 |
| 受け手のコード | 届いた配列をどう処理するか |

```text
 simulation (every step)        settings of each connection       viewer

 publish("phi", ...)  ----+---> every: 10, selection: {z: 16} --> port "slice"   (nx, ny)
   each rank passes       |
   the part it owns       +---> reduce: max                   --> port "peak"    (1)
                          |
                          +---> every: 1000, dtype: float32   --> port "archive" (nx, ny, nz)
```

1つの量から、いくつでも別のものを取り出せます。`publish` はステップごとに1回で済みます。

このページの例では、電位 `phi` と電荷密度 `rho`（64×48×32 の3次元格子）、粒子 `particles` を持つシミュレーションを使います。

- [シミュレーションに書くこと](#シミュレーションに書くこと)
- [設定で選べること](#設定で選べること)
- [受け手に届くもの](#受け手に届くもの)
- [粒子のような行の表](#粒子のような行の表)
- [通信とメモリ](#通信とメモリ)

## シミュレーションに書くこと

### 登録する（define）

Contextを開いた後、最初の `wants`・`publish` より前に、量ごとに1回呼びます。

Fortran：

```fortran
integer(c_int64_t) :: grid(3), first(3), owned(3)

grid  = [64, 48, 32]             ! 全体の格子
first = [32*rank, 0, 0]          ! このプロセスの担当分の先頭（0始まり）
owned = [32, 48, 32]             ! 担当分の大きさ
call ctx%define('phi', grid, first, owned, axes=['x', 'y', 'z'], units='V', time_unit='s')
call ctx%define('rho', grid, first, owned, axes=['x', 'y', 'z'])
```

C：

```c
cotocoa_grid grid = {
    .dtype = COTOCOA_FLOAT64, .ndim = 3,
    .shape = {64, 48, 32},         /* 全体の格子 */
    .offset = {32 * rank, 0, 0},   /* このプロセスの担当分の先頭（0始まり） */
    .count = {32, 48, 32},         /* 担当分の大きさ */
    .axes = {"x", "y", "z"}, .units = "V", .time_unit = "s"};
if (cotocoa_define_grid(ctx, "phi", &grid, &error)) cotocoa_abort(ctx, &error);
```

Python：

```python
ctx.define("phi", (64, 48, 32), offset=(32 * rank, 0, 0), shape=(32, 48, 32),
           axes=("x", "y", "z"), units="V", time_unit="s")
```

| 渡すもの | 決まり |
| --- | --- |
| 担当分（`offset` と、大きさ） | 全プロセスの担当分で、格子を**すき間も重なりもなく**覆う。袖領域は含めない。大きさはプロセスごとに違ってよい |
| 担当分が無いプロセス | 大きさを0にする。そのプロセスも `define` は呼ぶ |
| 型 | `float64`（既定）・`float32`・`int32` |
| `axes` | 軸の名前。設定ファイルから、この名前で範囲を指定する。省略時は `x`・`y`・`z` |
| `units`・`time_unit` | 値と時刻の単位。受け手へ伝える注記で、省略できる |

`define` は、プログラムの全プロセスが同じ順序で呼びます。

**使うかもしれない量は、すべて登録しておいて構いません。**
どの接続からも使われない量については、`wants` は偽を返し、`publish` は何もせずに戻ります。

### 毎ステップ渡す（wants と publish）

Fortran：

```fortran
if (ctx%wants('phi', step)) then
  call ctx%publish('phi', phi, step, time=time, offset=first - 1)
end if
```

C：

```c
int wanted;
if (cotocoa_wants(ctx, "phi", step, &wanted, &error)) cotocoa_abort(ctx, &error);
if (wanted) {
    cotocoa_send_options options = cotocoa_send_defaults();
    options.step = step;
    options.has_time = 1;
    options.time = time;
    for (int d = 0; d < 3; ++d) options.offset[d] = grid.offset[d] - 1;
    if (cotocoa_publish(ctx, "phi", &view, &options, &error)) cotocoa_abort(ctx, &error);
}
```

Python：

```python
if ctx.wants("phi", step):
    ctx.publish("phi", phi, step=step, time=time, offset=(first[0] - 1, first[1] - 1, first[2] - 1))
```

**`wants`** は、このステップにその量が要るかどうかを返します。答えは全プロセスで同じです。
要らないステップで、渡す配列を用意する計算（粒子から密度を求める、など）を省くために使います。
配列がいつも手元にあるなら、`wants` を省いて `publish` だけを毎ステップ呼んでも構いません。

**`publish`** の `offset` は、**渡す配列の先頭の要素**が、全体の格子のどの点にあたるかです。
担当分の先頭と同じとは限りません。
上の例では、各軸の両端に袖領域が1点ずつある配列をそのまま渡しているので、担当分の先頭から1を引いています。
担当分だけの配列を渡すなら、`offset` は担当分の先頭と同じです。
省略すると、すべて0になります。

袖領域を渡しても、受け手に届くのは担当分の値だけです。

`publish` は、設定で選ばれた部分をコピーしてから戻ります。戻った後は、配列を書き換えて構いません。

`wants` と `publish` は、プログラムの全プロセスが同じ順序で呼びます。
選ばれた部分を持たないプロセスも呼んでください。そのプロセスは、何も送らずに戻ります。

### 必要な範囲だけを計算する（needed）

断面しか要らないのに、全体の値を計算するのは無駄になることがあります。
`needed` は、このステップの `publish` が読む範囲（格子点の箱）を返します。`wants` の後に呼びます。

Fortran：

```fortran
integer(c_int64_t) :: low(3), size(3)
real(c_double), allocatable :: work(:, :, :)

if (ctx%wants('rho', step)) then
  call ctx%needed('rho', low, size)
  allocate (work(size(1), size(2), size(3)))
  if (size(1) > 0) call compute_density(low, work)      ! 箱の中だけを計算する
  call ctx%publish('rho', work, step, offset=low)
  deallocate (work)
end if
```

Python：

```python
if ctx.wants("rho", step):
    box = ctx.needed("rho")                     # (先頭, 大きさ)。このプロセスに要る点が無ければ None
    low, size = box if box else ((0, 0, 0), (0, 0, 0))
    ctx.publish("rho", compute_density(low, size), step=step, offset=low)
```

Cでは `cotocoa_needed(ctx, "rho", low, size, &error)` です。
箱は、常に3つの軸について返ります。登録した格子が2次元なら、3つ目の軸は先頭が0、大きさが1です。
要る点が無いプロセスでは、大きさがすべて0になります。

## 設定で選べること

接続に次の項目を書きます。組み合わせて使えます。何も書かなければ、全体を毎ステップ取り出します。

| 項目 | 選ぶもの | 格子 | 行の表 |
| --- | --- | --- | --- |
| [`every`・`start`・`stop`](#いつ取り出すかeverystartstop) | ステップ | ○ | ○ |
| [`selection`](#範囲を選ぶselection) | 格子の範囲、または列の値の範囲 | ○ | ○ |
| [`reduce`](#1つの値や低い次元にまとめるreduce) | 最小・最大・合計・平均 | ○ | |
| [`points`・`line`](#点や線の上の値を取り出すpointsline) | 点や線の上の値 | ○ | |
| [`columns`・`sample`](#設定で選ぶcolumnsselectionsample) | 列と、行の間引き | | ○ |
| [`dtype`](#型を変えるdtype) | 届ける型 | ○ | ○ |
| [`trigger`](#条件が成り立ったときtrigger) | 取り出す条件 | ○ | ○ |
| [`delivery: latest`](#受け手が遅いときdelivery-latest) | 受け手が遅いときの扱い | ○ | ○ |

書ける値の一覧は[設定ファイル](CONFIGURATION.md#取り出しの項目)にあります。

### いつ取り出すか（every・start・stop）

```yaml
connections:
  - from: simulation.phi
    to: viewer.phi
    every: 100
    start: 1000
    stop: 5000
```

ステップ1000から5000まで、100ステップごとに取り出します。`stop` のステップも含みます。
`start` を省くと0から数えるので、`every: 100` だけなら0、100、200、… です。
ステップは、`wants` と `publish` に渡した番号です。

### 範囲を選ぶ（selection）

軸の名前ごとに、格子点の番号（0始まり）で範囲を書きます。書かなかった軸は全体です。

```yaml
connections:
  - from: simulation.phi          # z = 16 の断面。届く配列は (x, y) の2次元
    to: viewer.plane
    selection: {z: 16}
  - from: simulation.phi          # x = 10〜50 を4点おき、y は末尾の8点
    to: viewer.region
    selection: {x: [10, 50, 4], y: [-8, -1]}
```

| 書き方 | 意味 |
| --- | --- |
| `z: 16` | その1点。**軸は無くなり**、配列の次元が1つ減る |
| `z: [4, 20]` | 4から20まで。**両端を含む** |
| `z: [4, 20, 2]` | 4から20まで、2点おき |
| `z: -1` | 末尾の点。負の数は末尾から数える |
| `z: [16, 16]` | 16の1点だけだが、軸は大きさ1で残る |

すべての軸を1点に決めると、要素が1つの1次元配列が届きます。軸の名前は `value` です。

### 1つの値や低い次元にまとめる（reduce）

```yaml
connections:
  - from: simulation.phi          # 全体の最大値
    to: viewer.peak
    reduce: max
  - from: simulation.rho          # xとyについて合計し、zの分布にする
    to: viewer.profile
    reduce: {op: sum, over: [x, y]}
  - from: simulation.phi          # 一部の範囲の平均
    to: viewer.center
    selection: {x: [24, 40], y: [16, 32], z: [8, 24]}
    reduce: mean
```

`min`・`max`・`sum`・`mean` から選びます。
範囲に NaN（非数）が1つでもあれば、結果も NaN になります。
`over` に書いた軸についてまとめ、残りの軸の配列が届きます。`over` を省くと、1つの値になります。
`selection` と一緒に書くと、選んだ範囲の中でまとめます。
`mean` は格子点の値の単純な平均で、体積などの重みは付きません。

### 点や線の上の値を取り出す（points・line）

```yaml
connections:
  - from: simulation.phi          # 決まった点の値
    to: viewer.probes
    points: [[32, 24, 16], [10.5, 24, 16], [32, 24, 0.25]]
  - from: simulation.phi          # 2点を結ぶ線の上の、等間隔の100点
    to: viewer.line
    line: {from: [0, 24, 16], to: [63, 24, 16], count: 100}
```

座標は格子点の番号で、小数も書けます。格子点の間の値は線形補間します。
届くのは、点の数だけ要素を持つ1次元配列です。軸の名前は `point` です。
負の数で末尾から数えることはできません。

### 型を変える（dtype）

```yaml
connections:
  - from: simulation.phi
    to: archive.phi
    every: 1000
    dtype: float32
```

`dtype: float32` にすると、`float64` の量を単精度にして送ります。送る量が半分になります。
省略時は登録した型のままです。
例外として、`int32` の量の `sum`・`mean`・`points`・`line` は `float64` で届きます。

### 条件が成り立ったとき（trigger）

```yaml
connections:
  - from: simulation.phi
    to: viewer.event
    every: 10
    trigger: max(rho, z=[0, 4]) > 3.0
```

10ステップごとに、z = 0〜4 の範囲で `rho` の最大値を調べ、3.0より大きいときだけ `phi` を取り出します。

比べる値は、`演算(量)` か `演算(量, 軸=範囲, ...)` と書きます。

- **演算**は、`min`・`max`・`sum`・`mean` のどれかです。
- **量**は、同じプログラムが `define` した格子のポート名です。取り出す量と同じでも構いません。
- **範囲**は、`z=16` のような1点か、`z=[0, 4]`・`z=[0, 30, 2]` のような範囲です。[`selection`](#範囲を選ぶselection) と同じ意味で、省くと全体になります。

条件は `and`・`or`・`not` と括弧でつなげます。複数の量も使えます。

```yaml
    trigger: max(rho, z=[0, 4]) > 3.0 and not (min(phi) < -10 or mean(phi) > 5)
```

書き方の決まりは[条件の書き方](#条件の書き方)にあります。

判定に使う量も、`wants` で尋ねて `publish` してください。
上の例では、`rho` の `wants` も10ステップごとに真になります。

判定に使う量のどれかの範囲に NaN（非数）があれば、条件が成り立ったものとして取り出します。計算が壊れたことに、受け手が気づけるようにするためです。

判定には全プロセスの値を集めます。シミュレーションはその結果を待たずに先へ進み、次に取り出すステップまでに出ていなければ、そこで待ちます。
条件を満たした配列は、結果が出た後に、CoToCoAの関数（`wants`・`publish`・`send`・`flush`・`close` など）を呼んだときに送られます。

このため、`trigger` の接続があるときは、`wants`・`publish`・`flush` を、`MPI_Allreduce` のような集団通信と同じに扱ってください。

- **`flush` も全プロセスで呼びます。** rank 0だけが呼んで、ほかのプロセスがrank 0からの通信を待っていると、どちらも進みません。
- **ほかのプロセスを待たせたまま、先のステップへ進まないでください。** たとえば、あるプロセスが2ステップ分を `publish` してから相手に送信し、
  相手はそれを受信してから `publish` する計算は、止まります。

毎ステップ、全プロセスが同じ場所で `wants` と `publish` を呼ぶ普通の計算では、気にする必要はありません。
`buffer_slots` は2以上にします（既定は2）。

### 受け手が遅いとき（delivery: latest）

```yaml
connections:
  - from: simulation.phi
    to: viewer.plane
    selection: {z: 16}
    delivery: latest
```

既定では、受け手の処理が遅れると `publish` が待ちます。取り出したものは、必ずすべて届きます。
`delivery: latest` にすると、受け手が追いつかないステップは取り出さず、シミュレーションは待ちません。
選び方は[受信が追いつかないとき](DELIVERY.md)で説明しています。

### 組み合わせの決まり

- ステップを選び（`every` など）、範囲を選び（`selection`）、まとめる（`reduce`）、の順に効きます。
- `points`・`line` は、`selection`・`reduce` と一緒に使えません。`points` と `line` は、どちらか一方です。
- `reduce`・`points`・`line` は格子だけ、`columns`・`sample` は行の表だけで使えます。
- `send`・`borrow`・`submit` で送る接続には使えません。配列は、渡したとおりに届きます。

`cotocoa check` で分かるのは、書き方の誤りです。
軸の名前や範囲が格子に合っているかは、実行して `define` を呼んだときに確かめられ、合っていなければ理由を表示して止まります。

## 受け手に届くもの

`publish` した1ステップ分は、**全プロセスの分が1つにまとまった配列**として届きます。これを **フレーム** と呼びます。

```python
for message in ctx.receive():
    with message:
        print(message.step, message.port, message.axes, message.array.shape)
        print(message.coordinates)
```

[`App`](APP.md) の関数やメソッドに渡る `frame` も、同じものです。

| 属性 | 内容 |
| --- | --- |
| `message.array` | 取り出した配列 |
| `message.axes` | 配列の各軸の名前 |
| `message.coordinates` | 格子の軸ごとに、取り出した点の番号（辞書）。平均などでまとめた軸は入らない |
| `message.grid_shape`・`message.grid_axes` | 登録された格子全体の大きさと軸の名前 |
| `message.step`・`message.time` | `publish` に渡したステップと時刻 |
| `message.units`・`message.time_unit` | 登録した単位 |
| `message.source_port` | 取り出し元の量の名前（`define` に渡した名前） |
| `message.reduce` | `"max"` など、まとめ方。`reduce` を書いていなければ `None` |

64×48×32 の格子 `phi` から取り出したとき、届くものは次のとおりです。

| 設定 | `axes` | 配列の形 | `coordinates` |
| --- | --- | --- | --- |
| （なし） | `('x', 'y', 'z')` | (64, 48, 32) | x・y・z：それぞれ 0, 1, 2, … |
| `selection: {z: 16}` | `('x', 'y')` | (64, 48) | x・yと、z：`[16]` |
| `selection: {x: [10, 50, 4]}` | `('x', 'y', 'z')` | (11, 48, 32) | x：`[10, 14, …, 50]` など |
| `reduce: max` | `('value',)` | (1,) | なし |
| `reduce: {op: mean, over: [z]}` | `('x', 'y')` | (64, 48) | x・y |
| `points:`（3点） | `('point',)` | (3,) | x・y・z：それぞれ3点の座標 |

`coordinates` は格子点の番号です。物理的な座標にするには、受け手で格子間隔を掛けてください。

```python
x = message.coordinates["x"] * dx
```

軸の順序はどの言語でも同じです（[軸の順序](CONCEPTS.md#軸の順序はどの言語でも同じ)）。
画像にするときは、多くの描画関数が第1軸を縦に描くので、`message.array.T` のように転置します。

FortranとCでの取り出し方は、[Fortran](GUIDE-FORTRAN.md#受信する)・[C](GUIDE-C.md#受信する)のガイドにあります。

## 粒子のような行の表

粒子のように、プロセスごとに数が違い、毎ステップ変わるものは、**行の表**として登録します。
1つの粒子が1行、位置や速度が列です。

### 登録して渡す

Python：

```python
ctx.define_rows("particles", ["x", "y", "z", "vx", "id"], id="id")

if ctx.wants("particles", step):
    ctx.publish_rows("particles", {"x": x, "y": y, "z": z, "vx": vx, "id": id}, step=step)
```

列は、同じ長さの1次元配列です。型は `float64`・`float32`・`int64`・`int32` から、列ごとに選べます。

`id` には、粒子を識別する整数の列の名前を書きます。
識別列は64ビット整数のまま届くので、大きな番号も丸められません。
識別する列が無ければ、`id` を省きます。

FortranとCでは、3つに分けて呼びます。
配列をコピーせずに場所だけを伝えるので、粒子の構造体の配列からそのまま取り出せます。

Fortran：

```fortran
type :: particle
  real(c_double) :: x, y, z, vx
  integer(c_int32_t) :: species
  integer(c_int64_t) :: id
end type
type(particle), allocatable, target :: p(:)      ! target 属性が要る

call ctx%define_rows('particles', ['x ', 'y ', 'z ', 'vx', 'id'], id_column=5)

if (ctx%wants('particles', step)) then
  call ctx%rows_begin('particles', step, &
      [ctca_column_of(p%x), ctca_column_of(p%y), ctca_column_of(p%z), &
       ctca_column_of(p%vx), ctca_column_of(p%id)], &
      filters=[ctca_row_filter(ctca_column_of(p%species), 1.0_c_double, 1.0_c_double)])
  call ctx%rows_scan('particles', 0, 1_c_int64_t, size(p, kind=c_int64_t))
  call ctx%publish_rows('particles', step)
end if
```

C：

```c
typedef struct { double x, y, z, vx; int32_t species; int64_t id; } particle;

const char *const names[] = {"x", "y", "z", "vx", "id"};
if (cotocoa_define_rows(ctx, "particles", 5, names, 4, "", &error)) cotocoa_abort(ctx, &error);

const cotocoa_column columns[5] = {
    {&p->x,  COTOCOA_FLOAT64, sizeof(particle), 1.0},
    {&p->y,  COTOCOA_FLOAT64, sizeof(particle), 1.0},
    {&p->z,  COTOCOA_FLOAT64, sizeof(particle), 1.0},
    {&p->vx, COTOCOA_FLOAT64, sizeof(particle), 1.0},
    {&p->id, COTOCOA_INT64,   sizeof(particle), 1.0}};
const cotocoa_row_filter ions = {{&p->species, COTOCOA_INT32, sizeof(particle), 1.0}, 1.0, 1.0};
cotocoa_send_options options = cotocoa_send_defaults();
options.step = step;
if (cotocoa_rows_begin(ctx, "particles", step, columns, 1, &ions, 1, &error) ||
    cotocoa_rows_scan(ctx, "particles", 0, 0, count, &error) ||
    cotocoa_publish_rows(ctx, "particles", &options, &error)) cotocoa_abort(ctx, &error);
```

| 呼び出し | すること |
| --- | --- |
| `rows_begin` | このステップの列の場所を、登録した順に伝える |
| `rows_scan` | 指定した範囲の行から、設定に合うものを選ぶ。通信はしない |
| `publish_rows` | 選んだ行を送る |

- **列**（Fortranの `ctca_column_of`、Cの `cotocoa_column`）には、値に掛ける係数（`scale`）を付けられます。
  正規化した速度を物理単位で渡したいときなどに使います。識別列には係数は掛かりません。
- **`filters`** は、設定より前に効く条件です。書いた列の値が下限以上・上限以下の行だけが対象になります。
  上の例では、`species` が1の粒子だけを渡します。無効になった粒子の行を除くときにも使えます。
- Fortranの `rows_scan` は行を1から数え、Cは0から数えます。

### スレッドで選ぶ

`rows_scan` は、複数のスレッドから同時に呼べます。
`rows_begin` の `lanes` にスレッド数を渡し、スレッドごとに違うレーン番号（0始まり）で呼びます。

```fortran
call ctx%rows_begin('particles', step, columns, lanes=omp_get_max_threads())
!$omp parallel private(lane, first, last)
lane = omp_get_thread_num()
first = lane*n/omp_get_num_threads() + 1
last = (lane + 1)*n/omp_get_num_threads()
call ctx%rows_scan('particles', lane, first, last - first + 1)
!$omp end parallel
call ctx%publish_rows('particles', step)
```

`rows_begin` と `publish_rows` は、並列領域の外で1回ずつ呼びます。
1つのスレッドが、同じレーンで何度呼んでも構いません。

### 設定で選ぶ（columns・selection・sample）

```yaml
connections:
  - from: simulation.particles    # 速い粒子の位置だけ
    to: viewer.fast
    every: 10
    columns: [x, y, z]
    selection: vx > 2.0
  - from: simulation.particles    # およそ100個に1個を、毎回同じ粒子で
    to: viewer.tracks
    sample: 100
    dtype: float32
```

| 項目 | 意味 |
| --- | --- |
| `columns` | 届ける列と、その順序。省略時はすべての列 |
| `selection` | 届ける行の条件。列の値を数と比べ、`and`・`or`・`not` でつなぐ。届けない列にも書ける |
| `sample: N` | およそN行に1行へ間引く。識別列があれば、**毎回同じ粒子**が選ばれるので、軌跡を追える。識別列が無ければ、N行ごとに1行を取る |
| `dtype` | `float64`（既定）か `float32`。識別列は、どちらでも64ビット整数で届く |

`selection` には、列ごとの範囲も書けます。`{vx: [2.0, 5.0], species: 1}` は、`2.0 <= vx <= 5.0 and species == 1` と同じです。

### 条件の書き方

行の表の `selection` と、`trigger` の条件は、Pythonの式と同じ書き方です。

```yaml
selection: vz > 0 and not (10 <= x <= 50 or species == 2)
trigger: max(rho, z=[0, 4]) > 3.0 or min(phi) < -10
```

- 1つの比較は、列の名前（`trigger` では `max(rho)` のような値）と数を、`<`・`<=`・`>`・`>=`・`==`・`!=` で比べます。
  `10 <= x < 50` のように、両側から挟めます。列と列は比べられません。計算式（`vx*vx` など）も書けません。
- `not`、`and`、`or` の順に強く結び付きます。括弧で変えられます。
- 1つの条件に書ける比較は64個（`10 <= x < 50` は2個と数えます）、`trigger` で使える値（演算・量・範囲の組）は16個までです。
- 条件の中に `#` のコメントは書けません。名前に `-` を含む列や量と、`in` のようなPythonの予約語と同じ名前は使えません。
- `selection` では、値が NaN の行は、`!=` のほかの比較を満たしません。`not` は比較の結果を反対にするので、
  NaN の行は `not x > 3` を満たします。
- 識別列と64ビット整数の列は、桁を落とさずに比べます。
- 条件の全体は、YAMLでは引用符なしで書けます。`{...}` の中に書くときは、`"..."` で囲んでください。

格子の `selection` には、条件は書けません。取り出すのは、いつも軸に沿った箱だからです。
離れた2つの断面のように、箱で表せない範囲は、接続を2つに分けて取り出します。

### 受け取る

```python
for message in ctx.receive("tracks"):
    with message:
        x = message.column("x")
        ids = message.column("id")        # int64
        print(message.step, message.columns, message.array.shape)
```

`message.array` は、(行の数, 列の数) の2次元配列です。列の名前は `message.columns` で分かります。
行は、プロセスの順に並びます。選ばれた行が無いステップでも、行の数が0の配列が届きます。

`message.column(名前)` は、1つの列を返します。
識別列は、`message.array` では列と同じ浮動小数点数に丸められているので、番号として使うときは必ず `message.column` で取り出してください。

## 通信とメモリ

- 各プロセスは、担当分のうち選ばれた部分だけをコピーし、受け手へ直接送ります。
  シミュレーションの1つのプロセスに全体が集まることはありません。
- `reduce` では、各プロセスが自分の範囲をまとめた結果だけを送ります。
- コピーを置く場所は、接続ごとに `buffer_slots`（既定は2）個です。
  1個の大きさは、そのプロセスの担当分のうち選ばれた部分の大きさです。
- 受け手では、フレーム全体の大きさのメモリが要ります。大きすぎるときは、範囲を絞るか、間隔を空けて取り出します。
- 1つのフレームの要素数の上限は 2,147,483,647 です。
- 転送がいつ進むかは[届くまでの時間](CONCEPTS.md#届くまでの時間)で説明しています。

## 次に読むもの

- 言語ごとの書き方と手続きの一覧 → [Fortran](GUIDE-FORTRAN.md)・[C](GUIDE-C.md)・[Python](GUIDE-PYTHON.md)
- 受け手を複数のプロセスで動かす・ステップをまたいで処理する → [受け手を1つのプロセスのように書く](APP.md)
- 複数の相手へ届ける → [複数の配列・複数の相手とつなぐ](CONNECTIONS.md)
- シミュレーションの入力ファイルに設定も書けるようにする → [入力ファイルに書く [export]](EXPORT-TABLE.md)
- 起動のしかた → [起動と実行状態の確認](RUNNING.md#設定を渡す3つの方法)
