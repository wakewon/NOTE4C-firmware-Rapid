# 参与墨序 InkAgenda 开发

日常开发和拉取请求使用开发仓库的 `dev` 分支。正式仓库的 `main` 记录每次确认发布的源码，用户可以按标签找到对应的镜像。[开发仓库](https://github.com/wakewon/NOTE4C-firmware-Rapid) · [正式仓库](https://github.com/wakewon/InkAgenda)

## 本地验证

安装 ESP-IDF v6.0 后，在仓库根目录运行以下命令。打包脚本会检查整包内的应用与独立应用镜像是否逐字节一致。涉及网页、存储、语音或同步的修改，可按模块运行对应的主机回归。[环境与刷写说明](README.md#固件) · [测试命令](firmware/tests/README.md)

```bash
python3 firmware/tests/firmware_images_test.py
bash .github/scripts/test-promote-release.sh
python3 firmware/scripts/package.py
```

真机检查按键与联网时，分别验证刷机后的首次启动、普通重启和断网恢复。连接串口监视器可能引起 USB 重新枚举，检查首次启动时请先观察设备。录音长按、松手提交与录音提示音也可通过这条路径验证。

设备账号、语音服务密钥、配网信息、NVS 备份和串口日志都属于本地数据。提交前请核对 `git diff --cached` 和新增文件。固件二进制通过 Actions 和 Releases 分发。

## 发布正式版

1. 在开发仓库更新 `firmware/version.txt`，写入正式版本号，如 `6.5.10`。该文件同时决定设备设置页和应用镜像中的版本。
2. 把变更合入 `dev`，推送并检查构建结果。确认这一提交可以对外发布后，在开发仓库执行以下命令。标签说明会出现在正式版的更新说明里。

```bash
git switch dev
git pull --ff-only origin dev
tag="v$(cat firmware/version.txt)"
git tag -a "$tag" -m '本版更新说明'
git push origin "refs/tags/$tag"
```

3. 开发仓库的 **Release InkAgenda** 会校验标签、版本号和 `dev` 中的来源提交，使用 ESP-IDF v6.0 编译并校验两个镜像。通过后，它把同一棵源码树推送到正式仓库的 `main`，等 GitHub 登记好发布工作流，再单独推送同名标签。开发仓库会核对该标签和提交对应的正式构建已排队。首版是独立的根提交，此后的每版只继承上一正式版。
4. 正式仓库收到标签后，会比对开发标签、源码树和来源提交，从正式快照独立构建。两份镜像及校验文件上传完毕后，Release 草稿才会转为公开。[开发仓库发布记录](https://github.com/wakewon/NOTE4C-firmware-Rapid/actions/workflows/firmware-release.yml) · [正式仓库发布记录](https://github.com/wakewon/InkAgenda/actions/workflows/firmware-release.yml)

普通提交和 `v6.5.10-rc1` 等预发布标签不会创建正式版本。发布中断时可在失败的 Actions 运行中选择 **Re-run failed jobs**。需要从已有标签重新启动时，可在对应仓库执行 `gh workflow run firmware-release.yml --ref "$tag"`。重复运行会复核已有快照和下载文件，同一标签对应的公开镜像会保留。

### 发布凭据

开发仓库的 Actions secret `INKAGENDA_RELEASE_KEY` 对应正式仓库中具有写权限的 SSH deploy key，仅用于推送正式快照。正式仓库使用该次运行自己的 `GITHUB_TOKEN` 上传 Release。轮换时，把新公钥添加到正式仓库的 **Settings → Deploy keys**，用对应私钥更新开发仓库的 Actions secret。验证发布通路后移除旧公钥。[GitHub 部署密钥说明](https://docs.github.com/en/authentication/connecting-to-github-with-ssh/managing-deploy-keys)

如果通过 `gh repo deploy-key add` 登记公钥，先运行 `gh auth refresh -h github.com -s workflow` 授权 GitHub CLI 写入工作流文件，再创建部署密钥。首次发布和工作流文件有变更的版本都需要这项权限。[GitHub OAuth 的 workflow 权限](https://docs.github.com/en/apps/oauth-apps/building-oauth-apps/scopes-for-oauth-apps)
