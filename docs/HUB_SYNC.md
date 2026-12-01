# Đồng bộ Hub và nội dung SD

## Phạm vi

- Giữ firmware ESP32-S3 core 3.3.12, chân DAC/mic/SD/công tắc và luồng hỏi đáp đã thử trên board.
- Wi-Fi cấu hình một lần; retry có backoff, không gọi `begin()` chồng khi đang kết nối.
- Lưu hiện vật phải gửi khóa quản trị, báo cả lỗi và thành công; không lưu khóa vào browser storage.
- Hub phát SD gửi heartbeat; dashboard hiển thị trạng thái từng thiết bị và trạng thái phiên bản nội dung. Heartbeat không kích hoạt âm thanh trên trình duyệt.
- TwoGuide fast-once2 chỉ tự phát bài 1/2 một lần trong lượt nghe; rời mốc không mở khóa. Nói nghe lại qua mic và nhận lệnh server, hoặc khởi động lại mới mở lượt. Xem `FAST_ONCE2.md`. Đường BLE mô phỏng cũ của web vẫn theo lượt ghé riêng.
- Web tính phiên bản từ mã/tên/lời thuyết minh. File WAV được người quản trị nghe và xác nhận trước khi xuất bộ SD. Đổi nội dung hoặc WAV làm xác nhận cũ mất hiệu lực.
- Bộ SD gồm `Beacon_N.wav` và `content_versions.txt`. Firmware báo phiên bản khai báo cùng kích thước file quan sát được. Đây là đối chiếu manifest, không phải xác minh nội dung giọng nói hoặc SHA256 toàn bộ file trên board. Không có manifest vẫn phát SD, dashboard hiển thị chưa xác nhận.

## Kiểm tra chấp nhận

1. Wi-Fi không có AP, mất AP và phục hồi: không cấu hình chồng; SD tiếp tục được phục vụ.
2. Admin lưu sai/thiếu khóa thấy lỗi, lưu đúng thấy thành công; khóa không đi vào local/session storage.
3. Hai heartbeat của hai Hub không ghi đè nhau; mất heartbeat chuyển offline. Payload lỗi bị từ chối, trạng thái không bị dùng để phát audio tự động.
4. TwoGuide: phát 1 rồi chuyển 2 nhanh, không lặp cả khi rời mốc/quay lại; mở lượt bằng mic hoặc khởi động lại; không có beacon thì không phát. Giữ kiểm tra đường mô phỏng web theo lượt ghé riêng.
5. Thay nội dung, thay WAV, thiếu WAV, manifest cũ/thiếu và kích thước SD sai được phân biệt. Xuất SD mặc định từ chối nội dung chưa xác nhận.
6. Test JS, kiểm tra cú pháp, build core 3.3.12. Kiểm tra UI luồng lưu và hiển thị Hub. Chưa coi build là thử RF/audio phần cứng.

## Triển khai

Bản sửa được đóng gói cùng patch và hướng dẫn. Không tự push GitHub, thay server đang chạy hoặc nạp board. Server cũ/board cũ vẫn cần tương thích trong lúc nâng cấp từng phần.

### 1. Cập nhật server

- Bản này dựa trên commit `ed945740420b8ddd8633c49630201b9955386a8b` của `namoktin/22-11`. Dùng mã nguồn trong gói hoặc áp dụng `fast-once2.patch` trên đúng bản gốc; nếu server đã có sửa riêng, đối chiếu diff trước khi thay.
- Giữ `.env`, dữ liệu hiện vật và cấu hình triển khai đang sử dụng. Sao lưu trước khi thay mã nguồn. Không chép dữ liệu mẫu đè dữ liệu thật. Chạy `npm install`, `npm test`, rồi khởi động lại bằng cách server hiện dùng (`npm start` nếu chạy trực tiếp).
- Đặt `ADMIN_API_KEY` thực tế trong môi trường server. Mở **Sửa hiện vật**, nhập khóa vào trường quản trị rồi lưu; thiếu/sai khóa sẽ thấy lỗi. Khóa chỉ giữ trong form, được xóa khi đóng, không lưu browser storage.
- Nếu bật xác thực Hub, cấp token theo cơ chế thiết bị sẵn có và đặt `DEVICE_AUTH_TOKEN` trong `secrets.h`. Khóa quản trị chỉ dùng cho thao tác quản trị.
- Giữ lại `data/content_versions.json` khi triển khai các lần sau; file này lưu xác nhận WAV, không có sẵn trong gói mới.

### 2. Nạp firmware

