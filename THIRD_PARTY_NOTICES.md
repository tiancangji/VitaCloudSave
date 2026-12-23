# 第三方组件与声明

VitaCloudSave 的 [MIT 许可](LICENSE) 适用于 tiancangji 的原创代码与文档。以下组件由各自的权利人提供。完整的上游声明和下载地址见 [licenses/README.md](licenses/README.md)。

## 构建来源

| 组件 | 版本或用途 | 随附文件 |
| --- | --- | --- |
| VitaSDK、taiHEN、libvita2d | GCC 15.2.0、taiHEN 0.11、libvita2d a8f15ab | vitaheader、tai11、libvita2d |
| [ScePaf-RE](https://github.com/GrapheneCt/ScePaf-RE/tree/b76d6ae00516b107d37e7e8a1a16211e3b729a07) | 构建时使用头文件及接口描述。固定提交中未找到明确许可，公开源码不附带其源码树或导入库。 | 见下方核对事项 |
| [vitasdk-paf-component](https://github.com/Princess-of-Sleeping/vitasdk-paf-component) | 9a68b07，PAF 适配补丁 | paf-component |
| curl、Mbed TLS、OpenSSL | 8.21.0、3.6.5、1.0.2i-dev | curl、mbedtls、everest、p256m、openssl |
| libzip、zlib、Zstandard、liblzma、bzip2 | 1.11.4、1.3.2、1.5.7、5.8.3、1.0.8 | libzip、zlib、zstd、xz、xz0、bzip2 |
| libpng、libjpeg-turbo、FreeType | 1.6.58、3.2.0、2.14.3 | libpng、jpeg、ijg、freetype |
| GCC 运行库、newlib | 使用 VitaSDK 工具链所附运行库 | gcc、gpl3、newlib |
| [pthread-embedded](https://github.com/vitasdk/pthread-embedded/tree/11d2e5722d98c86f33c908fc47b2cf6e55205db5) | SDK 中的线程库。Vita 补丁和库本体分别标注许可。 | pthreadread、pthreadcopy、pthreadlib、pthreadvita |
| Mozilla 根证书 | [curl CA Extract](https://curl.se/docs/caextract.html) 2026-12-03，对应 [PEM](https://curl.se/ca/cacert-2026-12-03.pem) 由 VPK 携带 | mpl |

## Acknowledgements

This product includes software developed by the OpenSSL Project for use in the OpenSSL Toolkit (http://www.openssl.org/).
This product includes cryptographic software written by Eric Young (eay@cryptsoft.com).
This product includes software written by Tim Hudson (tjh@cryptsoft.com).
This software is based in part on the work of the Independent JPEG Group.
Portions of this software are copyright © 2026 The FreeType Project (www.freetype.org). All rights reserved.

## 发布核对事项

- [公开构建输入](docs/public-dependencies.json)固定下载来源和哈希。[本地基线](docs/dependencies.json)是早期构建文件记录。两套上游构建的静态库哈希存在差异，不能互换校验清单。
- 独立应用链接 pthread-embedded。对应提交源码随发行材料另附。重建步骤见 [构建指南](docs/BUILD.md)。第三方库保留各自许可，包括对库的修改、调试及重新链接的相关权利。
- 浮层运行时读取设备上的系统资源。安装包不附带系统 RCO、游戏或存档。文档内实机截图用于展示操作，游戏及系统界面归各自权利人所有。

## 关于 ScePaf-RE

感谢 GrapheneCt 的 [ScePaf-RE](https://github.com/GrapheneCt/ScePaf-RE/tree/b76d6ae00516b107d37e7e8a1a16211e3b729a07)。浮层编译时使用其头文件与接口描述生成弱导入库，运行时使用设备上的系统库。公开源码通过构建脚本获取上游输入，没有随包附上该项目的完整源码树、生成的静态库或系统库。安装 ZIP 含使用这些接口编译的 UI 插件。

所用提交未发现明确的再分发许可。相关生成物的授权范围仍未确认。上述署名不代表权利人授权、认可或参与本项目，亦不将第三方内容置于本项目 MIT 许可下。如有权利归属或授权问题，请通过 [项目 Issues](https://github.com/tiancangji/VitaCloudSave/issues) 联系维护者，提供所涉文件和上游出处，方便核查处理。
