# City Demo SC

`CityDemoSC-Regular.ttf` 是供本项目使用的 Noto Sans SC 400 字重字形子集，使用 SIL Open Font License 1.1，完整许可证见 `OFL.txt`。

原始字体：https://github.com/google/fonts/tree/main/ofl/notosanssc

`CityDemoArabic-Regular.ttf` 是 Noto Sans Arabic 400 字重字形子集，用于阿克苏的维吾尔文标注，许可证见 `OFL-Arabic.txt`，原始字体来自 https://github.com/google/fonts/tree/main/ofl/notosansarabic 。

网页嵌入项目界面、地图状态文案以及阿克苏和南京离线库名称所需的字形，避免标注显示方框。修改文案或城市数据后，可用以下命令重新生成；日常构建无需安装字体处理依赖。

```text
python -m pip install fonttools brotli
python tools/prepare_web_font.py --font NotoSansSC-variable.ttf --output web/fonts/CityDemoSC-Regular.ttf
python tools/prepare_web_font.py --font NotoSansArabic-variable.ttf --output web/fonts/CityDemoArabic-Regular.ttf --family "City Demo Arabic" --postscript-name CityDemoArabic-Regular
```

生成器将字体族名改为 `City Demo SC` / `City Demo Arabic`，保留原始版权与许可证信息。默认读取两城索引，也可通过重复传入 `--city-index` 指定名称来源。
