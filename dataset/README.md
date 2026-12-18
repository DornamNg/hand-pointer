# CV10 三点手追数据集

每帧格式为 `HVRY8DS2` 固定 40 字节头部加 `615680` 字节原始帧：

```text
magic:                8 bytes          "HVRY8DS2"
frame_number:         uint64 little-endian
device_timestamp_ns:  int64 little-endian
uvc_timestamp_ns:     int64 little-endian
payload_size:         uint32 little-endian
exposure_us:          uint16 little-endian   套件末行 0x16 的曝光时长
a_frame_flag:         uint8                  套件末行 0x1c 的 A 帧标志
reserved:             uint8
payload:              1280x481 interleaved Y8
```

`payload` 每行前 640 字节是左眼，后 640 字节是右眼；最后一行是套件元数据。

曝光与 A 帧标志同时保留在原始 payload 末行与头部：头部字段用于快速统计，payload 仍可与厂商协议逐字节对照。采集不丢弃暗帧，`exposure_us > 500` 仅作为“亮帧”分类口径，便于后续用真实分布重新定阈值。

版本说明：`HVRY8DS1` 头部没有曝光字段，读取时会因 magic 不匹配直接报错；本机没有历史数据集，因此未做向后兼容。

## 标定基线

`calibration/locator.zip` 和其中的文件由原厂 `READ KIT CALIBRATION` 工具读取：

- `calibration.bin` SHA-256：
  `dcbd6cb920d6a886fb05a2a480b0c5c8a4d7037913d5a2c0f22f7fa73d1258b4`
- 左眼：`fx=235.07178345947582`、`fy=235.30168969375404`、
  `cx=320.85286829367607`、`cy=244.4249110718963`
- 右眼：`fx=234.81716117344303`、`fy=234.82523694535158`、
  `cx=323.5244391193515`、`cy=241.88306049438785`
- 右相机相对平移：`(-0.11111069517552047, 0.01741646728619989,
  -0.04623112144117964)` 米
- 基线：`0.12159866983165485` 米
- 相机输出标称频率：15 Hz
- 相机到 IMU 时延：`-0.029706395645000692` 秒

## 校验

```bash
python3 tools/cv10_dataset.py validate --dataset /path/to/session.hvrds
```

帧号偶然重复会作为计数报告，不单独判为损坏；设备时间戳倒退会判为错误。
