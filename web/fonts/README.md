# City Demo SC

`CityDemoSC-Regular.ttf` 是供本项目使用的 Noto Sans SC 400 字重字形子集，使用 SIL Open Font License 1.1，完整许可证见 `OFL.txt`。

原始字体：https://github.com/google/fonts/tree/main/ofl/notosanssc

为避免浏览器没有中文系统字体时显示方框，网页嵌入项目界面和地图状态文案所需字形。修改界面文案后，可用以下命令重新生成；日常构建无需安装字体处理依赖。

```text
python -m pip install fonttools brotli
python tools/prepare_web_font.py --font NotoSansSC-variable.ttf --output web/fonts/CityDemoSC-Regular.ttf
```

生成器将字体族名改为 `City Demo SC`，保留原始版权与许可证信息。
