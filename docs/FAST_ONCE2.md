# Chuyển nhanh hai mốc, mỗi bài một lần trong lượt nghe

## Luật đã chốt

- Chỉ tự phát `Beacon_1.wav` và `Beacon_2.wav`. Chọn mốc gần nhất dựa trên RSSI đã lọc/hiệu chỉnh, trong vùng khoảng 2 m ước lượng. RSSI không đo mét chính xác.
- Đang phát 1, mốc 2 gần hơn và đủ xác nhận: chuẩn bị WAV 2 trước, giảm bài 1 về 0 trong 80 ms, dừng 1 rồi bắt đầu 2; không đợi bài 1 hết. Bài mới tăng âm trong 40 ms. Không đổi mức volume người dùng.
- Mỗi bài chỉ **bắt đầu phát một lần trong một lượt nghe**. Bài bị ngắt giữa chừng vẫn tính là đã phát. Bắt lại beacon, rời rồi quay lại, mất tín hiệu hay nghe hết bài 2 không tự mở khóa. Khi mốc gần nhất đã dùng lượt, không chọn mốc xa hơn chỉ vì nó chưa phát.
- Lượt mới được mở khi bật máy, hoặc người dùng yêu cầu nghe lại qua mic và server trả lệnh hợp lệ. Tắt/bật máy được nghe lại; khóa nằm trong RAM, không ghi NVS.
- Yêu cầu nghe lại mở lượt mới cho cả hai bài, bỏ bài SD đang tạm dừng và đợi dữ liệu beacon mới. Bắt mốc nào gần nhất thì phát đúng bài đó. Không có beacon thì im lặng chờ, không tự phát bài cũ/mặc định.

## Luồng mic → server → Hub

Gạt công tắc ON, nói **“tôi muốn nghe lại”**, gạt OFF. Có thể nói “cho tôi nghe lại phần thuyết minh” hoặc “phát lại bài thuyết minh từ đầu”. Server chạy nhận dạng tiếng nói như trước; nếu là yêu cầu nghe lại rõ ràng, trả JSON:

```json
{"status":"success","action":"REARM_NARRATION","control_version":1,"replay_policy":"once_per_round","replay_scope":"001_002","device_id":"HL-18"}
```

Hub kiểm tra loại lệnh, phiên bản, phạm vi và ID của chính mình. Sau khi kết thúc phiên thu/gửi mới mở lượt, khởi động lại bằng chứng BLE và chờ chọn mốc; không nối tiếp vị trí bài cũ. Không tải TTS cho lệnh này. Các câu hỏi AI thông thường vẫn nhận âm thanh trả lời rồi tiếp tục bài SD đang tạm dừng, giữ nguyên khóa bài. Im lặng, câu phủ định, request lỗi hoặc lệnh sai ID không mở lượt.

Yêu cầu nghe lại cần Wi-Fi, server mới và dịch vụ STT thật hoạt động. Nói diễn giải dài/khác mẫu có thể được xử lý như câu hỏi AI; nên dùng câu mẫu khi thử. Nút phát trên web chỉ phát trình duyệt. `REPLAY` Serial là cách thử mở lượt ngay trên Hub mà không gọi STT; vẫn phải có beacon mới phát.

## Tốc độ và cấu hình

Quét BLE liên tục bằng API callback của core 3.3.12, không chờ block một giây và không dừng/bật quét giữa các cửa sổ. Chốt mẫu mỗi 250 ms. Yêu cầu hai cửa sổ hợp lệ, ít nhất hai gói mỗi cửa sổ; mốc mới mạnh hơn 2 dB sau hiệu chỉnh và giữ ít nhất 200 ms. Các cửa sổ mất mẫu/đổi ứng viên sẽ đếm lại. Giữ kiểm tra file trước fade; thiếu WAV không tiêu lượt và bài cũ tiếp tục.

Với quảng bá đều, hai cửa sổ cần khoảng nửa giây trước khi chuyển; còn độ trễ nhận gói, bộ lọc, SD và I2S. Đây là cấu hình phần mềm, chưa phải số đo trên phần cứng thật. iPhone cần nRF Connect foreground/màn hình sáng. Dùng hai nguồn đặt riêng để đo chuyển vị trí; hai advertiser trên một iPhone không mô phỏng hai vị trí.

## Cập nhật và thử

1. Cập nhật server từ `22-11-fast-once2-server.zip`, giữ `.env`, WAV và dữ liệu thật. Gói có toàn bộ nguồn và `fast-once2.patch` so với commit GitHub gốc; dùng toàn bộ nguồn thì không áp patch thêm. Xem `HUB_SYNC.md` về xác nhận WAV/xuất SD.
2. Nạp gói `TwoGuide-core-3.3.12-fast-once2-Tro1.zip` bằng core 3.3.12; gói riêng có Wi-Fi Tro1. Chân không đổi, công tắc GPIO17–GND.
3. Bật nguồn: đưa mốc 1 gần Hub, nghe bài 1; trong khi nghe, đưa mốc 2 gần hơn. Kiểm tra bài 1 giảm về 0 rồi bài 2 phát từ đầu.
4. Chờ bài 2 hết, bật/tắt quảng bá hoặc quay về mốc 1: không bài nào được tự phát lại. Nếu lúc đầu mốc 2 gần nhất thì thứ tự thử có thể là 2 → 1, mỗi bài vẫn chỉ một lần.
5. Tắt cả hai nguồn, ON/nói “tôi muốn nghe lại”/OFF. Serial có `[ROUND] New round...`, nhưng chưa được phát. Bật mốc 2: bài 2 phát từ đầu, sau đó mốc 1 chỉ được phát khi nó gần hơn.
6. Thử câu hỏi thông thường trong bài; kiểm tra trả lời AI rồi tiếp tục đúng vị trí và không mở lượt. Thử im lặng/mất Wi-Fi/sai token: không mở lượt ngoài ý muốn. Tắt/bật nguồn Hub: được phát mỗi bài một lần lại.

Heartbeat báo `replay_policy=once_per_round` và `narration_started_mask`: 0 chưa dùng, 1 đã dùng bài 1, 2 đã dùng bài 2, 3 đã dùng cả hai. Đây là lượt SD của TwoGuide; đường BLE mô phỏng cũ trên web vẫn giữ chính sách theo lượt ghé của nó.

## Kiểm tra

Kiểm tra constexpr dùng logic firmware thật: chọn 1 → ngắt sang 2, không lặp khi quay lại/rời mốc, chỉ mã 1/2, mốc gần nhất đã dùng không kéo sang bài xa, mở lượt nhưng không có beacon, mẫu cũ/nhiễu, kiểm tra lệnh server và fade về đúng 0. Kiểm tra HTTP gửi WAV PCM, giả lập STT trả câu nghe lại, xác nhận không gọi TTS/không tự kích hoạt beacon; kiểm tra ID thiết bị, thiếu token và WAV im lặng. Chưa nạp firmware mới hoặc triển khai server thật.
