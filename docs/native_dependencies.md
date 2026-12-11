# 原生依赖、来源与许可

2026-12-04实际构建：WSL Ubuntu-24.04，GNU C++/Fortran13.3.0、CMake3.28.3、Make4.3。无Python生产宿主；C++负责HTTP/文件，Fortran经C ABI数值计算。Windows工具链尚未验收。

|组件|固定版本/实际包|来源与许可|用途|
|---|---|---|---|
|cpp-httplib|v0.18.3，源码SHA256 a0567bcd6c3fe5cef1b329b96245119047f876b49e06cc129a36a7a8dffe173e|https://github.com/yhirose/cpp-httplib/tree/v0.18.3 ，MIT|原生HTTP服务；未启用其SSL宏|
|nlohmann/json|v3.12.0，源码SHA256 4b92eb0c06d10683f7447ce9406cb97cd4b453be18d7279320f7b2f025c10187|https://github.com/nlohmann/json/tree/v3.12.0 ，MIT|JSON|
|libcurl|8.5.0-2ubuntu10.16开发包|https://curl.se/ ，curl license|HTTPS下载，保留默认TLS证书校验|
|OpenSSL|3.0.13-0ubuntu3.16开发包|https://www.openssl.org/ ，Apache-2.0等依包内文件|SHA256，curl的TLS依赖|
|libarchive|3.7.2-2ubuntu0.9开发包|https://www.libarchive.org/ ，主体BSD-2-Clause及包内分文件许可|XLSX ZIP读取|
|pugixml|1.14-0.1build1开发包|https://github.com/zeux/pugixml/tree/v1.14 ，MIT|XLSX XML读取；不执行公式|
|libxls|1.6.3，发布源码SHA256 b2fb836ea0b5253a352fb5ca55742e29f06f94f9421c5b8eeccef2e5d43f622c|https://github.com/libxls/libxls/releases/tag/v1.6.3 ，BSD-2-Clause|原生XLS，显式拒绝公式记录|
|xlwt|1.3.0，仅`.venv-table`开发夹具生成|https://pypi.org/project/xlwt/1.3.0/ ，BSD|生成完全合成测试XLS，不进入生产链接|

两个单头依赖由CMake FetchContent获取并核对上述SHA256；源码及原许可证保留在构建目录`_deps`。libxls取上游发布包，不移植其解析代码；当前静态链接。其他系统包由已配置Ubuntu源提供，包版权文件保留在 `/usr/share/doc/{package}/copyright`。本目录 `licenses/` 保留主要依赖的本轮许可证/包版权快照；正式发行时仍需按实际二进制链接清单携带全部适用声明、GNU运行库及例外条款，不能把开发构建当成已完成商用发行审核。

## 本轮实际准备方式

下面是 Ubuntu 24.04/WSL 的依赖准备命令。使用其他系统时需自行提供对应的开发头文件和库：

```sh
sudo apt-get update
sudo apt-get install build-essential gfortran cmake pkg-config python3 curl ca-certificates libcurl4-openssl-dev libssl-dev libarchive-dev libpugixml-dev autoconf automake libtool
curl -fL https://github.com/libxls/libxls/releases/download/v1.6.3/libxls-1.6.3.tar.gz -o libxls-1.6.3.tar.gz
printf '%s  %s\n' b2fb836ea0b5253a352fb5ca55742e29f06f94f9421c5b8eeccef2e5d43f622c libxls-1.6.3.tar.gz | sha256sum -c -
tar xzf libxls-1.6.3.tar.gz
cd libxls-1.6.3
./configure --disable-shared --enable-static --with-pic --prefix=/usr/local
make -j4
sudo make install
```

系统包版本随镜像更新；以上实际版本为本轮环境记录，不宣称滚动源永久提供相同版本。核心和服务实现联合源码哈希、编译器及实际产物哈希随模型/验证报告保存。
