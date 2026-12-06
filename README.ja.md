# FTP Server for AuroraOS

ニンテンドー3DSをFTPサーバーにします。PCやスマホから、好きなFTPクライアントで、Wi-Fi経由でSDカードのファイルをやり取りできます。

[English](README.md) | 日本語

[AuroraOS](https://github.com/TeamAuroraOS/AuroraOS) 用のアプリです。C言語で、AuroraOSのC SDKを使って書かれています。

## 機能

- SDカード全体のファイルとフォルダの、閲覧・ダウンロード・アップロード・名前変更・移動・削除
- パッシブ／アクティブモード、中断した転送の再開、`LIST` / `NLST` / `MLSD` に対応。FileZilla、WinSCP、Cyberduck、lftp、curl などで使えます
- ユーザー名と、初回起動時に作られるランダムなパスワード（簡単に変更できます）。読み取り専用モードも選べます
- 上画面には、必要なものだけを表示します: 接続先のアドレス、ログイン情報、状態、転送中のファイル、時計、バッテリー
- 下画面には、クライアントの操作を一覧で表示します: ダウンロードとアップロードしたファイル、作ったフォルダ、削除・名前変更・移動したもの（**X** で生のログに切り替わり、十字キーでスクロールできます）

## 必要なもの

- AuroraOS **Beta 8** 以降（Wi-Fiコアの2本目のTCP接続とlistenを使うため。コア127以降）
- **設定 > Wi-Fi** に保存したWi-Fiネットワーク

## インストール

`FTPServer.bin` を `SD:/Aurora/Apps/C/` にコピーします（aShopからも入れられます）。ホームメニューから **FTPServer** を起動します。

## 使い方

1. アプリを起動します。上画面に `ftp://<アドレス>:21`、ユーザー名、パスワードが表示されます。
2. PCやスマホから、そのアドレス、ユーザー名、パスワードで接続します。暗号化なしのFTP（TLSなし）を使ってください。
3. **B** でサーバーを止めます。**HOME** でホームメニューに戻ります。

**FileZilla:** *サイトマネージャー* に3DSを登録し、*転送設定* タブで **同時接続数を制限する** にチェックを入れ、**1** にします。FileZillaは転送用に2本目の接続を開きますが、3DSは受け付けられません（「制限」を参照）。この設定がないと、フォルダの一覧は見られても、転送がタイムアウトします。

`curl -u aurora:パスワード ftp://<アドレス>/` と `curl -T file.bin -u aurora:パスワード ftp://<アドレス>/file.bin` は、そのまま使えます。

## 設定

初回起動時に `SD:/Aurora/Apps/C/FTPServer/ftpd.ini` が作られます:

```ini
port=21
user=aurora
pass=123456      ; 初回起動時はランダム
anonymous=0      ; 1: パスワードなしで誰でも入れる（信頼できるネットワークでのみ）
readonly=0       ; 1: ダウンロードのみ
```

Filesアプリかパソコンから編集して、アプリを起動し直します。

## 制限

- **同時に使えるクライアントは1つ。** 3DSのWi-Fiコアは制御用の接続を1本しか受け付けず、2本目のTCP接続はファイルのデータに使われます。2つ目のクライアントは、すぐに `421` で断られます。FileZillaは、それを受けて最初の接続に切り替えます（それでも転送がタイムアウトするときは、サイトマネージャーの接続数の制限を1にしてください）。
- **速度は約50 KB/s。** 3DSのWi-Fiのコードは、データが442バイトを超えるTCPセグメントを送れません（SDIOバイトモードの長さ欄が9ビットのため）。そのため、アプリはACKが返っていない（送信中の）データを最大440バイトに抑えています。詳細とAuroraOSへの修正案: [docs/wifi-large-segments.md](docs/wifi-large-segments.md)
- **暗号化なし**（FTPS/SFTPには非対応）: 信頼できるネットワークで使ってください。`/Aurora` や `AURORAOS.BIN` を含むカード全体を読み書きできます。
- `TYPE A`（ASCII）はバイナリとして扱います。バイトは変更されません。
- 本体のフタを閉じるとアプリは一時停止します。開けたあとにもう一度接続してください。

## ビルド

[devkitARM](https://devkitpro.org/wiki/Getting_Started)（`arm-none-eabi-gcc`）と、このフォルダの隣にあるAuroraOSのクローンが必要です:

```sh
git clone https://github.com/TeamAuroraOS/AuroraOS ../AuroraOS
export DEVKITPRO=/opt/devkitpro
export PATH=$DEVKITPRO/devkitARM/bin:$PATH
./build.sh --release 1.0.0      # -> release/FTPServer.bin
```

## 開発

- `./build.sh`（`--release` なし）は開発用ビルドを作り、署名つきのマニフェストと一緒に `dist/` に置きます。`tools/serve.sh` で配信すると、3DSのアプリは起動時にPCから自分で更新します（HMAC署名。`tools/update.key` は最初のビルドで作られ、共有してはいけません）。公開用ビルドにはこの仕組みはありません。
- テストはPC上で、本物のFTPクライアント（Pythonの `ftplib`、curl）を相手に行います: `host/build_host.sh && python3 host/test_ftp.py`。3DS用の通信層は、`host/build_sim.sh` で模擬Wi-Fiコア上で動かせます。自動更新は `host/test_update.py` でテストします。
- `host/probe_sizes.py` と `host/probe_device.py` は、PCから実機の3DSを調べます。

構成: `src/ftp.c` はプロトコル（3DSに依存しない）、`src/net_aurora.c` はWi-Fiコア上の2チャネルTCP層、`src/main.c` は画面です。

## クレジットとライセンス

作者: **Monta0127**。Copyright (C) 2026 Monta0127.

**クレジット**

- **[AuroraOS](https://github.com/TeamAuroraOS/AuroraOS)**（AuroraOSチーム）: このアプリが動くカスタムOSで、ビルドに使っているC SDKです。アプリは、Wi-Fiコアの2本のTCP接続とlistenのサポート（Beta 8、コア127以降）を使っています。開発に関わるすべての方に感謝します。
- AuroraOSの**Wi-Fiドライバ**（すべての転送がここを通ります）は、ath6klドライバが元で、**Octoblimp** さんが3DSに移植したものです。

**ライセンス**

アプリは **GNU GPL v3** で配布しています（[LICENSE](LICENSE)）。AuroraOSのC SDKでビルドするため、AuroraOSの一部（ランタイムとネットワークのコード）がアプリに入っており、そのためオープンソースです。それらの部分は元のライセンスのままです: Wi-Fiとネットワークのコードは GPL-2.0、BearSSL は MIT、newlib は BSD系です。[AuroraOSのライセンス表記](https://github.com/TeamAuroraOS/AuroraOS#license)を見てください。
