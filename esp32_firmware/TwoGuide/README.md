# TwoGuide ESP32-S3 fast-once2

Mở `TwoGuide.ino` trong thư mục này, giữ các file `.h` bên cạnh. Sao chép
`secrets.example.h` thành `secrets.h`, nhập Wi-Fi 2,4 GHz. Không đăng secrets.h.
Core esp32 by Espressif Systems **3.3.12**, ESP32S3 Dev Module, Flash 16 MB,
OPI PSRAM, Huge APP 3 MB, USB CDC On Boot Enabled. Serial 115200 baud.
Các thư viện đi kèm core; không cần thư viện âm thanh khác.

| Module | Chân → ESP32-S3 |
|---|---|
| PCM5102A | BCK→6, LRCK→5, DIN→13, XSMT→7, SCK→GND |
| INMP441 | SCK→14, WS→15, SD→16, L/R→GND, VDD→3V3 |
| MicroSD SPI | CS→10, MOSI→11, CLK→12, MISO→4 |
| Công tắc mic | GPIO17↔GND (INPUT_PULLUP) |

GND chung. Nguồn DAC/SD theo đúng breakout đã thử; không cấp 5 V vào GPIO.
Thẻ FAT32, WAV PCM 8/16/24 bit mono/stereo; ưu tiên PCM16 mono.
UUID nRF `7D3A0001-6D8F-4B31-9C62-1A2B3C4D5E6F` cho mốc 1;
đổi 0001 thành 0002 cho mốc 2. Bản này chỉ tự phát hai mốc 1/2. Mỗi advertiser chỉ một mã.
Giữ app iPhone ở foreground khi thử; dùng hai nguồn ở hai vị trí để thử chuyển mốc.

ON thu, OFF gửi câu hỏi; nghe AI xong bài SD tiếp tục. Bật nguồn khi công tắc OFF.
Giới hạn 15 giây; không thu/gửi chồng. Mỗi bài bắt đầu một lần trong lượt nghe, kể cả bị ngắt.
Đang phát 1 mà 2 gần hơn: giảm 1 về 0 trong 80 ms rồi phát 2. Quét/xét mốc mỗi 250 ms.
Nói “tôi muốn nghe lại” qua mic: server trả lệnh mở lượt mới; chỉ có beacon mới phát.
Không có beacon thì chờ. Rời/quay lại mốc không mở khóa; khởi động lại mở lượt mới.
Lệnh Serial: `SYS`, `LS`, `T`, `PLAY /Beacon_1.wav`, `REPLAY`, `SD`, `VOL 30`, `B1`, `S`.

Xem [luật phát và thử nghe lại](../../docs/FAST_ONCE2.md),
[hướng dẫn cập nhật server và xuất bộ SD](../../docs/HUB_SYNC.md).
Heartbeat có thể chậm trong phiên AI vì nhường kết nối TLS. Chưa nạp bản mới lên board.
