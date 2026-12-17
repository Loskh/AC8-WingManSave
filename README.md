# AC8-WingManSave

为《皇牌空战 8》（Ace Combat 8）在 **WINGMAN AUTOSETUP（僚机自动编成）** 菜单中新增一个选项：**「使用上次僚机配置」 / "USE LAST WINGMAN SETUP"**。

当玩家在机库手动选择好僚机机体、涂装、徽章和部件并进入出击确认（Standby）界面后，本 Mod 会自动记录该次手动配置。下次到达僚机菜单时，只需选择新增选项即可一键恢复上次手动配置的僚机编队并直接进入 Standby 界面，无需每次重复选择。

![菜单预览](./assets/preview.jpg)

## 功能特性

- **自动记录手动配置**：仅在手动配置僚机后进入 Standby 时保存，使用游戏自带 AutoSetup 或本 Mod 恢复配置时不会覆盖已保存记录。
- **跨重启持久化**：默认保存至 Mod 目录下的 `wingman_save.ini`（可在 `config.ini` 中关闭为仅本次会话有效）。
- **按僚机角色与槽位双维度匹配**：优先按僚机角色（Baxter / Tasha / Coster / Kate）恢复，若无对应记录则回退按槽位匹配；若某关存在强制指定机型（`ForceSelectedPlaneID != -1`）或当前存档未拥有该机型，自动回退至游戏 AutoSetup 的默认机型，避免卡死。
- **多语言自适应**：根据游戏当前界面语言自动显示简体中文、繁体中文、日文或英文，也支持在 `config.ini` 中自定义文案。
- **纯虚表 Hook 实现**：仅替换 `ULiveMenuHangarSquadWidget` 与 `ULiveMenuHangarStandbyWidget` 的 3 个虚表槽位，不修改 `.srdata` 代码字节，支持热卸载恢复。

## 安装方法

1. 确保已为《皇牌空战 8》安装 **UE4SS**（游戏 `Game\Binaries\Win64\` 目录下存在 `ue4ss\` 文件夹）。
2. 将本项目构建输出目录（包含 `dlls\main.dll`、`config.ini`、`enabled.txt`）复制到：
   ```text
   <游戏目录>\Game\Binaries\Win64\ue4ss\Mods\AC8WingManSave\
   ```
3. 启动游戏即可自动加载（由 `enabled.txt` 启用，无需修改 `mods.txt`）。

## 配置说明（`config.ini`）

- `Language`：`auto`（自动检测，默认）、`zh-CN`、`zh-TW`、`ja`、`en`
- `PersistToDisk`：`1` 持久化保存到 `wingman_save.ini`；`0` 仅在内存中保留当前会话配置
- `ShowWhenEmpty`：`1` 尚无记录时显示灰置不可选提示；`0` 尚无记录时不显示该选项
- `DebugLog`：`1` 输出详细运行日志到 `AC8WingManSave.log`；`0` 仅记录错误
- `[Text]`：`ButtonLabel`、`ButtonDescription`、`EmptyDescription` 可选留空使用本地化默认文本

## 从源码构建

需要安装 Visual Studio（带 MSVC x64 C++ 工具链），在项目根目录执行：

```powershell
.\build.ps1
```

如需同时部署到游戏目录：

```powershell
.\build.ps1 -Deploy
```

---

# English Overview

A native UE4SS C++ mod for **Ace Combat 8** that adds a **"USE LAST WINGMAN SETUP"** entry to the **WINGMAN AUTOSETUP** (`ULiveMenuHangarSquadWidget`) menu.

- Captures your manually selected wingman planes, skins, emblems, and parts when entering the `Standby` menu (`bIsAutoSetup == 0`).
- Lets you restore the saved setup in one click from the `WINGMAN AUTOSETUP` menu on subsequent sorties and jump straight to `Standby`.
- Automatically respects mission-forced aircraft (`ForceSelectedPlaneID != -1`) and falls back gracefully if a saved aircraft is not owned in the active save.
- Pure vtable-pointer hooking in `.xcode` (3 slots only) with clean `uninstall_mod` restoration.
