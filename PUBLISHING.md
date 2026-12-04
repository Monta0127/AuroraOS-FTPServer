# 公開の手順（GitHub と aShop）

## 0. 公開用のビルドを作る

```sh
export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM PATH=/opt/devkitpro/devkitARM/bin:$PATH
./build.sh --release 1.0.0
```

`release/FTPServer.bin` ができます。**開発用の `./build.sh`（`--release` なし）のビルドは公開しないでください。**
更新用の署名鍵と、あなたのMacのIPアドレスが埋め込まれています。公開用ビルドには入っていません。

公開する前に、そのファイルを3DSで動かして確認します（SDカードの `Aurora/Apps/C/FTPServer.bin` に上書きして起動。上画面の右下の番号が `1.0.0` になっていればOK）。

## 1. GitHub

1. https://github.com/new で、**空のリポジトリ**を作る（名前の例: `AuroraOS-FTPServer`、Public。README・.gitignore・ライセンスは追加しない）
2. このフォルダ（`FTPServer`）で、次を順に実行（`<アカウント>` と `<リポジトリ>` は書き換える）:

```sh
git init -b main
git add .
git status
```

`git status` の一覧に、**`tools/update.key`、`src/build_info.h`、`dist/`、`release/` が出ていない**ことを必ず確認する（出ていたら止めて教えてください）。

```sh
git commit -m "FTP Server for AuroraOS 1.0.0"
git remote add origin https://github.com/<アカウント>/<リポジトリ>.git
git push -u origin main
```

3. GitHubのリポジトリの **Releases > Draft a new release**:
   - Tag: `v1.0.0`、Title: `1.0.0`
   - 説明: 「First release.」
   - **`release/FTPServer.bin` を添付**（ファイル名は `FTPServer.bin` のまま）
   - Publish release

ライセンスは **GPL-3.0**（`LICENSE`）です。AuroraOSのコードがアプリに入るので、ソースを公開する形で配布するのが条件です。

## 2. AuroraOS公式サイト（aShop）

1. https://account.aurora3ds.xyz/developer にログインして **Publish a new app**
2. 各欄に、[`store/listing.md`](store/listing.md) の値を入れる（そのまま貼れる英文があります）
   - Icon は `store/icon.png`（48×48、3 KB）
   - App file は `release/FTPServer.bin`
   - GitHub repository に `<アカウント>/<リポジトリ>` を入れると、以降は **GitHubでリリースを作る（`.bin` を添付）だけ**で、1時間以内に新バージョンとして反映されます
3. 規約のチェックボックスは、規約（Terms）を読んだうえで**ご自身で**チェックして、Publish
4. Auroraチームが確認して（通常1日以内）、全ての本体に表示されます

**あとから変更できない欄**: Store address（`ftp-server`）と File name on the SD card（`FTPServer.bin`）。決めたら慎重に。

## 3. 更新するとき

1. コードを直し、バージョンを上げて `./build.sh --release 1.0.1`
2. GitHubで `v1.0.1` のリリースを作って `release/FTPServer.bin` を添付（GitHub連携済みなら、aShopへは自動で反映）
3. 連携しないなら、aShopの「My apps」から新しいバージョンをアップロード（Version は毎回新しく）

## メモ

- 自分の3DSで開発を続けるなら、開発用ビルド（自動更新あり）をそのまま使えます。aShop版を入れると自動更新はなくなります。
- 3DSのWi-Fiの不具合（443バイト以上のTCPセグメントが送れない）は、AuroraOS本体の問題です。`docs/wifi-large-segments.md` と `docs/wifi-large-segments.patch` を、AuroraOSのリポジトリ（Issue）やDiscordで報告すると、修正されて速くなる可能性があります。
