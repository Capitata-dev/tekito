# TEKITO のインストール

## インストーラーでインストールする

`TEKITO-1.2.2-full-installer.exe` を実行し、使用許諾に同意するとインストールが始まります。

- **日本語入力を追加する** を選ぶと、日本語の辞書と言語データ（約 232 MB）が GitHub のリリースからダウンロードされ、チェックサムを確認したうえでインストールされます。TEKITO は日本語のキーボード一覧に追加されます。
- 日本語を選ばない場合は英語のキーボード一覧に追加されます。日本語はあとから設定画面で追加できます。
- **AI で変換を見直す** を選ぶと、軽量 AI モデル（約 360 MB）もあわせてダウンロードされます。
- Microsoft Edge WebView2 Runtime が必要です（Windows 11 には標準で含まれています）。見つからない場合はインストーラー上に案内が表示されます。
- インストール後は、使用中のアプリを再起動するか、一度サインアウトしてサインインし直してください。
- `Win+Space` で TEKITO を切り替えられます。入力モードは、日本語キーボードでは半角/全角、US キーボードでは Alt+\`（設定画面で任意のキーに変更可能）で切り替えられます。
- 設定画面はスタートメニューの「TEKITO Settings」から開けます。AI モデルは、設定画面の「システム」からも後からダウンロードできます。

## ZIP から手動でインストールする

`TEKITO-1.2.2-full.zip` を展開し、展開先のフォルダーで管理者として PowerShell を開いて次のコマンドを実行してください。

```powershell
Set-ExecutionPolicy -Scope Process Bypass -Force
.\verify-package.ps1
.\install.ps1
```

日本語も追加する場合は `-Japanese $true` を指定してください。オフラインで導入する場合は、同じリリースの `TEKITO-1.2.2-japanese-data.zip` を事前にダウンロードし、`-JapaneseDataPath` にそのパスを指定してください（チェックサムも自動で照合されます）。

```powershell
.\install.ps1 -Japanese $true
.\install.ps1 -JapaneseDataPath C:\Downloads\TEKITO-1.2.2-japanese-data.zip
```

英語のキーボード一覧にも TEKITO を残したい場合は、`-KeepEnglishProfile $true` を指定してください。

インストール後の状態は、次のコマンドで確認できます（環境への変更は行われません）。

```powershell
.\scripts\verify-installed.ps1
```

本体は `%ProgramFiles%\TEKITO`、言語データは `%LOCALAPPDATA%\TEKITO\data` に配置されます。ユーザー辞書・学習データ・設定は `%LOCALAPPDATA%\TEKITO\user.db` に保存されます。

## アンインストール

Windows の「設定」→「アプリ」→「インストールされているアプリ」から TEKITO を選び、「アンインストール」を実行してください。アンインストール時に、ユーザー辞書をドキュメントフォルダーへ書き出すかどうかを選べます。本体・言語データ・辞書・学習データ・設定はすべて削除され、使用中のファイルは次回のサインイン時に削除されます。

PowerShell からアンインストールする場合は、展開したフォルダーで管理者として `.\uninstall.ps1` を実行してください。辞書・学習データ・設定もまとめて削除する場合は `-RemoveUserData`、削除前に辞書を書き出す場合は `-ExportTo <フォルダー>` を指定してください。

## 注意

- 入力内容が外部へ送信されることはありません。ネットワークを使うのは、日本語データ・選択した場合の AI モデル・設定画面でオンにした郵便番号データのダウンロードのみです。
- インストーラーにはコード署名がないため、Windows SmartScreen や組織のポリシーにより確認画面が表示されたり、実行がブロックされたりすることがあります。
- ライセンスは `TEKITO_LICENSE.md` と `LICENSING.md`、プライバシーの扱いは `PRIVACY.md` を参照してください。
