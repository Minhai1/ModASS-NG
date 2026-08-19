ModASS-NG 0.7.6 完整适配版 MPC-HC

请双击：START-MPC-HC-ModASS-NG.cmd

不要启动 C:\Program Files\MPC-HC\mpc-hc64.exe；它是未包含 ModASS-NG
选项的官方原版。

启动适配版后进入：
选项 -> 播放 -> 输出 -> 字幕渲染器 -> ModASS-NG

当前播放适配使用同名外置 ASS：
example.mkv
example.ass

两者必须位于同一目录并保持相同的主文件名。

本完整版本包含 LAV Splitter、LAV Video、LAV Audio 和 MPC Video Renderer，
支持 HEVC Main10、10-bit 4K MKV 等原 Lite 版本无法打开的格式。

0.7.6 显示一致性改进：
- Windows 下使用与 VSFilterMod 相同的 GDI 分段推进宽度和行高，同时保留
  HarfBuzz 排版与 FreeType 字形光栅化；
- 居中字幕现在以 ASS 左右边距之间的可用区域为中心；
- 同层双语/卡拉 OK 碰撞间距改用 GDI 字符单元高度，不再按较小的可见
  像素框紧贴排列；
- 目标帧日文为 533x47 px（VSFilterMod 538x44），罗马音为 687x41 px
  （VSFilterMod 694x39），横向位置最大相差 4 px、第二基线相差 3 px；
- 240 帧目标测试为 14.93 ms/帧，并确认继续使用 d3d11-compute；
- 修复 ASS 字号被直接当作 FreeType 像素、导致整体约大三分之一的问题；
- 按每个字体的实际上升部/下降部度量换算字号，微软雅黑、Arial、思源黑体
  等不同字体在相同 ASS 字号下更接近 VSFilterMod；
- 目标卡拉 OK 对照帧的罗马音行宽由 919 px 修正到 689 px，VSFilterMod
  同帧为 694 px；
- 更新包内 D3D 编译器，避免计算着色器初始化失败后退回 CPU；目标字幕
  120 帧测试为 16.65 ms/帧，并确认使用 d3d11-compute；
- 修复 UTF-8 BOM 导致 PlayResX/PlayResY 未读取的问题；
- 支持 WrapStyle 0-3、逐行 \\q0-\\q3、\\N 硬换行与 \\n 软换行；
- 按左右边距进行 VSFilter 风格自动换行，并保持每行原有对齐；
- 支持 \\k、\\K、\\kf、\\ko 卡拉 OK 时序与扫色；
- 动态卡拉 OK 的日文、罗马音同层字幕也会自动分开基线；
- 正确解析 \\rStyleName 与 \\fnFont Name；
- 保留 ASS 原有左、中、右对齐，并避免中日双语重叠。
