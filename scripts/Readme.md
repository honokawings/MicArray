# Windows 发布

在与 Qt 套件匹配的编译环境中，从仓库根目录运行以下命令。脚本会配置 Release 构建，编译主程序和所有 CTest 测试目标，待测试通过后再部署 Qt 运行库。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\package-release.ps1
```

首次构建可指定 Qt 安装位置和新的构建目录。

```powershell
.\scripts\package-release.ps1 -BuildDir build\release -CMakePrefixPath "D:\Qt\6.11.1\mingw_64"
```

`-NoZip` 只生成可运行目录。若同一份代码、配置及工具链已有通过的测试结果，可使用 `-SkipTests`。发布清单 `RELEASE.txt` 会记录本次是否执行测试。

默认输出位于 `dist\MicArray-Release-<时间>-<随机标识>\`，同名 ZIP 位于其旁。每次运行独立暂存，部署和压缩成功后才发布。失败时可在本次生成的 `.staging-*` 目录查看已有的部署文件。

解压后运行 `MicArray.exe`。发布包包含 Qt 运行库、插件、发布清单和管理员密码配置脚本。

## 开发者模式

初始管理员密码为 `admin`。通过“设置 → 开发者模式”登录后，在“设置 → 修改管理员密码”中更改当前 Windows 用户的密码。已有机器级密码的部署使用机器级密码登录，修改它需要相应的写入权限。

如需为机器上的所有用户统一设置密码，以管理员身份打开 Windows PowerShell，切换到解压后的目录并执行以下命令。

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\admin\set-developer-password.ps1
```

从源码部署时，使用 `scripts\set-developer-password.ps1`。机器级配置位于 64 位注册表 `HKLM\SOFTWARE\MicArray\MicArray\developer`，其中保存随机盐和 PBKDF2-SHA256 密码校验值。每次启动应用都进入普通模式。在应用中选择“开发者模式…”并输入密码后可访问开发工具，选择“退出开发者模式”即可重新锁定。

## 模拟服务端

`tools/mock_device_server.py` 默认使用 `--audio-fps 240`。每帧 200 个采样点时对应约 48 kHz 的模拟采样节奏，联调压力较大时可降低该参数。
