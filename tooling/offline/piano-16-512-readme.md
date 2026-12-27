# 小米平板 8 Pro · 16 GB + 512 GB · 音频与相机更新

**先看 [中文安装说明与官方下载](docs/zh-CN/piano-16-512.md)**。这是给已装好 macOS 27.3（26C5035r）的同一台平板用的私有更新包。请勿上传或转发。压缩包中没有系统、启动或分区镜像，也没有设备身份、校准文件、个人数据或密码。

**如果本机已完成 AV 更新**，在平板解压根目录运行 `/bin/bash tablet/Camera.command --check`，然后打开 Photo Booth 切换前后摄像头。无需重复安装。下方双扬声器改用上游常规增益上限，初次试听请从 30%～35% 开始。

1. 在 Mac 上核对下载目录里的 ZIP 校验值。解压后进入本目录，执行 `LC_ALL=C /usr/bin/shasum -a 256 -c SHA256SUMS`。
2. 把 `tablet/Client2.command` 复制到平板。用平板终端执行 `bash Client2.command --state "$HOME/tablet.state"`。如果缺少插件，请先看安装说明。不要把这个状态文件发给别人。
3. 将状态文件拷回 Mac。启动 Docker Desktop，双击 `Mac/Build.command`，依次选择上一次成功启动的个人 RAM 文件、当前 LUN0 主 GPT 头备份、状态文件和输出目录。首次需要联网准备 Debian 工具，校验和生成阶段断网运行。
4. 所有检查通过后，输出目录会出现 `ram/piano-16-512.img`、构建记录和校验表。仅按安装说明临时启动，原启动文件用于回退。生成器不会连接设备或刷机。
5. 仍使用旧版相机时，先用本版启动文件启动，再按[相机更新与验证](docs/zh-CN/piano-16-512.md#相机更新与验证)迁移应用和项目开机清单。扩展开关需本人确认。只有启动文件无法更新已装在 Data 上的旧版扩展。

接收隔空投送时，先在接收端打开对应目录下的 `Piano AirDrop Progress.app` 并选择接收文件夹。进度来自系统提供的事件。最终以落盘文件大小和 SHA-256 为准。

首次安装请从 [官方输入表](docs/zh-CN/piano-16-512.md) 开始。没有本人已验证的 RAM 文件、持久数据或分区表备份时，请停在准备阶段。不要借用他人的启动文件。

[公开源码和维护说明](https://github.com/2211898719/Snapdragon8Elite-Hackintosh/tree/release/piano-16-512) · [隔空投送实测范围](docs/drivers/airdrop-evidence.md)
