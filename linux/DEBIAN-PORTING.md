# D 線總結（R1–R8 一頁）— TailRemote Debian 13 移植

> 基線：上游 v2.1.0-3-g4c511b3（AGPL-3.0）。原型樹 `/root/workspace/tr-work/d-debian/`，commits `45a129e`(R2) `4f3cf85`(R3) `e8a9a6b`(R6) `7d4695e`(R7)（本文件即隨 dw/debian-port 分支入庫）。
> 證據等級：全部本地 ARM64 Ubuntu proot（無 GPU/無圖形 session）→ 實機結論一律 **BLOCKED-EXTERNAL**，下表「已驗證」指本地建置/單測/Xvfb 層級。
> 佇列任務：`983e2b16-c7ba-435b-a51d-df2af3afe2d6` @DEBIAN 已落庫 published 未被 claim（2026-12-15T18:16Z 複查無變化，待對帳）。

## 架構差距（R1，證據 REPORT.md）

上游 Linux = Hyprland 專屬：擷取僅 `wlr-screencopy`、顯示枚舉/虛擬顯示/DPMS 全走 `hyprctl`、輸入僅 `wlr-virtual-pointer`、剪貼簿僅 `wl-copy`、UI 僅 `wlr-layer-shell`、service `WantedBy=hyprland-session.target`。X11/portal 零命中。編碼誠實：僅 NVENC（直接 dlopen、SHM-only）+ VA-API（dlopen、LP 優先、跳 NVIDIA 節點）兩硬編、**無軟編 fallback**（`encoder=none` 誠實）；VA-API SHM 路徑含 CPU 色轉（E5≠全硬），Opus 為 CPU 軟編分開標示。建置相依與發行版無關（ARM64 114/114 + ctest 7/7 本機已證）。

## 成果一覽（每項可追證據路徑）

| 輪 | 成果 | 證據路徑 |
|---|---|---|
| R1 | 差距分析+Arch→Debian 對照+編碼誠實表+建置草案 | `REPORT.md`、`build-debian13-x86_64.sh`、`debian/` |
| R2 | X11 後端（XDamage+XShm/XGetImage fallback、Xrandr 枚舉、XTest 輸入、xclip）；DISPLAY 分派零回歸；Xvfb 1920×1080 紅幀+指標 delta 0 | `REPORT-R2.md`、`x11-frame.png` sha `1f272d3d…`、`xvfb-test-pass.log`、commit `45a129e` |
| R3 | Portal 後端三層（純 FSM/GIO 傳輸/PipeWire 轉接+RD 輸入）；節點 DEBIAN 查證存在（trixie amd64+RTX5060Ti+常駐 executor，無 inventory 列） | `REPORT-R3.md`、commit `4f3cf85`、`probe-debian-node.dw` |
| R4 | 單次派工探測（544→查證未落庫→補發落庫）；節點未 claim（pin 制消費面）；判讀條件表 | `REPORT-R4.md`、`r4-*.log`、`probe-r4-payload.dw.txt` sha `6e6fdbfb…` |
| R5 | 操作者一頁執行序 + Portal 核對清單 P1–P10 + 佇列備忘 | `ON-NODE-SESSION.md`、`QUEUE-TASK-MEMO.md`、`REPORT-R5.md` |
| R6 | node_id 接入 fail-closed、handle_token+ReadVersion、modifier 協商/拒絕/stride 守衛 | `REPORT-R6.md`、commit `e8a9a6b`、FSM 43 斷言 |
| R7 | restore_token 0600 持久化（複用上游 atomic 寫）、三路徑 FSM（免彈窗/首次/失效回退） | `REPORT-R7.md`、commit `7d4695e`、FSM 66 斷言+store 12 項 |
| R8 | .deb 重建全驗（39 項/md5 全 OK/sha `69b3999a…`）、CI 草案 | `REPORT-R8.md`、`tailremote_2.0.0_arm64.deb`、`debian-build.yml` |

全程回歸基準：PORTAL ON/OFF 雙組建置 + ctest（R7/R8 起 11/11，含 xvfb wrapper、portal_fsm、token_store，以各輪 REPORT 為準）。

## BLOCKED-EXTERNAL 缺口清單（實機前必辦，勿本地冒稱）

1. **節點探測/圖形 session**：DEBIAN hostname/IP/OS 精確版/合成器/GPU 驅動/portal 套件現況未知；佇列任務待節點側納 pin 或維護 session（`ON-NODE-SESSION.md` 執行序），遠端不代設、不繞迴環。
2. **Portal 簽名值**：Notify stream 型別/state、按鈕對照、RD restore_token 鍵位（P1/P2/P7）待 gir/libportal/live introspect 核對（清單 REPORT-R5 §3）。
3. **Portal 運行值**：streams 形狀、modifier 實際集合、EnumFormat 現實、免彈窗是否生效、授權文案、輸入語意（P3/P5/P6/P8/P9）待 GNOME/KDE session。
4. **硬編 E2E**：NVENC（RTX 5060 Ti 候選）/VA-API 在真 session 的 `encoder=` 欄位與幀率——本地恆 `encoder=none`（誠實）。
5. **amd64 正式建構**：.deb 已驗 ARM64 結構；x86_64 產物待實機或 fork CI（附錄）首跑。

## 附錄：debian-build.yml 轉交說明（請 Lead 轉交 A 線）

- **檔案位置**：草案現存 `tailremote-integration/agents/d-debian/debian-build.yml`（72 行，YAML 已驗）；合入目標 = fork `.github/workflows/debian-build.yml`（隨 D 線碼進 dw 分支 TREE）。
- **註冊序**：① A 線將 D 線碼（tr-work 四 commit 樹）合入 fork dw 分支並放入本 workflow 檔；② 註冊掃描：依 A 線 R3/R5 既定先例，workflow 檔需上 fork 預設分支 main 才完成註冊（main trivial commit 例外已入 FORK-POLICY 附錄 C，由 A 線帳號主體執行，D 線不代行）；③ 以 `workflow_dispatch` 手動觸發驗 matrix 雙組（PORTAL ON/OFF）綠燈後，再啟用 push/PR paths 觸發。
- **與既有 ci-checks 分工（不重複）**：`ci-checks.yml` 的 `build-linux` job（archlinux:base-devel 容器、pacman 依賴清單）維持上游 Arch 路徑回歸（web/tailrtc 雙後端 + Arch host 建置測試），其 pacman 清單未含 glib/x11 開發件 → 合入 D 線碼後該 job 的 Portal/X11 會自動停用（僅警告），屬預期、勿改該 job（改則與上游 Arch 覆蓋重複）。`debian-build.yml` 專責 Debian 13 原生建置 + PORTAL ON/OFF 矩陣 + Xvfb ctest，為唯一 Debian 證據源；兩者路徑觸發有交集（linux/**）但驗證面不重複（Arch 上游 vs Debian 移植）。
- **合入注意**：workflow 內 apt 清單須與 `debian/control` Build-Depends 同步（本草案已對齊）；artifact 僅傳 binary（不產 .deb，deb 正式封裝另走 `debian/rules` dh 路徑，見 REPORT-R8 §2 缺失清單）；unsigned fork build 須明示（沿用 A 線 release 口徑）。
