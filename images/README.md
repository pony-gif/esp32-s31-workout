# Red Hare 5（赤兔五号）实拍素材库

本目录集中存放**实拍照片与演示视频**，各级 README 按逻辑引用；新增素材请同时更新下表与引用处。

## 一、照片

| 文件名 | 内容 | 引用位置 |
|---|---|---|
| `red-hare-5-board.jpg` | 整机正面：4.3" 800×480 RGB 屏点亮**工厂测试主页**（`Red Hare 5` / `LCD/Camera/Audio/SD`） | 仓库根 `README.md` 首图与 2.4；`factory_demo/README.md` 首图与第八节 |
| `red-hare-5-whole.jpg` | 整机 3/4 视角：屏 + 可调角度摄像头支架 + 喇叭 + RedHare5 PCB 层叠 | 根 `README.md` 图 1-1（1.1）；`factory_demo/README.md` 第八节 |
| `red-hare-5-pinout.jpg` | PCB 正面：**树莓派 40P 扩展接口**、`LCD RGB` 排线座、TF 卡座、摄像头 FPC、USB2.0 HOST、按键 / MIC / 喇叭座 | 根 `README.md` 图 3-2（3.1）；`factory_demo/README.md` 第八节 |
| `red-hare-5-pcb.jpg` | PCB 背面丝印：板名 `赤兔五号 V01 / Red Hare 5`、`ESP32-S31 AIoT 模块化科创平台`、**Raspberry Pi 40P ↔ LCD-spi 引脚对照表** | 根 `README.md` 图 3-1（3.1）；`factory_demo/README.md` 第八节 |
| `red-hare-5-camera-angle.jpg` | 摄像头**安装角度**特写（白色可调支架 + FPC，电气与固件未改） | 根 `README.md` 图 2-2（2.2（4））；`factory_demo/README.md` 第八节 |
| `正面操作照片.jpg` | 触摸操作实拍：咖啡机演示 `Customize` 页，手指点按即响应 | 根 `README.md` 图 2-1（2.2（3））；`factory_demo/README.md` 第二节 |
| `和小智对话画面截图.jpg` | 小智 AI 语音对话**画面截图**（截取自视频实录，用于示意 mp4 实际画面） | 根 `README.md` 图 8-1（8.2）；`factory_demo/README.md` 第八节 |

## 二、视频

| 文件名 | 体积 | 内容 | 引用位置 |
|---|---|---|---|
| `小智对话视频实录1.mp4` | ≈ 5.5 MB | 实机演示实录 1 | 根 `README.md` 8.2；`factory_demo/README.md` 第八节 |
| `小智对话视频实录2.mp4` | ≈ 12 MB | 实机演示实录 2 | 同上 |

> Markdown 不内嵌播放 mp4，README 中以链接形式给出，点击下载后用本地播放器观看；
> 发布平台若支持 `<video>` 标签，可写成 `<video src=".../小智对话视频实录1.mp4" controls width="720"></video>`。
> 两段视频的**画面截图**见上表（一、照片）中的 `和小智对话画面截图.jpg`（根 `README.md` 图 8-1）。

## 三、新增素材约定

1. **命名**：照片 `red-hare-5-<部位或主题>.jpg`（如 `red-hare-5-pinout.jpg`）；视频 `小智对话视频实录N.mp4` 或 `<主题>-<序号>.mp4`。
2. **规格**：单张照片宽度 1000–1600 px、体积 < 500 KB；视频单段 < 50 MB（Gitee 单文件上限 100 MB）。
3. **引用写法**：从仓库根 `README.md` 引用 → `![说明](factory_demo/images/<文件名>)`；从 `factory_demo/README.md` 引用 → `![说明](images/<文件名>)`。
4. **新增后同步**：本表、根 `README.md` 第八节、`factory_demo/README.md` 第八节。