Mở `esp32_firmware/TwoGuide/TwoGuide.ino`, tạo `secrets.h` từ file mẫu và nhập Wi-Fi 2,4 GHz. Gói firmware riêng `TwoGuide-core-3.3.12-fast-once2-Tro1.zip` đã có Wi-Fi Tro1; không đưa gói riêng này lên GitHub. Dùng core 3.3.12, ESP32S3 Dev Module, Flash 16 MB, OPI PSRAM, Huge APP 3 MB. Giữ chân DAC 6/5/13/7, mic 14/15/16, SD 10/11/12/4, công tắc GPIO17–GND. Mỗi bộ có `DEVICE_HUB_ID` khác nhau.

### 3. Chuẩn bị bộ SD có phiên bản

1. Lưu lời thuyết minh đúng trong web. Tạo/thay WAV PCM tại `audio_file` tương ứng trong thư mục `audio/` của server. Bản này không tự tạo lại WAV khi sửa chữ.
2. Nghe chính file WAV của hiện vật từ danh sách, đối chiếu lời và nội dung AI. Mở form sửa, đánh dấu **đã nghe/kiểm tra**, nhập khóa quản trị và xác nhận WAV. Nếu có sửa chữ trong form, lưu trước rồi xác nhận lại. Thay chữ hoặc WAV làm xác nhận cũ mất hiệu lực.
3. Tại thư mục server, chạy `npm run export:sd -- --output sd-export`. Thư mục xuất phải trống; chỉ xuất khi tất cả hiện vật đã xác nhận và mã nằm trong 001–004. Muốn xuất lần nữa, chọn một thư mục trống mới.
4. Chép `Beacon_1.wav`… và `content_versions.txt` trong thư mục xuất vào gốc thẻ FAT32. Có thể giữ `content_manifest.json` để tra cứu. Tháo thẻ an toàn, gắn vào Hub và reset hoặc gõ `SD`.
5. Chờ heartbeat, xem cột nội dung SD. `Khớp khai báo` nghĩa là phiên bản và kích thước khớp; đây không phải nhận dạng nội dung giọng nói hay kiểm tra hash trên board. Các trạng thái cũ/thiếu/chưa xác nhận cần kiểm tra lại bộ SD.

Các WAV hiện có trên thẻ vẫn hoạt động nếu chưa xuất bộ mới. Chúng sẽ hiển thị chưa có phiên bản, không được tự coi là đồng bộ. Không có thao tác tự ghi hoặc xóa thẻ trong bản cập nhật.

### 4. Thử sau cập nhật

- `SYS`: Wi-Fi OK, `HUB_HTTP=200`; dashboard hiện HL-18 và trạng thái SD. Nhìn thấy Wi-Fi OK chưa chứng minh API nhận được.
- Bắt mốc 1, đưa mốc 2 gần hơn trong lúc nghe: 1 giảm về 0, chuyển 2. Nghe hết 2 hoặc quay lại 1: không tự phát lại. Nói “tôi muốn nghe lại” hoặc gõ `REPLAY` mở lượt mới, vẫn chờ beacon. Dùng hai nguồn đặt riêng để thử; không dùng hai cấu hình trên cùng iPhone để đánh giá khoảng cách.
- Đang nghe, gạt mic ON/nói/OFF: bài tạm dừng, nghe AI rồi bài tiếp tục. Heartbeat nhường TLS cho câu hỏi, server báo đang xử lý/phản hồi sẵn sàng; trạng thái phần cứng cập nhật sau phiên AI. Phiên dài hơn ngưỡng heartbeat có thể tạm bị báo offline.
- Tắt/bật điểm phát Wi-Fi: SD tiếp tục, Hub thử lại có backoff. Đây là phần cần kiểm tra trên board sau khi nạp, chưa được xác nhận bằng thử RF của bản mới.
- Hai Hub phải có ID riêng; tắt một bộ để kiểm tra hết hạn heartbeat. Heartbeat không tự phát loa trình duyệt. Nút phát trên web chỉ điều khiển trình duyệt; lệnh mở lượt trong response của yêu cầu mic và `REPLAY` Serial mới mở lượt SD trên Hub.

### Kiểm tra đã chạy

25 kiểm tra unit, 12 kiểm tra API tích hợp và 6 kiểm tra bảo mật; UI luồng quản trị/Hub đã kiểm tra trong bản sync1, luồng trả lệnh nghe lại được kiểm tra thêm bằng trình duyệt cô lập ở fast-once2. Firmware core 3.3.12 có kiểm tra logic lượt nghe/chuyển nhanh/fade về 0/lệnh server cùng Wi-Fi, manifest, beacon, WAV, công tắc và HTTP. Các kiểm tra mới giả lập STT/TTS, không xác nhận chất lượng nhận dạng/giọng đọc của dịch vụ thật. Chưa triển khai lên server thật hoặc nạp vào board.
