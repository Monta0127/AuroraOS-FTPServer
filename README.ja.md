# FTP Server for AuroraOS

[English](README.md) | 日本語

ニンテンドー3DS用カスタムOS **AuroraOS**（[TeamAuroraOS/AuroraOS](https://github.com/TeamAuroraOS/AuroraOS)）で動く、
SDカードをWi-Fi経由で公開するFTPサーバーアプリです。C SDK（`AURC`形式）で書かれています。

```
3DS (このアプリ) ── Wi-Fi ── PC / スマホ の FTPクライアント (FileZilla, curl, Finder, WinSCP ...)
```

## 使い方

1. `FTPServer.bin` を SDカードの `SD:/Aurora/Apps/C/` に置く（ビルド方法は下記）
2. 3DSの **Settings > Wi-Fi** でネットワークを保存しておく
3. Home Menuから **FTPServer** を起動する（Files/Terminalからでも可）。最初のWi-Fi接続に約25秒かかります
4. 上画面に表示される `ftp://192.168.x.x` に、同じ画面のユーザー名・パスワードで接続する

| 操作 | |
|---|---|
| **B** / **START** | サーバーを止めて戻る |
| **HOME** | Home Menuに戻る（接続は閉じられます） |

* **FileZilla**: **サイトマネージャー**で登録し、「一般」タブでプロトコル「FTP」・暗号化「プレーンFTP」（TLSは非対応）、
  「転送設定」タブで **「同時接続数を制限する」にチェックして最大接続数を 1** にしてください。
  FileZillaは転送のときに2本目の接続を開きますが、3DSは同時に1つの接続しか受けられないため、そのままだと
  `ETIMEDOUT`（接続タイムアウト）で転送に失敗します（フォルダの一覧表示や名前の変更は1本目だけで済むので動きます）。
  クイック接続だと制限をかけられないので、サイトマネージャーを使ってください
* **コマンドライン**: `curl -u aurora:パスワード ftp://192.168.x.x/` ／ `curl -T 手元のファイル ftp://…/Aurora/Apps/C/x.bin -u …`
* **macOS Finder**: 「サーバへ接続」→ `ftp://192.168.x.x`（Finderは読み取り専用で、書き込みにはFileZillaなどが必要です）

## 画面

* **上画面**: 接続先（`ftp://IP:ポート`）、ユーザー名とパスワード、接続状態（色つきの点）、転送中のファイルの名前・進み具合・速度。右上に時刻とバッテリー、左下に終了の操作と、ビルド番号（小さく）
* **下画面**: 最近の操作の一覧（▼ダウンロード / ▲アップロード＋サイズ、＋フォルダの作成、×削除、▶名前変更・移動。フォルダは名前の末尾に `/`、名前変更は `旧名 » 新名`、別フォルダへの移動は `名前 » 移動先`、転送の失敗は赤）。**X** で通信の生ログに切り替え（調べものをするとき用。**十字キーの上下**でスクロール、押し続けると連続、**左右**で1ページずつ。もう一度Xで戻る。画面の左下に小さく案内が出ます。直近200行まで、全部は `ftpd.log`）
* 画面は、内容が変わったときだけ描き直します（バッテリーを食わず、転送の邪魔をしないため）

## 自動更新（PCからSDカードにコピーしなくてよくなる）

アプリは起動時に、同じWi-Fi上のMacの小さなHTTPサーバーへ新しいビルドがないか確認し、あれば自動でダウンロードして自分自身を差し替えます。

```
Mac:  ./build.sh  →  dist/ に署名つきで公開  →  tools/serve.sh（動かしっぱなし）
3DS:  FTPServerを起動 → 新ビルドを検知 → ダウンロード → 検証 → 差し替え → 「Updated!」→ もう一度起動
```

1. **初回だけ** `FTPServer.bin` をSDカードの `Aurora/Apps/C/` にコピーする
2. Macで `tools/serve.sh` を実行して、動かしたままにする（初回、macOSが「受信接続を許可しますか」と聞いたら許可）
3. コードを直したら Macで `./build.sh`。3DSで FTP Server を起動すると、更新を検知して入れ替わり、「Updated!」と出る。**もう一度起動すると新しいビルド**になる（上画面の `build ...` で確認できる）

* **起動時に更新を飛ばす**: **L** を押しながら起動する。常にやめるなら `ftpd.ini` に `update=0`
* **サーバーのアドレス**: `build.sh` を実行したMacのLAN内IPが、ビルド時に埋め込まれます（`UPDATE_URL=... ./build.sh` で指定可）。MacのIPが変わったら、`ftpd.ini` の `update_url=` を書き換えるか、ビルドし直して手でコピーする
* **サーバーに繋がらないとき**: 数秒で「Update check failed」と出て、そのままFTPサーバーが起動します
* **前のビルドに戻す**: 更新のたびに古い版が `FTPServer.bin.bak` として残ります。`.bin` と入れ替えれば戻せます
* **署名**: 更新はHMAC-SHA256で署名され、署名が合わない版（改ざん、同じネットワーク上の偽サーバー）は入れません。鍵は `tools/update.key`（初回ビルドで自動生成され、全ビルドに埋め込まれる）。**このファイルを消すと、すでに3DSに入っているアプリが新しいビルドを拒否します**（その場合は手動コピーが必要）
* 更新が成功しても、実行中の古い版はそのまま動き続けます（アプリはRAMに読み込まれているため）。差し替わるのは次の起動からです
* 仕組み: `src/autoupdate.c`（更新の判定・検証・差し替え）、`tools/publish.py`（署名とマニフェスト）、`tools/update_server.py`（3DSのダウンロードが使うRangeリクエストに対応した小さなサーバー）

## 設定

初回起動時に `SD:/Aurora/Apps/C/FTPServer/ftpd.ini` が作られます。**パスワードはランダムな6桁**で、上画面に表示されます。
編集したら、アプリを起動し直してください。

```ini
port=21
user=aurora
pass=123456
anonymous=0     ; 1: パスワードなしで誰でも入れる（信頼できるネットワークでのみ）
readonly=0      ; 1: ダウンロードのみ（アップロード・削除・名前変更を拒否）
```

> **注意**: SDカード全体（`/Aurora`、`AURORAOS.BIN` を含む）が読み書きできます。FTPからOS本体を消したり上書きすると、
> 3DSが起動しなくなることがあります。公共のWi-Fiでは使わないでください（FTPは暗号化されません）。

## ビルド

`FTPServer.bin` を作るには **devkitARM**（`arm-none-eabi-gcc`）が必要です。AuroraOSのSDKが devkitARM の newlib/libsysbase に依存しているため、
Arm公式のGNUツールチェーンなど別のものでは通りません。

1. [devkitPro](https://devkitpro.org/wiki/Getting_Started) をインストールし、`dkp-pacman -S 3ds-dev`（または `devkitARM`）で devkitARM を入れる
2. このフォルダの隣に AuroraOS が必要です（このリポジトリには `../AuroraOS` として取得済み）:
   `git clone https://github.com/TeamAuroraOS/AuroraOS ../AuroraOS`
3. ```sh
   export DEVKITPRO=/opt/devkitpro
   export PATH=$DEVKITPRO/devkitARM/bin:$PATH
   ./build.sh
   ```
4. できた `FTPServer.bin` を `SD:/Aurora/Apps/C/` へコピー

AuroraOS本体が **Beta 8（ARM11コア127以降）** 以上である必要があります（2本目のTCPチャネルとlistenを使うため）。
古いと、画面に "AuroraOS too old" と出ます。

## 対応しているFTPコマンド

`USER PASS QUIT NOOP SYST FEAT OPTS HELP` ／ `PWD CWD CDUP` ／ `TYPE MODE STRU` ／
`PASV EPSV PORT EPRT`（パッシブ・アクティブ両対応）／ `LIST NLST MLSD` ／ `RETR STOR APPE REST`（中断再開）／
`SIZE MDTM` ／ `DELE MKD RMD RNFR RNTO` ／ `ABOR STAT SITE ALLO`

制限:

* **同時に接続できるクライアントは1つ**です（3DSのWi-Fiコアが同時に受けられる制御接続が1本のため）
* TLS（FTPS/SFTP）は非対応です
* `TYPE A`（ASCII）でも改行の変換はせず、バイナリと同じに送ります
* 蓋を閉じるとアプリが一時停止します（その間にコアが接続を切ります）。再開後はクライアントを接続し直してください
* 日付は3DS本体の時計（タイムゾーンなし）で表示されます

## 仕組み

FTPは**制御接続とデータ接続の2本**を同時に使いますが、C SDKのBSDソケットはアプリ全体でTCP接続1本しか持てません
（`sdk/README.md` の *Sockets*）。一方、ARM11 Wi-Fiコア（127以降）自体は**2本のTCPチャネル**を持ち、どちらも `listen` できます
（`docs/wifi.md` の *A second connection, and listening*）。そこでこのアプリはソケット層を通さず、OSの `AppNet`/`WifiTcp` を直接使います。

```
チャネル0  制御接続   ポート21でlisten
チャネル1  データ接続  PASV: 空きポートでlisten ／ PORT: クライアントへ接続
```

```
src/
  main.c         画面表示、設定ファイル、メインループ
  ftp.c / ftp.h  FTPプロトコル（ネットワークにもOSにも依存しない状態機械）
  ftpnet.h       「2本のTCPチャネル」の抽象インターフェース
  net_aurora.c   ftpnet.h の3DS実装（appnet_tcp_*_channel / wifi_tcp_*）
host/
  net_posix.c    ftpnet.h のPC実装（テスト用）
  sim_core.c     ARM11コアの模擬（net_aurora.c を実物のままPCで動かす）
  test_ftp.py    ftplib と curl による自動テスト
```

## 実機で問題が出たとき

* アプリは動作の記録を **`SD:/Aurora/Apps/C/FTPServer/ftpd.log`**（毎回上書き）に書きます。コマンド、接続の開閉、データ接続の終わり方（`status`、未ACKのバイト数、経過時間）が時刻つきで入ります。FTPで取得できます。
* Macからデータ接続の挙動を調べるスクリプト: `python3 host/probe_device.py 192.168.x.x ユーザー パスワード`
  （MLSD/LIST/NLST/RETR/STOR のそれぞれで、データが何バイト届き、FINで終わったかRSTで終わったかを表示します）

### 実機での初回結果（2026-12-05）

制御接続（ログイン、PWD、PASV）は動作。MLSDで「150」「226」まで返ったが、FileZillaがデータ接続でECONNRESETを受けた。
コア（`src/os/WiFi11.c` の `tcp_end`）は、FINが3秒以内に正常完了しないとRSTを送るため、それを避ける変更（送信データが全てACKされてからFINを要求する）と、
原因を特定するための診断ログを追加した。

**原因（推定）と対処**: コンソールのWi-Fiは、データが443バイト以上のTCPセグメントを送れません（SDIO CMD53バイトモードの長さ欄が9ビットで、
128バイト単位に切り上げた長さが512を超えると途切れる）。アプリは未送達（未ACK）のデータを440バイトまでに制限して回避しています
（実験用に `ftpd.ini` の `window=`（バイト数、0は上限なし）で変えられます。440を超える値は大きなダウンロードが壊れるので、上画面に赤い警告が出ます）。詳細とOS側の修正案: [`docs/wifi-large-segments.md`](docs/wifi-large-segments.md)

## テスト（PC上）

```sh
host/build_update_test.sh && python3 host/test_update.py     # 自動更新（署名、改ざん・偽サーバー拒否、Range対応サーバー）
```


```sh
host/build_host.sh && python3 host/test_ftp.py                       # プロトコル部（POSIXソケット）
host/build_sim.sh  && FTPD_BIN=$PWD/host/build/ftpd_sim python3 host/test_ftp.py   # 3DS用通信層を模擬コア上で
```

環境変数で模擬コアの挙動を変えられます: `SIM_CLOSE_MS`（FINの完了にかかる時間）、`SIM_ALIVE_MS`（ウォッチドッグ）、
`SIM_LISTENER_ABORT_HANG=1`（listenerへのリセットをコアが無視する最悪ケース）、`TEST_IDLE_S`（放置テスト）。

### 何を確認したか

| | |
|---|---|
| ✅ 確認済み | FTPプロトコル全体（ftplib・curlで、アップ/ダウンロード、一覧、再開、アクティブ/パッシブ、中断、パス脱出の拒否、読み取り専用、パスワード失敗）。AddressSanitizer/UBSan付き |
| ✅ 確認済み | `net_aurora.c` のロジック（チャネル選択の規律、解放、ウォッチドッグへの追従、クローズ遅延）を**模擬コア**上で |
| ✅ 確認済み | devkitARM 16.1.0 で警告なしにビルドでき、`AURC` 形式の `FTPServer.bin`（約210 KB）ができること |
| ✅ 確認済み | **実機（New 3DS）での動作**。2チャネル同時使用、listen、実際のWi-Fi。FileZillaからの一覧・アップロード・ダウンロード・名前変更・移動 |

模擬コアは `docs/wifi.md` の記述から作った**想定**であり、実際のコアが同じ挙動をする証明にはなりません（実機では上の通り確認済みです）。
実機で動かないときは、画面下の **Log** と上画面のエラー表示（"Not connected to Wi-Fi" / "AuroraOS too old" など）が手がかりになります。

## 作者・クレジット・ライセンス

作者: **Monta0127**（Copyright (C) 2026 Monta0127）

**クレジット**

- **[AuroraOS](https://github.com/TeamAuroraOS/AuroraOS)**（AuroraOSチーム）: このアプリが動くカスタムOSと、ビルドに使っているC SDK。Wi-Fiコアの2本目のTCP接続とlisten（Beta 8、コア127以降）を使っています。開発に関わるすべての方に感謝します。
- AuroraOSの**Wi-Fiドライバ**（全ての通信がここを通ります）は、ath6klドライバを元に、**Octoblimp** さんが3DSに移植したものです。

**ライセンス**

**GNU GPL v3** で配布しています（[LICENSE](LICENSE)）。AuroraOS C SDKでビルドするため、AuroraOSの一部（ランタイムとネットワークのコード）がアプリに入っており、そのためソースを公開しています。それらの部分は元のライセンスのままです（Wi-Fi・ネットワークのコードはGPL-2.0、BearSSLはMIT、newlibはBSD系）。詳しくは[AuroraOSのライセンス表記](https://github.com/TeamAuroraOS/AuroraOS#license)を見てください。
