# GBA BGM Player（DS版） v0.3.1

初代DS / DS Lite で、GBAソフトの曲を自動でさがして一覧から聞ける自作ソフトです。

- **カートリッジ直接モード**：Slot-2（GBAスロット）に刺したカートリッジを直接読んで鳴らします。
- **ROM選択モード**：microSD の `.gba` ファイルを選んで鳴らします（日本語のファイル名・フォルダ名もOK）。自分のカートリッジから自分で作ったファイルを使ってください。

対応しているのは任天堂標準の音源ドライバー（通称 Sappy / M4A / MP2K）を使っているソフトです。それ以外のソフトは「曲は見つかりませんでした」と表示されます。

このソフトは曲のデータ・ROM・音源を一切含んでいません。音はすべて、手元のカートリッジ（またはファイル）の中にある楽譜と音色を読んで、その場で作っています。カートリッジにもセーブにも書き込みません。

詳しい説明（仕組み・確かめたこと）: https://hack.soraxiom.com/ （GBA BGMプレイヤーの記事）

## 確かめたこと

| 項目 | 状態 |
|---|---|
| 曲表の検出（パソコン上、`host/render.c`） | ポケモン ルビー・サファイア・ファイアレッド・リーフグリーン・エメラルド（日本版）で検出。スーパーマリオアドバンス4 は「見つからない」 |
| 自作テスト曲ROM（`host/test.gba`）の再生（パソコン上） | 確認済み（GitHub Actions でも毎回確認） |
| DS実機での再生 | 作者の初代DSで、修正前の版（v0.3.0）を使用。v0.3.1 は実機では未確認 |
| DSi / 3DS | Slot-2 が無いので、ROM選択モードだけ（未確認） |

### v0.3.1 の変更

- 音源の設定（サンプリング周波数・同時発音数・音量）を探すとき、曲を始める関数そのものの命令を設定値と取り違えていたのを直しました。ポケモン5本では 31536Hz・8音・音量1 と読んでいたのが、13379Hz・5音・音量12 になります。
- カートリッジの中身を microSD に保存する機能（調査用）を外しました。

## 入れ方

1. [Releases](../../releases) から `gbabgm.nds` をダウンロードし、DS用の microSD カード（R4 系・DSpico など）にコピーします。GitHub Actions が、タグを付けたときに devkitPro の公式のビルド環境で作っています。
2. DSのメニューから `GBA BGM Player` を起動します。

カートリッジ直接モードでは、再生画面で **START** を押すとカートを入れ替えられます（音を止めてから抜き差し→Aで次のカートを読む）。カートが抜かれたのを見つけたときも自動でこの画面になります。電源が入ったままの抜き差しは、まれにセーブが壊れることがあります。大事なセーブのカートは電源を切って交換してください。

## 操作

| ボタン | 動き |
|---|---|
| ↑↓ | 曲を選ぶ |
| ←→ / L R | 1ページ移動 |
| A | 再生 |
| B | 停止（ファイル選択では上のフォルダへ） |
| X | 自動で次の曲へ ON/OFF（2回ループしたらフェードして次へ） |
| Y | 「BGMだけ」と「全部（効果音も）」の切り替え |
| START | （カートリッジ直接モードの再生画面で）カート入れ替え／（最初の画面で）終了 |
| SELECT | ひとつ前の画面へ |

- 曲番号はゲーム内の曲番号（song table の番号）そのままです。
- 「BGMだけ」は、3トラック以上の曲がいちばん多い音楽プレイヤー番号（P0 など）で、重複していない曲だけを出しています。効果音や重複曲も見たいときは Y で「全部」にしてください。
- 最初の1回はROM全体から曲の一覧表をさがすので、大きいソフトだと時間がかかります。結果は microSD の `/gbabgm/cache.txt` に覚えるので、2回目からはすぐ始まります。最後に開いたフォルダは `/gbabgm/lastdir.txt` に覚えます。

## ビルド

```
make -C ds          # devkitARM（devkitPro）、libnds・maxmod・libfat
```

パソコンでの確認用:

```
gcc -O2 -o render host/render.c core/*.c -lm
python3 tools/make_test_rom.py host/test.gba   # 自作のテスト曲ROMを作り直す
./render host/test.gba                         # 曲表の検出結果と曲の一覧
./render host/test.gba 0 10 out.wav            # 0番の曲を10秒WAVに書き出す
```

## 中身

- `core/` … 曲表の自動検出（`mp2k_scan.c`）、再生部（`mp2k_player.c`：シーケンス・エンベロープ・PSG音源をソフトで再現）、音色の読み込みと展開（`mp2k_cache.c`）。機種に依存しないC。
- `ds/` … DS用の画面・ファイル選択・Slot-2読み込み（libnds + maxmod）。
- `host/render.c` … パソコンで曲をWAVに書き出す確認用。
- `tools/make_test_rom.py` … 確認用の自作テスト曲ROM（`host/test.gba`）を作る。市販ソフトのデータは含みません。
- `tools/mkfont.py` … 東雲フォント12ドット（パブリックドメイン）から `ds/source/font_data.c` を作る。

## ライセンス

MIT（`LICENSE`）。日本語フォントのデータは東雲フォント（パブリックドメイン）から作っています。ビルドには devkitPro の libnds・libfat・maxmod を使います（それぞれのライセンスに従います）。

GBA・ニンテンドーDS は任天堂の商標です。このソフトは任天堂とは関係ありません。

---

## English

A homebrew for the original Nintendo DS / DS Lite that finds the songs inside a GBA game and plays them from a list. It reads the cartridge in Slot-2 directly, or a `.gba` file on the microSD card (use files you made from your own cartridges). Only games built on Nintendo’s standard sound driver (MP2K, a.k.a. Sappy / M4A) are supported.

No game data is included. The sequencer, envelopes and the GB-style PSG channels are re-implemented in C (`core/`), and every note is rendered from the score and instruments stored in your own cartridge. It never writes to the cartridge or its save.

Build with `make -C ds` (devkitARM). `host/render.c` renders a song to WAV on a PC, and `tools/make_test_rom.py` builds a tiny self-made test ROM. MIT licensed.
